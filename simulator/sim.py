#!/usr/bin/env python3
"""
A fake device that speaks the same wire protocol as the ESP32: same schema, same HMAC-SHA256.

Commands:
  provision  write device/sim-* records to the backend KV, keys into keys.json (git-ignored)
  remove     delete device/sim-* from KV and keys.json (the actor state survives)
  run        run one edge-case mode against the live backend, optionally --assert the counters
  canary     one reading every N seconds, forever, surviving errors (demo step 5)

Secrets stay in .env (Telnyx API key) and keys.json (device secrets); nothing is printed raw.
Standard library at runtime; the KV client comes from backend/tools/provision.py.
"""

import argparse
import hashlib
import hmac
import http.client
import json
import os
import random
import re
import secrets
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from datetime import UTC, datetime

_TOOLS_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "backend", "tools")
sys.path.insert(0, _TOOLS_DIR)
import provision

INGEST_URL = "https://telemnyx-ingest-a868f254-6.telnyxcompute.com/ingest"
QUERY_URL = "https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com"
KEYS_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "keys.json")

DEFAULT_TEMP_C = 4.0  # cold room; far below the live temp-high alert (33 C), so runs never tip it
DEFAULT_RH_PCT = 45.0
DEFAULT_PRESSURE_HPA = 850.1
DEFAULT_WIFI_RSSI_DBM = -47
KID = "k1"
SIM_ID = re.compile(r"^sim-[a-z0-9-]{1,28}$")
SEEDED_RNG = 1  # default shuffle seed, so the reorder plan is reproducible in tests

MODES = ["normal", "dup", "reorder", "burst", "gap", "reboot", "skew", "malformed", "too_old"]
COUNTERS = ["accepted", "late", "duplicate", "rejected", "gaps"]


def utcnow() -> str:
    """One timestamp the way the spec asks: UTC."""
    return datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")


def sign_body(secret_hex: str, body: bytes) -> str:
    """HMAC-SHA256 over the exact body bytes, lowercase hex, like the firmware's sign_body()."""
    return hmac.new(bytes.fromhex(secret_hex), body, hashlib.sha256).hexdigest()


def post_body(
    ingest_url: str,
    device_id: str,
    key_id: str,
    secret_hex: str,
    body: bytes,
    signature: str | None = None,
    keepalive: "KeepAlive | None" = None,
) -> tuple[int, int, object]:
    """One POST /ingest. Returns (status, rtt_ms, parsed JSON or raw text).

    keepalive None: a fresh connection and TLS handshake per POST (conn_mode 0).
    """
    headers = {
        "Content-Type": "application/json",
        "X-Device-Id": device_id,
        "X-Key-Id": key_id,
        "X-Signature": signature if signature is not None else sign_body(secret_hex, body),
    }
    start = time.monotonic()
    if keepalive is not None:
        status, raw = keepalive.post(headers, body)
    else:
        request = urllib.request.Request(ingest_url, data=body, method="POST", headers=headers)
        try:
            with urllib.request.urlopen(request, timeout=provision.HTTP_TIMEOUT) as response:
                raw, status = response.read(), response.status
        except urllib.error.HTTPError as e:
            raw, status = e.read(), e.code
    rtt_ms = int((time.monotonic() - start) * 1000)
    try:
        return status, rtt_ms, json.loads(raw.decode("utf-8"))
    except ValueError:
        return status, rtt_ms, raw.decode("utf-8", "replace")


class KeepAlive:
    """One persistent HTTPS connection reused for every POST, like the firmware's conn_mode 1.

    Reconnects on the next POST after the server or network closes it; counts handshakes.
    """

    def __init__(self, ingest_url: str):
        u = urllib.parse.urlsplit(ingest_url)
        self.host, self.port, self.path = u.hostname, u.port or 443, u.path or "/"
        self.conn: http.client.HTTPSConnection | None = None
        self.handshakes = 0

    def close(self) -> None:
        if self.conn is not None:
            self.conn.close()
            self.conn = None

    def post(self, headers: dict, body: bytes) -> tuple[int, bytes]:
        # a reused connection may have been closed while idle: retry once on a fresh one.
        for attempt in (0, 1):
            fresh = self.conn is None
            if fresh:
                self.conn = http.client.HTTPSConnection(
                    self.host, self.port, timeout=provision.HTTP_TIMEOUT
                )
                self.handshakes += 1
            try:
                self.conn.request("POST", self.path, body=body, headers=headers)
                response = self.conn.getresponse()
                raw = response.read()
                if response.will_close:
                    self.close()
                return response.status, raw
            except (http.client.HTTPException, OSError):
                self.close()
                if fresh or attempt == 1:
                    raise
        raise AssertionError("unreachable")


def send_batch(
    ingest_url: str,
    device_id: str,
    entry: dict,
    readings: list[dict],
    keepalive: "KeepAlive | None" = None,
) -> tuple[int, int, object]:
    """Sign and POST one batch as compact JSON; the signature covers the exact bytes sent."""
    body = json.dumps(readings, separators=(",", ":")).encode("utf-8")
    return post_body(
        ingest_url, device_id, entry["kid"], entry["secret"], body, keepalive=keepalive
    )


def get_device(query_url: str, device_id: str) -> dict | None:
    """GET /devices/{id}; None when the device is not provisioned in KV (404)."""
    request = urllib.request.Request(f"{query_url}/devices/{device_id}")
    try:
        with urllib.request.urlopen(request, timeout=provision.HTTP_TIMEOUT) as response:
            return json.loads(response.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return None
        raise


def kv_delete(kv: "provision.Kv", key: str) -> bool:
    """DELETE one KV key. True if it existed, False when already gone (404)."""
    try:
        kv.request("DELETE", key)
        return True
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return False
        raise


def load_keys() -> dict:
    if not os.path.exists(KEYS_PATH):
        return {}
    with open(KEYS_PATH, encoding="utf-8") as f:
        return json.load(f)


def save_keys(keys: dict) -> None:
    """Atomic write with 0600: this file is the only home of the sim secrets."""
    tmp = KEYS_PATH + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(keys, f, indent=2, sort_keys=True)
        f.write("\n")
    os.chmod(tmp, 0o600)
    os.replace(tmp, KEYS_PATH)


def open_kv() -> "provision.Kv":
    env = provision.read_env(provision.ENV_PATH)
    return provision.Kv(provision.require(env, "TELNYX_API_KEY"), provision.kv_namespace_id())


def device_entry(device: str) -> dict:
    entry = load_keys().get(device)
    if entry is None:
        sys.exit(f"{device} is not in keys.json. Run: python3 sim.py provision --device {device}")
    return entry


# --- response state (handoff 3.4): the actor outlives the KV record -------------


def counters_of(view: dict | None) -> dict:
    health = (view or {}).get("device_health") or {}
    return dict(health.get("counters") or {c: 0 for c in COUNTERS})


def highest_of(view: dict | None) -> int | None:
    return ((view or {}).get("device_health") or {}).get("highest_seq")


def boot_of(view: dict | None) -> int | None:
    return ((view or {}).get("device_health") or {}).get("boot_id")


def lag_p95_of(view: dict | None) -> float | None:
    return (((view or {}).get("device_health") or {}).get("lag_ms") or {}).get("p95")


def start_seq(highest: int | None) -> int:
    """Always start above the reported highest seq (or 1 for a fresh actor)."""
    return 1 if highest is None else highest + 1


# --- readings and plans (pure functions; test_sim.py checks them) ---------------


def make_reading(
    device_id: str,
    boot_id: int,
    seq: int,
    ts_ms: int,
    ts_synced: bool = True,
    temp_c: float = DEFAULT_TEMP_C,
    reset_reason: str | None = None,
) -> dict:
    """One schema-valid reading. ts must be 0 when ts_synced is false (schema if/then)."""
    reading = {
        "v": 1,
        "device_id": device_id,
        "boot_id": boot_id,
        "seq": seq,
        "ts": 0 if not ts_synced else ts_ms,
        "ts_synced": ts_synced,
        "uptime_ms": 0,
        "temp_c": temp_c,
        "rh_pct": DEFAULT_RH_PCT,
        "pressure_hpa": DEFAULT_PRESSURE_HPA,
        "motion_count": 0,
        "wifi_rssi_dbm": DEFAULT_WIFI_RSSI_DBM,
        "queue_depth": 0,
    }
    if reset_reason is not None:
        reading["reset_reason"] = reset_reason
    return reading


def chunks(items: list, size: int):
    for i in range(0, len(items), size):
        yield items[i : i + size]


def plan_burst_args(offline_min: float, interval_s: float) -> int:
    """How many readings the offline period covers (5 min at 60 s -> 5)."""
    n = int(offline_min * 60 / interval_s)
    if n < 1:
        raise ValueError(
            "burst covers fewer than one reading; use a longer period or smaller interval"
        )
    return n


def build_requests(
    mode: str, args, device: str, start: int, boot0: int, now_ms: int
) -> tuple[list[dict], dict]:
    """
    The requests of one run, as dicts the send loop understands:

      body, key_id, signature       wire-level (body is raw, the rest may be wrong on purpose)
      readings                      what was sent, for seq ranges and the per-POST results check
      expected_status               the status the mode claims
      expected_results              per-reading results in request order, or None for a loose check

    Extras: {"mid_after": index of a request a mid-run query must follow, ...}
    """
    requests = []
    extras: dict = {}
    accepted = [{"seq": s, "outcome": "accepted"} for s in range(start, start + args.count)]
    loose = None  # reorder: outcomes depend on the shuffled order, the diffs do the checking

    if mode == "normal":
        readings = [
            make_reading(device, boot0, s, now_ms) for s in range(start, start + args.count)
        ]
        requests = [
            {
                "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                "readings": b,
                "expected_status": 200,
                "expected_results": accepted[i * args.batch : (i + 1) * args.batch],
            }
            for i, b in enumerate(chunks(readings, args.batch))
        ]
    elif mode == "dup":
        if args.repeat > args.count:
            raise ValueError("--repeat must be <= --count")
        normal = [make_reading(device, boot0, s, now_ms) for s in range(start, start + args.count)]
        for i, b in enumerate(chunks(normal, args.batch)):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": accepted[i * args.batch : (i + 1) * args.batch],
                }
            )
        resend = normal[-args.repeat :]
        requests.append(
            {
                "body": json.dumps(resend, separators=(",", ":")).encode("utf-8"),
                "readings": resend,
                "expected_status": 200,
                "expected_results": [{"seq": r["seq"], "outcome": "duplicate"} for r in resend],
            }
        )
    elif mode == "reorder":
        readings = [
            make_reading(device, boot0, s, now_ms) for s in range(start, start + args.count)
        ]
        random.Random(args.seed).shuffle(readings)
        for b in chunks(readings, args.batch):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": loose,
                }
            )
    elif mode == "burst":
        n = plan_burst_args(args.offline_min, args.interval_s)
        # taken while offline: the oldest is n intervals ago, the newest one interval ago.
        gap_ms = int(args.interval_s * 1000)
        readings = [
            make_reading(device, boot0, start + i, now_ms - (n - i) * gap_ms) for i in range(n)
        ]
        for b in chunks(readings, 20):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": [{"seq": r["seq"], "outcome": "accepted"} for r in b],
                }
            )
        extras["burst_n"] = n
    elif mode == "gap":
        # Invariant the assert relies on: a run that starts one above the reported highest,
        # jumps `skip` within one boot (gaps += skip) and then sends every skipped seq back
        # (each one "late", gaps -= 1) leaves gaps exactly where it started. A low backfill
        # never decrements more than the jump added, because it only fires when gaps > 0.
        jump = make_reading(device, boot0, start + args.skip, now_ms)
        requests.append(
            {
                "body": json.dumps([jump], separators=(",", ":")).encode("utf-8"),
                "readings": [jump],
                "expected_status": 200,
                "expected_results": [{"seq": jump["seq"], "outcome": "accepted"}],
            }
        )
        for b in chunks(
            [make_reading(device, boot0, s, now_ms) for s in range(start, start + args.skip)], 20
        ):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": [{"seq": r["seq"], "outcome": "late"} for r in b],
                }
            )
        extras["mid_after"] = 0
    elif mode == "reboot":
        # the firmware reboots to boot_id + 1 and resumes at the saved seq ceiling, which is at
        # most 100 above the last sent seq; the first reading after boot carries reset_reason.
        b1 = boot0
        b2 = boot0 + 1
        phase1 = [make_reading(device, b1, s, now_ms) for s in range(start, start + args.count)]
        for i, b in enumerate(chunks(phase1, args.batch)):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": accepted[i * args.batch : (i + 1) * args.batch],
                }
            )
        jump = start + args.count - 1 + 100  # 100 above the last sent seq
        phase2 = [make_reading(device, b2, jump + i, now_ms) for i in range(args.count)]
        phase2[0] = {**phase2[0], "reset_reason": args.reset_reason}
        for i, b in enumerate(chunks(phase2, args.batch)):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": [{"seq": r["seq"], "outcome": "accepted"} for r in b],
                }
            )
    elif mode == "skew":
        # ts off by +-skew-s, alternating; every fifth reading is unsynced (ts must be 0).
        readings = []
        for i in range(args.count):
            if i % 5 == 4:
                readings.append(make_reading(device, boot0, start + i, 0, ts_synced=False))
            else:
                offset = args.skew_s if i % 2 == 0 else -args.skew_s
                readings.append(make_reading(device, boot0, start + i, now_ms + offset * 1000))
        for b in chunks(readings, args.batch):
            requests.append(
                {
                    "body": json.dumps(b, separators=(",", ":")).encode("utf-8"),
                    "readings": b,
                    "expected_status": 200,
                    "expected_results": [{"seq": r["seq"], "outcome": "accepted"} for r in b],
                }
            )
    elif mode == "too_old":
        if start - 1 < 1025:
            raise ValueError(
                "too_old needs a highest_seq >= 1024; run normal on this device once first"
            )
        seq = start - 1 - 1025  # 1025 below the highest: outside the 1024-seq seen window
        reading = make_reading(device, boot0, seq, now_ms)
        requests.append(
            {
                "body": json.dumps([reading], separators=(",", ":")).encode("utf-8"),
                "readings": [reading],
                "expected_status": 200,
                "expected_results": [{"seq": seq, "outcome": "rejected", "reason": "too_old"}],
            }
        )
    elif mode == "malformed":
        requests = build_malformed_requests(device, start, boot0, now_ms)
    else:  # pragma: no cover - argparse choices guard this
        raise ValueError(f"unknown mode {mode!r}")

    return requests, extras


def build_malformed_requests(device: str, start: int, boot0: int, now_ms: int) -> list[dict]:
    """The five malformed requests the mode claims (handoff 4): 400, 200, 200, 401, 401."""
    other_id = "sim-other" if device != "sim-other" else device + "-x"
    valid = make_reading(device, boot0, start, now_ms)
    bad_temp = make_reading(device, boot0, start, now_ms, temp_c=100.0)
    mismatch = make_reading(other_id, boot0, start, now_ms)
    body = json.dumps([valid], separators=(",", ":")).encode("utf-8")
    raw = b"this is not json at all"
    return [
        {  # 1: not JSON, correctly signed (auth passes, parsing fails)
            "body": raw,
            "readings": [],
            "expected_status": 400,
            "expected_results": None,
        },
        {  # 2: schema violation WITH a usable seq -> rejected result entry
            "body": json.dumps([bad_temp], separators=(",", ":")).encode("utf-8"),
            "readings": [bad_temp],
            "expected_status": 200,
            "expected_results": [
                {"seq": start, "outcome": "rejected", "reason": "temp_c out of range"}
            ],
        },
        {  # 3: device_id != X-Device-Id -> rejected result entry, counted
            "body": json.dumps([mismatch], separators=(",", ":")).encode("utf-8"),
            "readings": [mismatch],
            "expected_status": 200,
            "expected_results": [
                {"seq": start, "outcome": "rejected", "reason": "device_mismatch"}
            ],
        },
        {  # 4: wrong signature
            "body": body,
            "readings": [valid],
            "expected_status": 401,
            "expected_results": None,
            "signature": sign_body("f" * 64, body),
        },
        {  # 5: unknown key id
            "body": body,
            "readings": [valid],
            "expected_status": 401,
            "expected_results": None,
            "key_id": "k-unknown",
        },
    ]


# --- the run command: send, check, assert ---------------------------------------


def describe_results(payload: object) -> str:
    if not isinstance(payload, dict) or not isinstance(payload.get("results"), list):
        return "no results"
    counts = {c: 0 for c in COUNTERS[:4]}
    for r in payload["results"]:
        outcome = r.get("outcome")
        if outcome in counts:
            counts[outcome] += 1
        else:
            return f"unexpected outcome {outcome!r}"
    return " ".join(f"{k}={v}" for k, v in counts.items())


def results_mismatches(
    readings: list[dict], payload: object, expected: list[dict] | None
) -> list[str]:
    """
    The per-POST rule: one result entry per reading that has a seq, in request order.
    expected=None is the loose reorder check: right entries, right order, no dup/reject.
    """
    problems = []
    if not isinstance(payload, dict) or not isinstance(payload.get("results"), list):
        return ["200 without a results list"]
    results = payload["results"]
    if len(results) != len(readings):
        problems.append(f"{len(results)} results for {len(readings)} readings")
        return problems
    for i, (want_seq, got) in enumerate(zip(readings, results)):
        if got.get("seq") != want_seq["seq"]:
            problems.append(f"result {i}: seq {got.get('seq')!r}, sent {want_seq['seq']}")
        if expected is not None:
            want = expected[i]
            if got.get("outcome") != want["outcome"]:
                problems.append(
                    f"result {i}: outcome {got.get('outcome')!r}, expected {want['outcome']!r}"
                )
            if "reason" in want and got.get("reason") != want["reason"]:
                problems.append(f"result {i}: reason {got.get('reason')!r} != {want['reason']!r}")
        elif got.get("outcome") not in ("accepted", "late"):
            problems.append(f"result {i}: outcome {got.get('outcome')!r} is not accepted/late")
    return problems


def add_diff_checks(checks: list, before: dict, after: dict, want: dict) -> None:
    for name, delta_want in want.items():
        delta = after[name] - before[name]
        checks.append((f"{name} +{delta_want}", delta == delta_want, f"got +{delta}"))


def expected_diff(mode: str, args, extras: dict) -> dict:
    """Full per-counter deltas the mode claims (handoff 4), gaps handled apart when it moves it."""
    diff = {c: 0 for c in COUNTERS}
    if mode == "normal":
        diff["accepted"] = args.count
    elif mode == "dup":
        diff["accepted"], diff["duplicate"] = args.count, args.repeat
    elif mode == "reorder":
        pass  # accepted/late split depends on the shuffle; checked as a sum below
    elif mode == "burst":
        diff["accepted"] = extras["burst_n"]
    elif mode == "gap":
        diff["accepted"], diff["late"] = 1, args.skip
    elif mode == "reboot":
        diff["accepted"] = 2 * args.count
    elif mode == "skew":
        diff["accepted"] = args.count
    elif mode == "malformed":
        diff["rejected"] = 2
    elif mode == "too_old":
        diff["rejected"] = 1
    # gap's gaps check and reorder's accepted+late sum are added by the caller (they need the
    # mid-run state or a sum, which add_diff_checks can't express).
    return diff


def cmd_run(args) -> int:
    entry = device_entry(args.device)
    state = get_device(args.query_url, args.device)
    if state is None:
        sys.exit(
            f"{args.device} is not provisioned in KV (GET /devices returned 404). "
            "Run: python3 sim.py provision --device " + args.device
        )

    before = counters_of(state)
    start = start_seq(highest_of(state))
    boot0 = boot_of(state) or 1
    now_ms = int(time.time() * 1000)
    try:
        requests, extras = build_requests(args.mode, args, args.device, start, boot0, now_ms)
    except ValueError as e:
        sys.exit(str(e))

    checks: list[tuple[str, bool, str]] = []
    mid_counters = None
    sent = 0

    print(
        f"{utcnow()} {args.device} mode={args.mode} start_seq={start} boot={boot0} "
        f"requests={len(requests)} assert={'on' if args.assert_ else 'off'}"
    )

    for i, req in enumerate(requests):
        try:
            status, rtt_ms, payload = post_body(
                args.ingest_url,
                args.device,
                req.get("key_id", entry["kid"]),
                entry["secret"],
                req["body"],
                req.get("signature"),
            )
        except (urllib.error.URLError, OSError) as e:
            if args.assert_:
                checks.append((f"POST {i}: sent", False, str(e)))
                continue
            sys.exit(f"POST failed at request {i}: {e}")
        if req["readings"]:
            seqs = [r["seq"] for r in req["readings"]]
            range_txt = f"seq {min(seqs)}..{max(seqs)}"
        else:
            range_txt = "raw"
        print(
            f"{utcnow()} {args.device} {range_txt} {status} rtt={rtt_ms} ms "
            f"{describe_results(payload)}"
        )
        sent += len(req["readings"])

        if status != req["expected_status"]:
            label = f"POST {i}: status {req['expected_status']}"
            if args.assert_:
                checks.append((label, False, f"got {status}"))
            else:
                print(f"warning: {label}, got {status}")
        if status == 200:
            problems = results_mismatches(req["readings"], payload, req["expected_results"])
            for p in problems:
                if args.assert_:
                    checks.append((f"POST {i}: results", False, p))
                else:
                    print(f"warning: results: {p}")
        if extras.get("mid_after") == i:
            try:
                mid_counters = counters_of(get_device(args.query_url, args.device))
            except (urllib.error.URLError, OSError) as e:
                checks.append(("gap: mid-run query", False, str(e)))

    try:
        after_view = get_device(args.query_url, args.device)
    except (urllib.error.URLError, OSError) as e:
        checks.append(("POST after: query", False, str(e)))
        after_view = None
    after = counters_of(after_view)
    diff = expected_diff(args.mode, args, extras)
    if args.mode == "reorder":
        # accepted/late split is order-dependent; check the sum plus zeros on the rest.
        add_diff_checks(
            checks, before, after, {c: 0 for c in COUNTERS if c not in ("accepted", "late")}
        )
        total = after["accepted"] + after["late"] - before["accepted"] - before["late"]
        checks.append((f"accepted+late +{args.count}", total == args.count, f"got +{total}"))
    elif args.mode == "gap":
        # gaps is checked explicitly against before/mid, not as a +0 delta.
        add_diff_checks(checks, before, after, {c: diff[c] for c in diff if c != "gaps"})
        if mid_counters is not None:
            want_mid = before["gaps"] + args.skip
            checks.append(
                (
                    f"gaps mid {want_mid}",
                    mid_counters["gaps"] == want_mid,
                    f"got {mid_counters['gaps']}",
                )
            )
        checks.append(
            (
                f"gaps back to {before['gaps']}",
                after["gaps"] == before["gaps"],
                f"got {after['gaps']}",
            )
        )
    else:
        add_diff_checks(checks, before, after, diff)
    if args.mode == "burst":
        p95 = lag_p95_of(after_view)
        expect_ms = int(args.offline_min * 60 * 1000)
        print(
            f"{utcnow()} {args.device} info: lag p95 = "
            f"{f'{p95} ms' if p95 is not None else 'n/a'} "
            f"(~{expect_ms} ms on a never-run device; the buffer is cumulative, so earlier runs lower it)"
        )

    print(f"{utcnow()} {args.device} sent {sent} reading(s) in {len(requests)} POST(s)")

    if not args.assert_:
        return 0
    failed = 0
    for label, ok, detail in checks:
        line = f"{'PASS' if ok else 'FAIL'}  {label}"
        if not ok and detail:
            line += f"  ({detail})"
        print(line)
        failed += 0 if ok else 1
    print(f"{args.mode}: {len(checks) - failed}/{len(checks)} checks passed")
    return 1 if failed else 0


# --- provision / remove ----------------------------------------------------------


def cmd_provision(args) -> int:
    kv = open_kv()
    keys = load_keys()
    changed = False
    for device in args.device:
        if not SIM_ID.match(device):
            sys.exit(
                f"{device!r} is not a sim id; only ids matching {SIM_ID.pattern} are the simulator's."
            )
        entry = keys.get(device)
        if entry is None:
            entry = {"kid": KID, "secret": secrets.token_hex(32)}
            keys[device] = entry
            changed = True
        record = {
            "sim_card_id": "",
            "keys": {entry["kid"]: entry["secret"]},
            "active_kid": entry["kid"],
        }
        kv.put(f"device/{device}", record)
        print(f"Wrote device/{device}: {provision.redact(json.dumps(record))}")
    if changed:
        save_keys(keys)
        print(f"keys.json holds {len(keys)} sim device key(s).")
    return 0


def cmd_remove(args) -> int:
    device = args.device
    if not SIM_ID.match(device):
        sys.exit(
            f"refusing to remove {device!r}: only ids matching {SIM_ID.pattern} are the simulator's."
        )
    kv = open_kv()
    raw = kv.get(f"device/{device}")
    if raw is None:
        print(f"device/{device}: not in KV.")
    else:
        deleted = kv_delete(kv, f"device/{device}")
        print(
            f"{'Deleted' if deleted else 'Removed (already gone)'} device/{device}: "
            f"{provision.redact(raw)}"
        )
    keys = load_keys()
    if keys.pop(device, None) is not None:
        save_keys(keys)
        print(f"keys.json: dropped {device}.")
    print("note: the backend actor state (counters, highest seq) outlives the KV record.")
    return 0


# --- canary ----------------------------------------------------------------------


def cmd_canary(args) -> int:
    device = args.device
    if not SIM_ID.match(device):
        sys.exit("canary only sends as sim-* devices; refusing to impersonate anything else.")
    entry = device_entry(device)
    state = get_device(args.query_url, device)
    if state is None:
        sys.exit(
            f"{device} is not provisioned in KV. Run: python3 sim.py provision --device {device}"
        )

    boot = boot_of(state) or 1
    next_seq = start_seq(highest_of(state))
    interval = args.interval
    pending: list[float] = []  # sample wall-times taken (or to be taken) but not yet sent
    last_flush: float | None = None
    keepalive = KeepAlive(args.ingest_url) if args.conn == "keepalive" else None
    print(
        f"{utcnow()} {device} canary start: boot={boot} first_seq={next_seq} "
        f"interval={interval:g} s conn={args.conn}; Ctrl-C to stop."
    )

    try:
        while True:
            now = time.time()
            if last_flush is None:
                if not pending:
                    pending.append(now)  # first sample, taken "now"
                # else: the first tick failed; retry the pending stamps as-is
            else:
                k = len(pending) + 1  # due samples since the last flush, in order
                while last_flush + k * interval <= now:
                    pending.append(last_flush + k * interval)
                    k += 1

            readings = [
                make_reading(device, boot, next_seq + i, int(t * 1000))
                for i, t in enumerate(pending)
            ]
            ok = True
            for batch in chunks(readings, 20):
                try:
                    status, rtt_ms, payload = send_batch(
                        args.ingest_url, device, entry, batch, keepalive=keepalive
                    )
                except (urllib.error.URLError, http.client.HTTPException, OSError) as e:
                    # the canary must survive network errors: keep the stamps, retry soon.
                    print(f"{utcnow()} {device} ERROR sending: {e}")
                    ok = False
                    break
                seqs = [r["seq"] for r in batch]
                conns = f" handshakes={keepalive.handshakes}" if keepalive else ""
                print(
                    f"{utcnow()} {device} seq {min(seqs)}..{max(seqs)} {status} rtt={rtt_ms} ms "
                    f"{describe_results(payload)}{conns}"
                )
                if status != 200:
                    # all-or-nothing per tick: the next tick resends, and the backend counts
                    # the resends as duplicates (same story as the firmware's retry queue).
                    ok = False
                    break
            if ok:
                next_seq += len(pending)
                pending = []
                last_flush = time.time()
            # stay on schedule after a good tick; retry quickly after a failed one
            time.sleep(interval if ok else min(3.0, interval))
    except KeyboardInterrupt:
        print(
            f"\n{utcnow()} {device} canary stopped ({next_seq - 1 if next_seq else 0} last seq)."
        )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Fake telemetry device: same schema and HMAC signing as the ESP32 firmware."
    )
    parser.add_argument(
        "--ingest-url", default=INGEST_URL, help=f"POST /ingest target. (Default: {INGEST_URL})"
    )
    parser.add_argument(
        "--query-url",
        default=QUERY_URL,
        help=f"query host, for /devices/{{id}} and /metrics. (Default: {QUERY_URL})",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_provision = sub.add_parser(
        "provision", help="write device/sim-* records to KV; secrets go to git-ignored keys.json."
    )
    p_provision.add_argument(
        "--device",
        action="append",
        required=True,
        help="sim device id, e.g. sim-01; repeat for more (e.g. sim-02, sim-canary).",
    )

    p_remove = sub.add_parser(
        "remove", help="delete device/sim-* from KV and keys.json; the actor state survives."
    )
    p_remove.add_argument(
        "--device",
        required=True,
        help="sim device id to remove; must match " + SIM_ID.pattern + ".",
    )

    p_run = sub.add_parser(
        "run",
        help="run one mode against the live backend; --assert checks counter deltas, exit 1 on FAIL.",
    )
    p_run.add_argument("--device", required=True, help="provisioned sim device id to send as.")
    p_run.add_argument(
        "--mode",
        required=True,
        choices=MODES,
        help=f"what to send. Choices: {', '.join(MODES)}. (No default; required)",
    )
    p_run.add_argument(
        "--count",
        type=int,
        default=10,
        help="readings for normal/dup/reorder/skew, per phase for reboot. (Default: 10)",
    )
    p_run.add_argument(
        "--batch",
        type=int,
        default=5,
        help="readings per POST for normal/dup/reorder/reboot/skew (burst always 20). (Default: 5)",
    )
    p_run.add_argument(
        "--repeat",
        type=int,
        default=3,
        help="dup: how many of the last readings to resend. (Default: 3)",
    )
    p_run.add_argument("--seed", type=int, default=1, help="reorder: shuffle seed. (Default: 1)")
    p_run.add_argument(
        "--offline-min",
        type=float,
        default=5,
        help="burst: offline period in minutes; n = period/interval readings. (Default: 5)",
    )
    p_run.add_argument(
        "--interval-s",
        type=float,
        default=60,
        help="burst: reading interval while offline, in seconds. (Default: 60)",
    )
    p_run.add_argument(
        "--skip", type=int, default=3, help="gap: seqs to skip, then backfill. (Default: 3)"
    )
    p_run.add_argument(
        "--skew-s",
        type=int,
        default=300,
        help="skew: ts offset in seconds, alternating +/-; every 5th reading unsynced. (Default: 300)",
    )
    p_run.add_argument(
        "--reset-reason",
        default="software",
        help="reboot: reset_reason on the first reading of the new boot. (Default: software)",
    )
    p_run.add_argument(
        "--assert",
        dest="assert_",
        action="store_true",
        help="check counter deltas and per-POST results; PASS/FAIL lines; exit 1 on any FAIL.",
    )

    p_canary = sub.add_parser(
        "canary", help="one reading per interval, forever, surviving errors (demo step 5)."
    )
    p_canary.add_argument(
        "--device",
        default="sim-canary",
        help="device id to send as; must match " + SIM_ID.pattern + ". (Default: sim-canary)",
    )
    p_canary.add_argument(
        "--interval", type=float, default=60, help="seconds between readings. (Default: 60)"
    )
    p_canary.add_argument(
        "--conn",
        choices=["fresh", "keepalive"],
        default="fresh",
        help="fresh: new connection and TLS handshake per POST (firmware conn_mode 0); "
        "keepalive: one persistent connection (conn_mode 1). (Default: fresh)",
    )

    args = parser.parse_args()

    if args.command == "run":
        if not 1 <= args.batch <= 20:
            parser.error("--batch must be 1..20 (backend limit)")
        if not 1 <= args.count <= 100000:
            parser.error("--count must be >= 1")
        if not 1 <= args.skip <= 1020:
            parser.error("--skip must be 1..1020 (within the 1024-seq seen window)")
    return {
        "provision": cmd_provision,
        "remove": cmd_remove,
        "run": cmd_run,
        "canary": cmd_canary,
    }[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
