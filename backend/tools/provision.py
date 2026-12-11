#!/usr/bin/env python3
# Writes the backend's KV records (ARCHITECTURE.md) over the KV REST API:
#
#   python backend/tools/provision.py device --sim <sim_card_id>   device/{DEVICE_ID} from .env
#   python backend/tools/provision.py alerts --temp-high 8         config/alerts
#   python backend/tools/provision.py cfg --ver 2 --interval 60 --conn-mode 1
#                                                                  config/device/{DEVICE_ID}
#   python backend/tools/provision.py show                         what's stored (keys redacted)
#
# Reads DEVICE_ID, KEY_ID, DEVICE_SECRET and TELNYX_API_KEY from .env in the repo root, and the KV
# namespace id from backend/telemnyx-ingest/telnyx.toml. Never prints a secret or the API key.
# Standard library only.

import argparse
import json
import os
import re
import sys
import tomllib
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.join(os.path.dirname(__file__), "..", "..")
ENV_PATH = os.path.join(ROOT, ".env")
MANIFEST_PATH = os.path.join(ROOT, "backend", "telemnyx-ingest", "telnyx.toml")
API_BASE = "https://api.telnyx.com/v2"
HTTP_TIMEOUT = 20  # s
USER_AGENT = "telemnyx-tools/1"
SECRET_HEX = re.compile(r"^[0-9a-f]{64}$")
DEVICE_FIELDS = ("DEVICE_ID", "KEY_ID", "DEVICE_SECRET")  # per board; --device-env overrides


def read_env(path: str) -> dict:
    if not os.path.exists(path):
        sys.exit(f"No .env at {os.path.abspath(path)}.")
    values = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            values[key.strip()] = value.strip().strip('"').strip("'")
    return values


def require(env: dict, key: str) -> str:
    if not env.get(key):
        sys.exit(f"{key} is missing or empty in .env.")
    return env[key]


def kv_namespace_id() -> str:
    with open(MANIFEST_PATH, "rb") as f:
        manifest = tomllib.load(f)
    try:
        return manifest["storage"]["kv"]["IOT"]["id"]
    except KeyError:
        sys.exit(f"No [storage.kv.IOT] id in {MANIFEST_PATH}.")


class Kv:
    def __init__(self, api_key: str, namespace_id: str):
        self.api_key = api_key
        self.base = f"{API_BASE}/storage/kvs/{namespace_id}/keys/"

    def request(self, method: str, key: str, body: bytes = None) -> bytes:
        request = urllib.request.Request(
            self.base + urllib.parse.quote(key, safe="/"),
            data=body,
            method=method,
            headers={"Authorization": f"Bearer {self.api_key}", "User-Agent": USER_AGENT},
        )
        with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT) as response:
            return response.read()

    def get(self, key: str):
        try:
            return self.request("GET", key).decode("utf-8")
        except urllib.error.HTTPError as e:
            if e.code == 404:
                return None
            raise

    def put(self, key: str, value: dict):
        self.request("PUT", key, json.dumps(value, separators=(",", ":")).encode("utf-8"))


def redact(raw: str) -> str:
    """
        A device record with each key replaced by its length, for printing.
    """
    try:
        record = json.loads(raw)
    except ValueError:
        return raw
    if isinstance(record, dict) and isinstance(record.get("keys"), dict):
        record["keys"] = {kid: f"<{len(v)} hex chars>" for kid, v in record["keys"].items()}
    return json.dumps(record)


def provision_device(kv: Kv, env: dict, sim_card_id: str):
    device_id = require(env, "DEVICE_ID")
    key_id = require(env, "KEY_ID")
    secret = require(env, "DEVICE_SECRET").lower()
    if not SECRET_HEX.match(secret):
        sys.exit("DEVICE_SECRET must be 64 hex chars (what gen_nvs.py writes).")

    # keep keys already stored, so rotation can add k2 while k1 still works.
    key = f"device/{device_id}"
    existing = kv.get(key)
    record = json.loads(existing) if existing else {}
    keys = record.get("keys") if isinstance(record.get("keys"), dict) else {}
    keys[key_id] = secret
    record = {
        "sim_card_id": sim_card_id or record.get("sim_card_id", ""),
        "keys": keys,
        "active_kid": key_id,
    }
    kv.put(key, record)
    print(f"Wrote {key}: {redact(json.dumps(record))}")


def main():
    parser = argparse.ArgumentParser(description="Write telemnyx backend records to KV.")
    parser.add_argument("--device-env", default=None,
                        help="Take DEVICE_ID, KEY_ID and DEVICE_SECRET from this file instead of"
                        " .env, for a second board (e.g. board2.env). TELNYX_API_KEY still comes"
                        " from .env. (Default: .env)")
    sub = parser.add_subparsers(dest="command", required=True)

    device = sub.add_parser("device", help="device/{DEVICE_ID}: KEY_ID, DEVICE_SECRET from .env.")
    device.add_argument("--sim", default="", help="SIM card id (bench/sim_poll.py --list).")

    alerts = sub.add_parser("alerts", help="config/alerts. Unset values keep the backend default.")
    alerts.add_argument("--temp-high", type=float, help="Alert above this, in C. (Default: 8)")
    alerts.add_argument("--consecutive", type=int, help="Readings in a row. (Default: 3)")
    alerts.add_argument("--hysteresis", type=float, help="Clears this far below. (Default: 0.5)")
    alerts.add_argument("--silent-after", type=int, help="Watchdog, seconds. (Default: 180)")

    cfg = sub.add_parser("cfg", help="config/device/{DEVICE_ID}, sent to the device as cfg.")
    cfg.add_argument("--ver", type=int, required=True, help="Bump it for the device to apply.")
    cfg.add_argument("--interval", type=int, required=True, help="Seconds, 5-3600.")
    cfg.add_argument("--conn-mode", type=int, required=True, help="0 fresh, 1 keep-alive.")

    sub.add_parser("show", help="Print the stored records (keys redacted).")
    args = parser.parse_args()

    env = read_env(ENV_PATH)
    if args.device_env:
        # all three come from the board's own file. never fall back to .env's: that's another
        # board's identity, and writing its key under a new ID would share one secret.
        device_env = read_env(args.device_env)
        for name in DEVICE_FIELDS:
            env.pop(name, None)
            if device_env.get(name):
                env[name] = device_env[name]
    kv = Kv(require(env, "TELNYX_API_KEY"), kv_namespace_id())
    device_id = require(env, "DEVICE_ID")

    try:
        if args.command == "device":
            provision_device(kv, env, args.sim)
        elif args.command == "alerts":
            given = {
                "temp_high_c": args.temp_high,
                "consecutive": args.consecutive,
                "hysteresis_c": args.hysteresis,
                "silent_after_s": args.silent_after,
            }
            existing = kv.get("config/alerts")
            config = json.loads(existing) if existing else {}
            config.update({k: v for k, v in given.items() if v is not None})
            kv.put("config/alerts", config)
            print(f"Wrote config/alerts: {json.dumps(config)}")
        elif args.command == "cfg":
            config = {"ver": args.ver, "interval_s": args.interval, "conn_mode": args.conn_mode}
            kv.put(f"config/device/{device_id}", config)
            print(f"Wrote config/device/{device_id}: {json.dumps(config)}")
        elif args.command == "show":
            for key in [f"device/{device_id}", "config/alerts", f"config/device/{device_id}"]:
                raw = kv.get(key)
                print(f"{key}: {redact(raw) if raw is not None else '(not set)'}")
    except urllib.error.HTTPError as e:
        sys.exit(f"KV API error: HTTP {e.code} {e.reason}")


if __name__ == "__main__":
    main()
