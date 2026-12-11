#!/usr/bin/env python3
# Turns one benchmark run (bench/run.py) into the numbers BENCHMARK.md reports (handoff 8):
#
#   python bench/analyze.py --run A --serial ../backend-first.log
#   python bench/analyze.py --run A --baseline 0 --price-per-mb 0.01
#   python bench/analyze.py --run A --sim-csv bench/raw/cadence/sim_samples.csv --settle-min 60
#
# Bytes per reading come from the iPhone's per-client hotspot counter for the board ("espressif"),
# which run.py asks for at the start and end of each run (meta.json). It counts only the board's
# traffic, with no lag. The SIM counter is reported as a cross-check only: it lags by hours,
# arrives in lumps and includes the phone's own traffic (BENCHMARK.md 4).
#
# --serial: the owner's serial capture. The run's "POST done." lines (by seq) are copied into
#   bench/raw/<run>/device_posts.jsonl, which is committed; the log itself isn't.
# --telnyx-tiers: price the projections with Telnyx's published US pay-as-you-go tiers, assuming
#   they apply per SIM per month (not confirmed), instead of one flat --price-per-mb.
# --baseline: a baseline run (run 0) whose SIM usage per hour is subtracted.
# --sim-csv/--settle-min: the SIM counter lags (BENCHMARK.md, methodology). Takes the end value
#   from a longer-running sample file, settle-min after the run ended.
#
# Prints a Markdown summary and writes bench/raw/<run>/results.json. Standard library only.

import argparse
import csv
import json
import math
import os
import re
import sys

BENCH_DIR = os.path.dirname(os.path.abspath(__file__))
MB = 1_000_000  # bytes. Telnyx doesn't say whether its MB is 10^6 or 2^20 (BENCHMARK.md).
MONTH_S = 30 * 86400

# iOS shows hotspot usage like "1.51MB", "1.498 MB" or "45.5 KB". iOS uses decimal units.
HOTSPOT_VALUE = re.compile(
    r"^\s*(?P<number>\d+(?:\.(?P<decimals>\d+))?)\s*(?P<unit>[KMG]B)\s*$", re.IGNORECASE
)
HOTSPOT_UNIT = {"KB": 1_000, "MB": 1_000_000, "GB": 1_000_000_000}

# telnyx.com/pricing/iot-data-plans, US zone 1, pay as you go, read 2026-12-10 (EVIDENCE.md):
# (up to MB, USD per MB). Tier 5 (5 GB+) wasn't captured, so volumes past 5 GB aren't priced.
TELNYX_US_TIERS = [(100, 0.0780), (500, 0.0390), (2000, 0.0195), (5000, 0.0150)]

# uplink.c: the per-POST line (handoff 5.5). bytes are app-layer bodies.
POST_LINE = re.compile(
    r"POST done\. seq=(?P<first>\d+)-(?P<last>\d+) count=(?P<count>\d+) mode=(?P<mode>\d+)"
    r" hs=(?P<hs>[yn]) rtt_ms=(?P<rtt_ms>-?\d+) status=(?P<status>-?\d+)"
    r" tx_body=(?P<tx_body>-?\d+) rx_body=(?P<rx_body>-?\d+)"
)
ANSI = re.compile(r"\x1b\[[0-9;]*m")


def percentile(samples: list, p: float):
    """
        Nearest-rank percentile, the same as backend/shared/logic.ts. None for no samples.
    """
    if not samples:
        return None
    ordered = sorted(samples)
    rank = math.ceil(p / 100 * len(ordered))
    return ordered[min(max(rank, 1), len(ordered)) - 1]


def spread(samples: list) -> dict:
    return {
        "p50": percentile(samples, 50),
        "p95": percentile(samples, 95),
        "p99": percentile(samples, 99),
        "n": len(samples),
    }


def parse_post_lines(lines, first_seq: int, last_seq: int) -> list:
    """
        The POST lines whose seqs fall in [first_seq, last_seq]. Retries of the same batch are
        separate POSTs, each costing bytes, so all of them are kept.
    """
    posts = []
    for line in lines:
        match = POST_LINE.search(ANSI.sub("", line))
        if not match:
            continue
        post = {k: (v if k == "hs" else int(v)) for k, v in match.groupdict().items()}
        if post["first"] >= first_seq and post["last"] <= last_seq:
            posts.append(post)
    return posts


def read_sim_csv(path: str) -> list:
    with open(path, newline="", encoding="utf-8") as f:
        rows = [r for r in csv.DictReader(f) if r.get("consumed")]
    for r in rows:
        r["unix_ms"] = int(r["unix_ms"])
        r["bytes"] = float(r["consumed"]) * (1024 * MB if r.get("unit") == "GB" else MB)
    return sorted(rows, key=lambda r: r["unix_ms"])


def sim_delta(rows: list, start_ms: int, end_ms: int) -> dict:
    """
        Counter change from the last sample at or before start_ms to the first sample at or
        after end_ms. None if either side is missing.
    """
    before = [r for r in rows if r["unix_ms"] <= start_ms]
    after = [r for r in rows if r["unix_ms"] >= end_ms]
    if not before:
        before = rows[:1]  # the run's own file starts just after start_ms
    if not after:
        after = rows[-1:]
    if not before or not after:
        return {"bytes": None}
    first, last = before[-1], after[0]
    return {
        "bytes": last["bytes"] - first["bytes"],
        "from": first["consumed"],
        "to": last["consumed"],
        "from_updated_at": first["updated_at"],
        "to_updated_at": last["updated_at"],
        "counter_moves": sum(1 for r in rows if start_ms <= r["unix_ms"] <= end_ms
                             and r["changed"] == "y"),
    }


def parse_hotspot(text):
    """
        Bytes and display resolution (bytes) of one hotspot reading, e.g. "2.38MB" ->
        (2380000, 10000). None for a missing or unreadable value.
    """
    match = HOTSPOT_VALUE.match(text or "")
    if not match:
        return None
    unit = HOTSPOT_UNIT[match["unit"].upper()]
    decimals = len(match["decimals"] or "")
    return round(float(match["number"]) * unit), unit // 10**decimals


def hotspot_delta(meta: dict) -> dict:
    """
        The board's own traffic during the run, from the start and end hotspot readings, and
        how far off it can be because iOS rounds what it shows (half a step at each end).
    """
    start = parse_hotspot(meta.get("hotspot_counter_start"))
    end = parse_hotspot(meta.get("hotspot_counter_end"))
    if start is None or end is None:
        return {"bytes": None}
    return {
        "bytes": end[0] - start[0],
        "plus_minus": (start[1] + end[1]) // 2,
        "from": meta.get("hotspot_counter_start"),
        "to": meta.get("hotspot_counter_end"),
    }


def tiered_cost(mb: float):
    """
        USD for mb in one month at TELNYX_US_TIERS. None past the last captured tier.
    """
    if mb > TELNYX_US_TIERS[-1][0]:
        return None
    cost, low = 0.0, 0
    for high, price in TELNYX_US_TIERS:
        cost += max(0.0, min(mb, high) - low) * price
        low = high
    return cost


def load_run(name: str) -> tuple:
    run_dir = os.path.join(BENCH_DIR, "raw", name)
    meta_path = os.path.join(run_dir, "meta.json")
    if not os.path.exists(meta_path):
        sys.exit(f"No {meta_path}. Run bench/run.py first.")
    with open(meta_path, encoding="utf-8") as f:
        meta = json.load(f)
    if "end_unix_ms" not in meta:
        sys.exit(f"Run {name} has no end yet (still running, or stopped early).")
    return run_dir, meta


def baseline_rate(name: str) -> float:
    """
        SIM bytes per hour with the board off.
    """
    run_dir, meta = load_run(name)
    rows = read_sim_csv(os.path.join(run_dir, "sim_samples.csv"))
    delta = sim_delta(rows, meta["start_unix_ms"], meta["end_unix_ms"])
    hours = (meta["end_unix_ms"] - meta["start_unix_ms"]) / 3_600_000
    if delta["bytes"] is None or hours <= 0:
        sys.exit(f"Baseline run {name} has no usable SIM samples.")
    return delta["bytes"] / hours


def projection(bytes_per_reading: float, interval_s: int, price_per_mb, tiers: bool = False):
    mb = bytes_per_reading * (MONTH_S / interval_s) / MB
    if tiers:
        usd = tiered_cost(mb)
    else:
        usd = mb * price_per_mb if price_per_mb is not None else None
    return {
        "interval_s": interval_s,
        "mb_per_month": round(mb, 2),
        "usd_per_month": round(usd, 2) if usd is not None else None,
    }


def analyze(args) -> dict:
    run_dir, meta = load_run(args.run)
    config = meta["config"]
    if config.get("baseline"):
        rate = baseline_rate(args.run)
        return {"run": args.run, "baseline_bytes_per_hour": round(rate)}

    start, end = meta["start"], meta["end"]
    first_seq, last_seq = start["highest_seq"] + 1, end["highest_seq"]
    posts_path = os.path.join(run_dir, "device_posts.jsonl")
    if args.serial:
        lines = []
        for path in args.serial:
            with open(path, encoding="utf-8", errors="replace") as f:
                lines.extend(f)
        posts = parse_post_lines(lines, first_seq, last_seq)
        with open(posts_path, "w", encoding="utf-8") as f:
            for post in posts:
                f.write(json.dumps(post) + "\n")
    elif os.path.exists(posts_path):
        with open(posts_path, encoding="utf-8") as f:
            posts = [json.loads(line) for line in f if line.strip()]
    else:
        posts = []

    def received(snap: dict) -> int:
        return snap["counters"]["accepted"] + snap["counters"]["late"]

    hours = (meta["end_unix_ms"] - meta["start_unix_ms"]) / 3_600_000
    delivered = received(end) - received(start)
    # what the device produced: delivered plus the seqs still missing (gaps). the nominal count
    # (duration / interval) is off by one at the run's edges, so it's shown but not used.
    lost = end["counters"]["gaps"] - start["counters"]["gaps"]
    expected = delivered + max(lost, 0)
    # rejected readings were sent (and counted by the hotspot) but failed the backend's checks.
    # bytes per reading divides by everything sent; the delivery rate stays honest about them.
    rejected = end["counters"]["rejected"] - start["counters"]["rejected"]
    sent = delivered + rejected
    nominal = round(config["duration_min"] * 60 / config["interval_s"])

    rows = read_sim_csv(os.path.join(run_dir, "sim_samples.csv"))
    end_ms = meta["end_unix_ms"]
    if args.sim_csv:
        rows = read_sim_csv(args.sim_csv)
        end_ms += args.settle_min * 60000
    sim = sim_delta(rows, meta["start_unix_ms"], end_ms)
    hotspot = hotspot_delta(meta)

    baseline = baseline_rate(args.baseline) * hours if args.baseline else 0.0
    sim_bytes = sim["bytes"] - baseline if sim["bytes"] is not None else None
    if sim.get("counter_moves") == 0 and not args.sim_csv:
        # the counter lags (BENCHMARK.md 4): no movement means no data yet, not zero bytes.
        sim_bytes = None
    app_bytes = sum(p["tx_body"] + p["rx_body"] for p in posts if p["rx_body"] >= 0)

    result = {
        "run": args.run,
        "interval_s": config["interval_s"],
        "conn_mode": config["conn_mode"],
        "hours": round(hours, 2),
        "readings_expected": expected,
        "readings_nominal": nominal,
        "readings_delivered": delivered,
        "readings_rejected": rejected,
        "readings_sent": sent,
        "delivery_rate": round(delivered / expected, 4) if expected else None,
        "posts": len(posts),
        "posts_failed": sum(1 for p in posts if p["status"] != 200),
        "handshake_share": round(sum(p["hs"] == "y" for p in posts) / len(posts), 3)
        if posts else None,
        "tx_body": spread([p["tx_body"] for p in posts]),
        "rx_body": spread([p["rx_body"] for p in posts if p["rx_body"] >= 0]),
        "rtt_ms": spread([p["rtt_ms"] for p in posts if p["status"] == 200]),
        "app_bytes_per_reading": round(app_bytes / delivered, 1) if delivered else None,
        "sim": sim,
        "baseline_bytes": round(baseline),
        "sim_bytes_per_reading": round(sim_bytes / delivered, 1)
        if sim_bytes is not None and delivered else None,
        "hotspot": hotspot,
        "hotspot_bytes_per_reading": round(hotspot["bytes"] / sent, 1)
        if hotspot["bytes"] is not None and sent else None,
        "hotspot_plus_minus_per_reading": round(hotspot["plus_minus"] / sent, 1)
        if hotspot["bytes"] is not None and sent else None,
    }
    # the hotspot counter is the measure; the SIM counter only if there's no hotspot reading.
    per_reading, source = result["hotspot_bytes_per_reading"], "hotspot"
    if per_reading is None:
        per_reading, source = result["sim_bytes_per_reading"], "sim"
    if per_reading is not None and per_reading > 0:
        result["projection_source"] = source
        result["pricing"] = "telnyx_us_tiers" if args.telnyx_tiers else "flat"
        result["projections"] = [
            projection(per_reading, interval, args.price_per_mb, args.telnyx_tiers)
            for interval in sorted({5, 10, 60, config["interval_s"]})
        ]

    with open(os.path.join(run_dir, "results.json"), "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2)
    return result


def print_summary(r: dict):
    if "baseline_bytes_per_hour" in r:
        print(f"Run {r['run']} (baseline): {r['baseline_bytes_per_hour']} bytes/hour, board off.")
        return
    print(f"## Run {r['run']}: interval {r['interval_s']} s, conn_mode {r['conn_mode']}, "
          f"{r['hours']} h\n")
    print("| Measure | Value |\n|---|---|")
    print(f"| Readings delivered / produced | {r['readings_delivered']} / {r['readings_expected']}"
          f" ({r['delivery_rate']}); nominal {r['readings_nominal']} |")
    print(f"| Readings rejected by the backend (sent, counted in bytes) |"
          f" {r['readings_rejected']} |")
    print(f"| POSTs (failed) | {r['posts']} ({r['posts_failed']}) |")
    print(f"| TLS handshake share | {r['handshake_share']} |")
    for key in ("tx_body", "rx_body", "rtt_ms"):
        s = r[key]
        print(f"| {key} p50/p95/p99 | {s['p50']} / {s['p95']} / {s['p99']} (n={s['n']}) |")
    print(f"| App-layer bytes/reading (bodies only) | {r['app_bytes_per_reading']} |")
    hotspot = r["hotspot"]
    if hotspot["bytes"] is None:
        print("| Hotspot counter (board only) | not recorded |")
    else:
        print(f"| Hotspot counter (board only) | {hotspot['from']} -> {hotspot['to']}:"
              f" {hotspot['bytes']} ± {hotspot['plus_minus']} bytes |")
        print(f"| **Bytes/reading sent (hotspot)** | **{r['hotspot_bytes_per_reading']}**"
              f" ± {r['hotspot_plus_minus_per_reading']} (over {r['readings_sent']} sent) |")
    sim = r["sim"]
    print(f"| SIM counter | {sim.get('from')} -> {sim.get('to')} MB,"
          f" moved {sim.get('counter_moves')} times, last update {sim.get('to_updated_at')} |")
    print(f"| Baseline subtracted | {r['baseline_bytes']} bytes |")
    per_reading = r["sim_bytes_per_reading"]
    if per_reading is None:
        per_reading = "no data: the counter hasn't moved (rerun later with --sim-csv)"
    print(f"| SIM bytes/reading (cross-check; lags, includes the phone) | {per_reading} |")
    source = r.get("projection_source")
    pricing = "Telnyx US tiers, per SIM" if r.get("pricing") == "telnyx_us_tiers" else "flat"
    for p in r.get("projections", []):
        cost = f", ${p['usd_per_month']}/month ({pricing})" if p["usd_per_month"] is not None \
            else ""
        print(f"| Projected at {p['interval_s']} s (from {source}) |"
              f" {p['mb_per_month']} MB/month{cost} |")


def main():
    parser = argparse.ArgumentParser(description="Summarise one telemnyx benchmark run.")
    parser.add_argument("--run", required=True, help="Run name, as in bench/raw/<name>.")
    parser.add_argument("--serial", nargs="*", default=None,
                        help="Serial log(s) covering the run. (Default: the saved device_posts)")
    parser.add_argument("--baseline", default=None, help="Baseline run name to subtract, e.g. 0.")
    parser.add_argument("--price-per-mb", type=float, default=None,
                        help="USD per MB for the cost projection. (Default: none)")
    parser.add_argument("--telnyx-tiers", action="store_true", default=False,
                        help="Price projections with Telnyx's US pay-as-you-go tiers (per SIM).")
    parser.add_argument("--sim-csv", default=None,
                        help="A longer SIM sample file to take the end value from.")
    parser.add_argument("--settle-min", type=int, default=0,
                        help="With --sim-csv: take the end value this many minutes after the"
                        " run. (Default: 0)")
    args = parser.parse_args()
    print_summary(analyze(args))


if __name__ == "__main__":
    main()
