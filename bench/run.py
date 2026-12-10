#!/usr/bin/env python3
# Runs one benchmark configuration (handoff 8) against the real board:
#
#   python bench/run.py --config bench/configs/A.toml
#
# 1. writes interval_s and conn_mode to KV (config/device/{DEVICE_ID}) with a new cfg ver,
# 2. waits until the board's readings carry that cfg_ver (it applied it),
# 3. for duration_min: samples the SIM data counter and the device's /devices state,
# 4. writes bench/raw/<name>/{meta.json, sim_samples.csv, device_snapshots.jsonl}.
#
# A config with baseline = true skips 1-2 and only samples the SIM (run 0: board off).
# The serial log is the owner's capture; bench/analyze.py reads it afterwards.
#
# Reads TELNYX_API_KEY and DEVICE_ID from .env. Never prints the key. Standard library only.

import argparse
import csv
import json
import os
import subprocess
import sys
import time
import tomllib
import urllib.error
import urllib.request
from datetime import datetime, timezone

BENCH_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(BENCH_DIR)
sys.path.insert(0, os.path.join(ROOT, "backend", "tools"))
sys.path.insert(0, BENCH_DIR)

from provision import ENV_PATH, Kv, kv_namespace_id, read_env, require  # noqa: E402
from sim_poll import CSV_FIELDS, api_get  # noqa: E402

QUERY_URL = "https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com"
INGEST_URL = "https://telemnyx-ingest-a868f254-6.telnyxcompute.com"
HTTP_TIMEOUT = 30  # s
USER_AGENT = "telemnyx-bench/1"
SNAPSHOT_EVERY_S = 300
ACK_POLL_S = 10


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def log(message: str):
    print(f"{utc_now()} {message}", flush=True)


def get_json(url: str) -> dict:
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT) as response:
        return json.load(response)


def load_config(path: str) -> dict:
    with open(path, "rb") as f:
        config = tomllib.load(f)
    if "name" not in config or "duration_min" not in config:
        sys.exit(f"{path}: needs name and duration_min.")
    if not config.get("baseline", False):
        for key in ("interval_s", "conn_mode"):
            if key not in config:
                sys.exit(f"{path}: needs {key} (or baseline = true).")
        if not 5 <= config["interval_s"] <= 3600 or config["conn_mode"] not in (0, 1, 2):
            sys.exit(f"{path}: interval_s 5-3600, conn_mode 0-2.")
    return config


def git_sha() -> str:
    try:
        return subprocess.run(
            ["git", "-C", ROOT, "rev-parse", "--short", "HEAD"],
            capture_output=True, text=True, check=True,
        ).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def device_state(device_id: str) -> dict:
    return get_json(f"{QUERY_URL}/devices/{device_id}")


def snapshot(device_id: str) -> dict:
    """
        The fields of /devices/{id} a run needs: seq, counters, lag and the last reading.
    """
    view = device_state(device_id)
    health = view["device_health"]
    last = health.get("last_reading") or {}
    return {
        "utc": utc_now(),
        "unix_ms": int(time.time() * 1000),
        "status": health["status"],
        "highest_seq": health["highest_seq"],
        "boot_id": health["boot_id"],
        "counters": health["counters"],
        "lag_ms": health["lag_ms"],
        "cfg_ver": last.get("cfg_ver", 0),
    }


def write_cfg(kv: Kv, device_id: str, config: dict) -> int:
    """
        Writes the run's cfg with ver one above the stored one. Returns the new ver.
    """
    key = f"config/device/{device_id}"
    existing = kv.get(key)
    ver = (json.loads(existing).get("ver", 0) if existing else 0) + 1
    cfg = {"ver": ver, "interval_s": config["interval_s"], "conn_mode": config["conn_mode"]}
    kv.put(key, cfg)
    log(f"Wrote {key}: {json.dumps(cfg)}")
    return ver


def wait_for_ack(device_id: str, ver: int, timeout_s: int) -> dict:
    """
        The board applies a cfg from the response to its next POST; readings after that carry
        cfg_ver. Waits for the first such reading.
    """
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            snap = snapshot(device_id)
            if snap["cfg_ver"] == ver:
                log(f"Board applied cfg_ver={ver}. highest_seq={snap['highest_seq']}")
                return snap
        except (urllib.error.URLError, TimeoutError, KeyError, ValueError) as e:
            log(f"Query failed: {e}")
        time.sleep(ACK_POLL_S)
    sys.exit(f"The board didn't report cfg_ver={ver} within {timeout_s} s. Is it on and posting?")


def sample_sim(key: str, sim_id: str) -> dict:
    now = datetime.now(timezone.utc)
    sim = api_get(key, f"/sim_cards/{sim_id}")["data"]
    consumed = sim.get("current_billing_period_consumed_data") or {}
    return {
        "utc": now.isoformat(timespec="seconds"),
        "unix_ms": int(now.timestamp() * 1000),
        "status": (sim.get("status") or {}).get("value"),
        "consumed": consumed.get("amount"),
        "unit": consumed.get("unit"),
        "updated_at": sim.get("updated_at"),
        "changed": "n",
    }


def ask(prompt: str, enabled: bool) -> str:
    if not enabled:
        return ""
    try:
        return input(f"{prompt} (Enter to skip): ").strip()
    except EOFError:
        return ""


def run(config: dict, sim_every_s: int, prompts: bool):
    env = read_env(ENV_PATH)
    api_key = require(env, "TELNYX_API_KEY")
    device_id = require(env, "DEVICE_ID")
    kv = Kv(api_key, kv_namespace_id())
    record = json.loads(kv.get(f"device/{device_id}") or "{}")
    sim_id = record.get("sim_card_id")
    if not sim_id:
        sys.exit(f"device/{device_id} in KV has no sim_card_id (provision.py device --sim ...).")

    out_dir = os.path.join(BENCH_DIR, "raw", config["name"])
    if os.path.exists(os.path.join(out_dir, "meta.json")):
        sys.exit(f"{out_dir} already has a run. Move it away or pick another name.")
    os.makedirs(out_dir, exist_ok=True)
    baseline = config.get("baseline", False)

    meta = {
        "config": config,
        "device_id": device_id,
        "git_sha": git_sha(),
        "ingest_build": get_json(f"{INGEST_URL}/healthz").get("build"),
        "hotspot_counter_start": ask("iOS hotspot usage now (Settings > Cellular)", prompts),
        "field_test": ask("Field Test Mode RSRP/RSRQ/band (screenshot saved too?)", prompts),
    }

    start_snap = None
    if not baseline:
        ver = write_cfg(kv, device_id, config)
        meta["cfg_ver"] = ver
        start_snap = wait_for_ack(device_id, ver, 3 * config["interval_s"] + 120)

    start_ms = int(time.time() * 1000)
    end_ms = start_ms + config["duration_min"] * 60000
    meta["start_utc"] = utc_now()
    meta["start_unix_ms"] = start_ms
    meta["start"] = start_snap
    with open(os.path.join(out_dir, "meta.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2)
    log(f"Run {config['name']} started. Ends in {config['duration_min']} min.")

    sim_path = os.path.join(out_dir, "sim_samples.csv")
    snap_path = os.path.join(out_dir, "device_snapshots.jsonl")
    last_consumed = None
    next_snapshot = 0.0
    with open(sim_path, "w", newline="", encoding="utf-8") as sim_file, \
            open(snap_path, "w", encoding="utf-8") as snap_file:
        writer = csv.DictWriter(sim_file, fieldnames=CSV_FIELDS)
        writer.writeheader()
        while True:
            now = time.time()
            try:
                row = sample_sim(api_key, sim_id)
                if last_consumed is not None and row["consumed"] != last_consumed:
                    row["changed"] = "y"
                    log(f"SIM counter moved: {last_consumed} -> {row['consumed']} {row['unit']}")
                last_consumed = row["consumed"]
                writer.writerow(row)
                sim_file.flush()
            except (OSError, KeyError, ValueError) as e:
                # URLError, timeouts and dropped connections are all OSError. a missed sample is a gap in the CSV, not the end of the run.
                log(f"SIM poll failed: {e}")
                if isinstance(e, urllib.error.HTTPError) and e.code == 401:
                    # the key was rotated during the run: pick up the new one from .env.
                    api_key = require(read_env(ENV_PATH), "TELNYX_API_KEY")

            if not baseline and now >= next_snapshot:
                try:
                    snap_file.write(json.dumps(snapshot(device_id)) + "\n")
                    snap_file.flush()
                except (urllib.error.URLError, TimeoutError, KeyError, ValueError) as e:
                    log(f"Query failed: {e}")
                next_snapshot = now + SNAPSHOT_EVERY_S

            if now * 1000 >= end_ms:
                break
            time.sleep(min(sim_every_s, max(1.0, end_ms / 1000 - now)))

    meta["end_utc"] = utc_now()
    meta["end_unix_ms"] = int(time.time() * 1000)
    meta["end"] = None if baseline else snapshot(device_id)
    meta["hotspot_counter_end"] = ask("iOS hotspot usage counter now", prompts)
    with open(os.path.join(out_dir, "meta.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, indent=2)

    log(f"Run {config['name']} done: {out_dir}")
    if not baseline:
        print(
            f"Next: python bench/analyze.py --run {config['name']} --serial <your serial log>"
            " (extracts the run's POST lines into the run directory)."
        )


def main():
    parser = argparse.ArgumentParser(description="Run one telemnyx benchmark configuration.")
    parser.add_argument("--config", required=True, help="Run config, e.g. bench/configs/A.toml.")
    parser.add_argument("--sim-every", type=int, default=60,
                        help="Seconds between SIM counter samples. (Default: 60)")
    parser.add_argument("--no-prompt", action="store_true", default=False,
                        help="Don't ask for the hotspot counter and Field Test values.")
    args = parser.parse_args()

    try:
        run(load_config(args.config), args.sim_every, not args.no_prompt)
    except urllib.error.HTTPError as e:
        sys.exit(f"HTTP error: {e.code} {e.reason} ({e.url})")
    except KeyboardInterrupt:
        sys.exit("Stopped. The run directory has what was recorded so far.")


if __name__ == "__main__":
    main()
