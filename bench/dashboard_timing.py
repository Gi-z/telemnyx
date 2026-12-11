#!/usr/bin/env python3
# How long tools/dashboard/index.html takes to refresh, measured from its request pattern: each
# refresh fetches GET /metrics and the selected device's GET /devices/<id> in parallel and draws
# when both are back ("first draw"), then fetches every other device in parallel so switching
# devices draws from memory ("all devices"). Rendering itself (a few ms) isn't included.
#
#   python3 bench/dashboard_timing.py [--refreshes 20] [--every 10] [--device esp32c6-01]
#
# Writes the per-refresh times to bench/raw/dashboard/timing-<utc>.json and prints percentiles.
# Standard library only.

import argparse
import concurrent.futures
import json
import os
import time
import urllib.request
from datetime import UTC, datetime

QUERY_URL = "https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com"
HERE = os.path.dirname(os.path.abspath(__file__))
TIMEOUT_S = 15  # the page's FETCH_TIMEOUT_MS


def get(base: str, path: str) -> tuple:
    """(path, seconds, body or None)"""
    start = time.monotonic()
    try:
        with urllib.request.urlopen(base + path, timeout=TIMEOUT_S) as response:
            body = json.load(response)
    except (OSError, ValueError):
        body = None
    return path, time.monotonic() - start, body


def percentile(values: list, q: float) -> float:
    v = sorted(values)
    return v[min(len(v) - 1, int(q * len(v)))]


def main():
    parser = argparse.ArgumentParser(description="Time the HTML dashboard's refreshes.")
    parser.add_argument("--refreshes", type=int, default=20, help="(Default: 20)")
    parser.add_argument("--every", type=float, default=10,
                        help="s between refreshes (Default: 10)")
    parser.add_argument("--device", default="esp32c6-01", help="the selected device")
    parser.add_argument("--query-url", default=QUERY_URL)
    args = parser.parse_args()

    rows = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        for i in range(args.refreshes):
            tick = time.monotonic()
            first = [pool.submit(get, args.query_url, p)
                     for p in ("/metrics", f"/devices/{args.device}")]
            results = [f.result() for f in first]
            first_draw = time.monotonic() - tick
            metrics = results[0][2] or {}
            others = [d for d in (metrics.get("devices") or {}) if d != args.device]
            rest = [f.result() for f in [pool.submit(get, args.query_url, f"/devices/{d}")
                                         for d in others]]
            all_devices = time.monotonic() - tick
            failed = sum(1 for r in results + rest if r[2] is None)
            rows.append({
                "first_draw_s": round(first_draw, 3),
                "all_devices_s": round(all_devices, 3),
                "requests": len(results) + len(rest),
                "failed": failed,
                "per_request_s": {path: round(s, 3) for path, s, _ in results + rest},
            })
            print(f"{i + 1:2d}  first draw {first_draw:5.2f} s  all devices {all_devices:5.2f} s"
                  f"  requests {len(results) + len(rest)}  failed {failed}")
            time.sleep(max(0.0, args.every - (time.monotonic() - tick)))

    summary = {}
    for key in ("first_draw_s", "all_devices_s"):
        values = [r[key] for r in rows]
        summary[key] = {"p50": percentile(values, 0.5), "p95": percentile(values, 0.95),
                        "max": max(values), "n": len(values)}
    print(json.dumps(summary))

    now = datetime.now(UTC)
    out_dir = os.path.join(HERE, "raw", "dashboard")
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, f"timing-{now.strftime('%Y%m%dT%H%MZ')}.json")
    with open(path, "w") as f:
        json.dump({"utc": now.isoformat(timespec="seconds"), "args": vars(args),
                   "summary": summary, "refreshes": rows}, f, indent=1)
    print(f"wrote {os.path.relpath(path)}")


if __name__ == "__main__":
    main()
