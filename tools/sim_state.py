#!/usr/bin/env python3
# Shows, disables or re-enables a SIM card through the Telnyx Wireless API. Demo step 5: disable
# the board's SIM, watch the backend mark the device silent with cause sim_problem while the
# canary stays healthy, then re-enable it.
#
#   python tools/sim_state.py status
#   python tools/sim_state.py disable
#   python tools/sim_state.py enable
#
# The SIM is the one mapped to DEVICE_ID in KV (device/{id}.sim_card_id), or --sim. Reads
# TELNYX_API_KEY and DEVICE_ID from .env. Never prints the key. Standard library only.
#
# Disabling the eSIM also cuts the iPhone's own cellular data, and with it the hotspot's internet.

import argparse
import json
import os
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "backend", "tools"))

from provision import API_BASE, ENV_PATH, Kv, kv_namespace_id, read_env, require  # noqa: E402

HTTP_TIMEOUT = 20  # s
USER_AGENT = "telemnyx-tools/1"
WAIT_POLL_S = 5


def api(key: str, method: str, path: str) -> dict:
    request = urllib.request.Request(
        f"{API_BASE}{path}",
        method=method,
        data=b"{}" if method == "POST" else None,
        headers={
            "Authorization": f"Bearer {key}",
            "Accept": "application/json",
            "Content-Type": "application/json",
            "User-Agent": USER_AGENT,
        },
    )
    with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT) as response:
        return json.load(response)


def describe(sim: dict) -> str:
    status = (sim.get("status") or {}).get("value")
    used = sim.get("current_billing_period_consumed_data") or {}
    return f"status={status} consumed={used.get('amount')} {used.get('unit')}"


def wait_for(key: str, sim_id: str, wanted: str, timeout_s: int):
    """
        Disable and enable are asynchronous: the SIM passes through disabling/enabling.
    """
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        sim = api(key, "GET", f"/sim_cards/{sim_id}")["data"]
        print(f"{time.strftime('%H:%M:%S')} {describe(sim)}", flush=True)
        if (sim.get("status") or {}).get("value") == wanted:
            return
        time.sleep(WAIT_POLL_S)
    print(f"Not {wanted} after {timeout_s} s; check the portal.")


def main():
    parser = argparse.ArgumentParser(description="Show, disable or enable the device's SIM card.")
    parser.add_argument("action", choices=["status", "disable", "enable"], help="What to do.")
    parser.add_argument("--sim", default=None,
                        help="SIM card id. (Default: device/{DEVICE_ID}.sim_card_id in KV)")
    parser.add_argument("--wait", type=int, default=120,
                        help="Seconds to wait for the new state. (Default: 120)")
    args = parser.parse_args()

    env = read_env(ENV_PATH)
    key = require(env, "TELNYX_API_KEY")
    sim_id = args.sim
    if not sim_id:
        device_id = require(env, "DEVICE_ID")
        record = json.loads(Kv(key, kv_namespace_id()).get(f"device/{device_id}") or "{}")
        sim_id = record.get("sim_card_id")
        if not sim_id:
            sys.exit(f"device/{device_id} in KV has no sim_card_id; give --sim.")

    try:
        if args.action == "status":
            print(describe(api(key, "GET", f"/sim_cards/{sim_id}")["data"]))
            return
        sim = api(key, "POST", f"/sim_cards/{sim_id}/actions/{args.action}")["data"]
        print(f"{args.action} requested: {describe(sim)}", flush=True)
        wait_for(key, sim_id, "disabled" if args.action == "disable" else "enabled", args.wait)
    except urllib.error.HTTPError as e:
        detail = e.read()[:300].decode(errors="replace")
        sys.exit(f"Telnyx API error: HTTP {e.code} {e.reason}: {detail}")


if __name__ == "__main__":
    main()
