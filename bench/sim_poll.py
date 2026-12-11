#!/usr/bin/env python3
# Polls a SIM card's data counter through the Telnyx Wireless API: the benchmark's ground truth
# (handoff 8). Also lists the account's SIM cards, to find the SIM id.
#
#   python bench/sim_poll.py --list
#   python bench/sim_poll.py --sim <sim_card_id> --every 60 --out bench/raw/0/sim_samples.csv
#
# Reads TELNYX_API_KEY from .env in the repo root (git-ignored). Never prints the key.
# Standard library only.

import argparse
import csv
import json
import os
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone

API_BASE = "https://api.telnyx.com/v2"
ENV_PATH = os.path.join(os.path.dirname(__file__), "..", ".env")
HTTP_TIMEOUT = 20  # s
USER_AGENT = "telemnyx-bench/1"

CSV_FIELDS = ["utc", "unix_ms", "status", "consumed", "unit", "updated_at", "changed"]


def read_api_key(path: str) -> str:
    """
        Returns TELNYX_API_KEY from the .env file at path, or exits with a message.
    """
    if not os.path.exists(path):
        sys.exit(f"No .env at {os.path.abspath(path)}. Add TELNYX_API_KEY to it.")

    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line.startswith("TELNYX_API_KEY="):
                key = line.split("=", 1)[1].strip().strip('"').strip("'")
                if key:
                    return key

    sys.exit("TELNYX_API_KEY is missing or empty in .env.")


def api_get(key: str, path: str) -> dict:
    request = urllib.request.Request(
        f"{API_BASE}{path}",
        headers={
            "Authorization": f"Bearer {key}",
            "Accept": "application/json",
            "User-Agent": USER_AGENT,
        },
    )
    with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT) as response:
        return json.load(response)


def describe_amount(amount: dict) -> str:
    if not amount:
        return "-"
    return f"{amount.get('amount')} {amount.get('unit')}"


def list_sims(key: str):
    page = 1
    while True:
        body = api_get(key, f"/sim_cards?page[number]={page}&page[size]=50")
        for sim in body.get("data", []):
            print(
                f"id={sim.get('id')} type={sim.get('type')}"
                f" status={(sim.get('status') or {}).get('value')}"
                f" consumed={describe_amount(sim.get('current_billing_period_consumed_data'))}"
                f" data_limit={describe_amount(sim.get('data_limit'))}"
                f" group={sim.get('sim_card_group_id')}"
            )

        meta = body.get("meta") or {}
        if page >= meta.get("total_pages", 1):
            break
        page += 1


def poll(key: str, sim_id: str, every_s: int, out_path: str):
    """
        Appends one row per poll to out_path. "changed" marks the samples where the counter moved,
        which is what shows how often it updates and how it rounds.
    """
    if os.path.dirname(out_path):
        os.makedirs(os.path.dirname(out_path), exist_ok=True)
    last_consumed = None
    while True:
        now = datetime.now(timezone.utc)
        try:
            sim = api_get(key, f"/sim_cards/{sim_id}")["data"]
        except (OSError, KeyError, ValueError) as e:
            # URLError, timeouts and dropped connections are all OSError. keep polling: a missed
            # sample is a gap in the CSV, not the end of the run.
            print(f"{now.isoformat(timespec='seconds')} poll failed: {e}", flush=True)
            if isinstance(e, urllib.error.HTTPError) and e.code == 401:
                key = read_api_key(ENV_PATH)  # the key was rotated: pick up the new one
            time.sleep(every_s)
            continue

        consumed = sim.get("current_billing_period_consumed_data") or {}
        amount = consumed.get("amount")
        changed = last_consumed is not None and amount != last_consumed
        row = {
            "utc": now.isoformat(timespec="seconds"),
            "unix_ms": int(now.timestamp() * 1000),
            "status": (sim.get("status") or {}).get("value"),
            "consumed": amount,
            "unit": consumed.get("unit"),
            "updated_at": sim.get("updated_at"),
            "changed": "y" if changed else "n",
        }
        # open per row, not once: if the file is replaced while polling (a git checkout or
        # commit tool rewriting it), a long-held handle keeps writing to the old, unlinked file.
        new_file = not os.path.exists(out_path)
        with open(out_path, "a", newline="", encoding="utf-8") as f:
            writer = csv.DictWriter(f, fieldnames=CSV_FIELDS)
            if new_file:
                writer.writeheader()
            writer.writerow(row)

        if last_consumed is None or changed:
            print(
                f"{row['utc']} consumed={amount} {row['unit']} status={row['status']}"
                f"{' (changed)' if changed else ''}",
                flush=True,
            )
        last_consumed = amount
        time.sleep(every_s)


def main():
    parser = argparse.ArgumentParser(description="Poll a Telnyx SIM card's data counter.")
    parser.add_argument("--list", action="store_true", default=False,
                        help="List the account's SIM cards and exit.")
    parser.add_argument("--sim", default=None, help="SIM card id (from --list).")
    parser.add_argument("--every", type=int, default=60,
                        help="Seconds between polls. (Default: 60)")
    parser.add_argument("--out", default=None, help="CSV file to append samples to.")
    args = parser.parse_args()

    key = read_api_key(ENV_PATH)

    try:
        if args.list:
            list_sims(key)
            return
        if not args.sim or not args.out:
            sys.exit("Give --sim and --out, or --list.")
        poll(key, args.sim, args.every, args.out)
    except urllib.error.HTTPError as e:
        sys.exit(f"Telnyx API error: HTTP {e.code} {e.reason}")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
