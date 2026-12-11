#!/usr/bin/env python3
"""
Unit tests for sim.py (handoff 5): no network. Run:

  python3 -m unittest simulator/test_sim.py   (from the repo root)

- signing reproduces schema/fixtures/hmac/vector-1.json;
- built readings validate against schema/telemetry.v1.schema.json
  (cross-checked with jsonschema when it is installed, as in CI);
- malformed builds what it claims to;
- the seq planning for each mode produces the expected sequence;
- keep-alive reuses one connection and reconnects when it has to (http.client mocked).
"""

import argparse
import http.client
import json
import os
import re
import stat
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sim

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCHEMA_PATH = os.path.join(ROOT, "schema", "telemetry.v1.schema.json")
VECTOR_PATH = os.path.join(ROOT, "schema", "fixtures", "hmac", "vector-1.json")
VALID_DIR = os.path.join(ROOT, "schema", "fixtures", "valid")
INVALID_DIR = os.path.join(ROOT, "schema", "fixtures", "invalid")

DEVICE = "sim-01"
START = 1001  # run starts one above a reported highest_seq of 1000
BOOT = 7
NOW = 1_765_242_000_000  # fixed "now" in ms, so plans are reproducible
COUNT = 10


def args_for(**overrides) -> argparse.Namespace:
    base = {
        "command": "run",
        "mode": "normal",
        "count": COUNT,
        "batch": 5,
        "repeat": 3,
        "seed": 1,
        "offline_min": 5.0,
        "interval_s": 60.0,
        "skip": 3,
        "skew_s": 300,
        "reset_reason": "software",
        "assert_": False,
    }
    base.update(overrides)
    return argparse.Namespace(**base)


def plan(mode: str, **over) -> tuple[list[dict], dict]:
    return sim.build_requests(mode, args_for(mode=mode, **over), DEVICE, START, BOOT, NOW)


def all_readings(requests: list[dict]) -> list[dict]:
    return [r for req in requests for r in req["readings"]]


# --- a small applicator for the one schema we ship -------------------------------


def check_value(value: object, rules: dict, key: str) -> list[str]:
    if "const" in rules and value != rules["const"]:
        return [f"{key} must be {rules['const']!r}"]
    want = rules.get("type")
    if want == "integer" and not (isinstance(value, int) and not isinstance(value, bool)):
        return [f"{key} must be an integer"]
    if want == "number" and not (isinstance(value, (int, float)) and not isinstance(value, bool)):
        return [f"{key} must be a number"]
    if want == "boolean" and not isinstance(value, bool):
        return [f"{key} must be a boolean"]
    if want == "string":
        if not isinstance(value, str):
            return [f"{key} must be a string"]
        if "pattern" in rules and not re.search(rules["pattern"], value):
            return [f"{key} fails pattern {rules['pattern']}"]
    problems = []
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if "minimum" in rules and value < rules["minimum"]:
            problems.append(f"{key} < minimum {rules['minimum']}")
        if "maximum" in rules and value > rules["maximum"]:
            problems.append(f"{key} > maximum {rules['maximum']}")
    return problems


def check_schema(reading: dict, schema: dict) -> list[str]:
    """The schema's constraints as plain checks (stdlib only)."""
    problems = []
    for key in schema.get("required", []):
        if key not in reading:
            problems.append(f"missing {key}")
    if schema.get("additionalProperties") is False:
        for key in reading:
            if key not in schema.get("properties", {}):
                problems.append(f"extra field {key}")
    for key, rules in (schema.get("properties") or {}).items():
        if key in reading:
            problems.extend(check_value(reading[key], rules, key))
    # the schema's if/then: ts_synced false means ts must be 0.
    if reading.get("ts_synced") is False and reading.get("ts") != 0:
        problems.append("ts != 0 while ts_synced is false")
    return problems


def load_schema() -> dict:
    with open(SCHEMA_PATH, encoding="utf-8") as f:
        return json.load(f)


# --- signing ---------------------------------------------------------------------


class HmacTests(unittest.TestCase):
    def test_reproduces_fixture_vector(self):
        with open(VECTOR_PATH, encoding="utf-8") as f:
            vector = json.load(f)
        body = vector["body"].encode("utf-8")
        self.assertEqual(sim.sign_body(vector["key_hex"], body), vector["signature"])

    def test_lowercase_hex_64(self):
        self.assertRegex(sim.sign_body("0" * 64, b"[]"), r"^[0-9a-f]{64}$")

    def test_signature_depends_on_exact_bytes(self):
        body = b'[{"a":1}]'
        self.assertNotEqual(sim.sign_body("1" * 64, body), sim.sign_body("1" * 64, body + b" "))


# --- schema: the built readings must be valid ------------------------------------


def _have_jsonschema() -> bool:
    try:
        import jsonschema  # noqa: F401

        return True
    except ImportError:
        return False


class SchemaTests(unittest.TestCase):
    def setUp(self):
        self.schema = load_schema()

    def valid(self, reading: dict) -> None:
        self.assertEqual(
            check_schema(reading, self.schema), [], msg=json.dumps(reading, sort_keys=True)
        )

    def test_normal_plan_readings_valid(self):
        requests, _ = plan("normal")
        self.assertTrue(all_readings(requests))
        for r in all_readings(requests):
            self.valid(r)

    def test_every_non_malformed_mode_builds_valid_readings(self):
        for mode in ("dup", "reorder", "burst", "gap", "reboot", "skew"):
            with self.subTest(mode=mode):
                readings = all_readings(plan(mode)[0])
                self.assertTrue(readings)
                for r in readings:
                    self.valid(r)
        with self.subTest(mode="too_old"):  # needs a device whose highest is >= 1024
            readings = all_readings(plan_upto(highest=5000)[0])
            self.assertTrue(readings)
            for r in readings:
                self.valid(r)

    def test_unsynced_requires_ts_zero(self):
        r = sim.make_reading(DEVICE, BOOT, 5, 123, ts_synced=False)
        self.assertEqual(r["ts"], 0)
        self.valid(r)

    def test_extra_field_rejected(self):
        r = sim.make_reading(DEVICE, BOOT, 5, NOW)
        r["bogus"] = 1
        self.assertTrue(check_schema(r, self.schema))

    def test_bad_values_rejected(self):
        r = sim.make_reading(DEVICE, BOOT, 5, NOW, temp_c=100.0)
        self.assertTrue(any("temp_c" in p for p in check_schema(r, self.schema)))
        r2 = sim.make_reading("SPaced_ID", BOOT, 5, NOW)
        self.assertTrue(any("device_id" in p for p in check_schema(r2, self.schema)))

    def test_shipped_fixtures_agree_with_applicator(self):
        # property check: the local applicator and the schema agree on the shipped fixtures.
        for name in sorted(os.listdir(VALID_DIR)):
            with open(os.path.join(VALID_DIR, name), encoding="utf-8") as f:
                self.assertEqual(check_schema(json.load(f), self.schema), [], msg=name)
        for name in sorted(os.listdir(INVALID_DIR)):
            with open(os.path.join(INVALID_DIR, name), encoding="utf-8") as f:
                self.assertTrue(check_schema(json.load(f), self.schema), msg=name)

    @unittest.skipUnless(_have_jsonschema(), "jsonschema not installed locally (CI has it)")
    def test_jsonschema_agrees_on_plans(self):
        import jsonschema

        validator = jsonschema.Draft202012Validator(self.schema)
        for mode in ("normal", "burst", "skew", "reboot"):
            for r in all_readings(plan(mode)[0]):
                self.assertEqual(list(validator.iter_errors(r)), [], msg=(mode, r))


# --- the malformed request builds what it claims ---------------------------------


class MalformedTests(unittest.TestCase):
    def setUp(self):
        self.requests = sim.build_malformed_requests(DEVICE, START, BOOT, NOW)

    def test_statuses_in_order(self):
        self.assertEqual([r["expected_status"] for r in self.requests], [400, 200, 200, 401, 401])

    def test_first_body_is_not_json(self):
        with self.assertRaises(ValueError):
            json.loads(self.requests[0]["body"])

    def test_second_is_schema_violation_with_usable_seq(self):
        r = self.requests[1]["readings"][0]
        self.assertGreater(r["temp_c"], 85)
        self.assertIsInstance(r["seq"], int)
        self.assertEqual(
            self.requests[1]["expected_results"],
            [{"seq": r["seq"], "outcome": "rejected", "reason": "temp_c out of range"}],
        )

    def test_third_is_device_mismatch(self):
        r = self.requests[2]["readings"][0]
        self.assertNotEqual(r["device_id"], DEVICE)
        self.assertRegex(r["device_id"], r"^sim-[a-z0-9-]{1,28}$")
        self.assertEqual(
            self.requests[2]["expected_results"],
            [{"seq": r["seq"], "outcome": "rejected", "reason": "device_mismatch"}],
        )

    def test_fourth_has_wrong_signature(self):
        req = self.requests[3]
        body = req["body"]
        self.assertEqual(req["signature"], sim.sign_body("f" * 64, body))  # a key that is not ours

    def test_fifth_has_unknown_key_id(self):
        self.assertRegex(self.requests[4]["key_id"], r"^[a-z0-9-]{1,16}$")
        self.assertNotEqual(self.requests[4]["key_id"], "k1")


# --- seq planning per mode ---------------------------------------------------------


class PlanTests(unittest.TestCase):
    def test_normal(self):
        requests, extras = plan("normal")
        self.assertEqual(extras, {})
        self.assertEqual(len(requests), 2)  # 10 readings in batches of 5
        seqs = [r["seq"] for req in requests for r in req["readings"]]
        self.assertEqual(seqs, list(range(1001, 1011)))
        self.assertTrue(
            all(
                r["ts"] == NOW and r["boot_id"] == BOOT
                for req in requests
                for r in req["readings"]
            )
        )
        for req in requests:
            expected = [{"seq": r["seq"], "outcome": "accepted"} for r in req["readings"]]
            self.assertEqual(req["expected_results"], expected)
            self.assertEqual(
                req["body"], json.dumps(req["readings"], separators=(",", ":")).encode("utf-8")
            )

    def test_dup_resends_the_last_repeat(self):
        requests, _ = plan("dup")
        self.assertEqual(len(requests), 3)  # two normal batches + the resend
        normal = all_readings(requests[:2])
        resend = requests[2]["readings"]
        self.assertEqual(resend, normal[-3:])  # same objects: same seqs and same ts bytes
        self.assertEqual(
            requests[2]["expected_results"],
            [{"seq": r["seq"], "outcome": "duplicate"} for r in resend],
        )

    def test_reorder_is_a_reproducible_permutation(self):
        first, _ = plan("reorder", seed=1)
        again, _ = plan("reorder", seed=1)
        other, _ = plan("reorder", seed=3)
        seqs = [r["seq"] for req in first for r in req["readings"]]
        self.assertEqual(sorted(seqs), list(range(1001, 1011)))
        self.assertEqual(first, again)
        self.assertNotEqual(first, other)
        self.assertEqual([len(req["readings"]) for req in first], [5, 5])
        for req in first:
            self.assertIsNone(req["expected_results"])  # outcomes are order-dependent; diffs check

    def test_burst_count_and_stamps(self):
        requests, extras = plan("burst")
        self.assertEqual(extras, {"burst_n": 5})  # 5 min at 60 s
        readings = all_readings(requests)
        self.assertEqual([r["seq"] for r in readings], list(range(1001, 1006)))
        # oldest first: 5 intervals ago ... 1 interval ago
        self.assertEqual(
            [r["ts"] for r in readings],
            [NOW - 300_000, NOW - 240_000, NOW - 180_000, NOW - 120_000, NOW - 60_000],
        )
        self.assertEqual(len(requests), 1)  # 5 <= batch 20

    def test_burst_count_formula(self):
        self.assertEqual(sim.plan_burst_args(7.5, 60), 7)
        self.assertEqual(sim.plan_burst_args(1, 10), 6)
        with self.assertRaises(ValueError):
            sim.plan_burst_args(0.5, 60)

    def test_gap_jump_then_backfill(self):
        requests, extras = plan("gap")
        self.assertEqual(len(requests), 2)
        self.assertEqual(extras, {"mid_after": 0})
        self.assertEqual(requests[0]["readings"][0]["seq"], 1004)  # skips 1001..1003
        self.assertEqual([r["seq"] for r in requests[1]["readings"]], [1001, 1002, 1003])
        self.assertEqual(requests[0]["expected_results"][0]["outcome"], "accepted")
        self.assertTrue(all(e["outcome"] == "late" for e in requests[1]["expected_results"]))

    def test_reboot_new_boot_and_100_jump(self):
        requests, _ = plan("reboot")
        self.assertEqual(len(requests), 4)
        phase1 = all_readings(requests[:2])
        phase2 = all_readings(requests[2:])
        self.assertEqual([r["seq"] for r in phase1], list(range(1001, 1011)))
        self.assertEqual([r["seq"] for r in phase2], list(range(1110, 1120)))  # 100 above 1010
        self.assertTrue(all(r["boot_id"] == BOOT for r in phase1))
        self.assertTrue(all(r["boot_id"] == BOOT + 1 for r in phase2))
        self.assertEqual(phase2[0]["reset_reason"], "software")
        for r in phase2[1:] + phase1:
            self.assertNotIn("reset_reason", r)
        names = [e["outcome"] for req in requests for e in req["expected_results"]]
        self.assertEqual(len(names), 2 * COUNT)
        self.assertTrue(all(n == "accepted" for n in names))

    def test_skew_alternates_and_unsyncs(self):
        requests, _ = plan("skew")
        readings = all_readings(requests)
        self.assertEqual(len(readings), COUNT)
        unsynced = [r for r in readings if not r["ts_synced"]]
        self.assertEqual(len(unsynced), 2)  # i = 4 and 9 of 0..9
        self.assertTrue(all(r["ts"] == 0 for r in unsynced))
        offsets = [r["ts"] - NOW for i, r in enumerate(readings) if r["ts_synced"]]
        # alternation is on the reading index, so the unsynced i=4 leaves a "-" pair
        self.assertEqual(
            offsets, [300_000, -300_000, 300_000, -300_000, -300_000, 300_000, -300_000, 300_000]
        )

    def test_too_old_is_1025_below_highest(self):
        requests, _ = plan_upto(highest=5000)
        readings = [r for req in requests for r in req["readings"]]
        self.assertEqual(readings[0]["seq"], 5000 - 1025)
        self.assertEqual(
            requests[0]["expected_results"],
            [{"seq": 3975, "outcome": "rejected", "reason": "too_old"}],
        )
        with self.assertRaises(ValueError):
            plan_upto(highest=1024)


def plan_upto(highest: int) -> tuple[list[dict], dict]:
    """plan('too_old') for a device whose reported highest_seq is `highest`."""
    return sim.build_requests("too_old", args_for(mode="too_old"), DEVICE, highest + 1, BOOT, NOW)


# --- small state helpers ------------------------------------------------------------


class StateHelpersTests(unittest.TestCase):
    def test_start_seq(self):
        self.assertEqual(sim.start_seq(None), 1)
        self.assertEqual(sim.start_seq(1000), 1001)

    def test_counters_of_missing_state_is_zero(self):
        self.assertEqual(sim.counters_of(None), {c: 0 for c in sim.COUNTERS})
        view = {"device_health": {"counters": None, "highest_seq": None, "boot_id": None}}
        self.assertEqual(sim.counters_of(view), {c: 0 for c in sim.COUNTERS})
        self.assertIsNone(sim.highest_of(view))
        self.assertIsNone(sim.boot_of(view))
        self.assertIsNone(sim.lag_p95_of(view))

    def test_countdowns_of_real_view(self):
        view = {
            "device_health": {
                "counters": {"accepted": 3, "late": 1, "duplicate": 0, "rejected": 2, "gaps": 4},
                "highest_seq": 42,
                "boot_id": 9,
                "lag_ms": {"p50": 10, "p95": 99, "p99": 99, "samples": 2},
            }
        }
        self.assertEqual(sim.highest_of(view), 42)
        self.assertEqual(sim.boot_of(view), 9)
        self.assertEqual(sim.lag_p95_of(view), 99)


# --- per-POST results rule ---------------------------------------------------------


class ResultsCheckTests(unittest.TestCase):
    def r(self, seq: int, outcome: str = "accepted", reason: str | None = None) -> dict:
        r = {"seq": seq, "outcome": outcome}
        if reason:
            r["reason"] = reason
        return r

    def sent(self, *seqs: int) -> list[dict]:
        return [{"seq": s} for s in seqs]

    def test_order_and_length_checked(self):
        payload = {"results": [self.r(1), self.r(2)]}
        self.assertEqual(sim.results_mismatches(self.sent(1, 2), payload, None), [])
        self.assertTrue(sim.results_mismatches(self.sent(2, 1), payload, None))
        self.assertTrue(sim.results_mismatches(self.sent(1, 2, 3), payload, None))

    def test_exact_expected(self):
        payload = {"results": [self.r(1), self.r(2, "late")]}
        expected = [{"seq": 1, "outcome": "accepted"}, {"seq": 2, "outcome": "late"}]
        self.assertEqual(sim.results_mismatches(self.sent(1, 2), payload, expected), [])
        bad = {"results": [self.r(1), self.r(2, "duplicate")]}
        self.assertTrue(sim.results_mismatches(self.sent(1, 2), bad, expected))
        no_reason = {"results": [self.r(2)]}
        self.assertTrue(
            sim.results_mismatches(
                self.sent(2), no_reason, [{"seq": 2, "outcome": "rejected", "reason": "too_old"}]
            )
        )

    def test_loose_mode_accepts_only_accepted_or_late(self):
        payload = {"results": [self.r(1), self.r(2, "duplicate")]}
        self.assertTrue(sim.results_mismatches(self.sent(1, 2), payload, None))

    def test_non_dict_payload(self):
        self.assertTrue(sim.results_mismatches(self.sent(1), "not json", None))


# --- keys.json handling --------------------------------------------------------------


class KeysTests(unittest.TestCase):
    def test_save_and_load_roundtrip(self):
        import tempfile

        original = sim.KEYS_PATH
        try:
            with tempfile.TemporaryDirectory() as tmp:
                sim.KEYS_PATH = os.path.join(tmp, "keys.json")
                keys = {"sim-01": {"kid": "k1", "secret": "ab" * 32}}
                sim.save_keys(keys)
                self.assertEqual(sim.load_keys(), keys)
                self.assertEqual(stat.S_IMODE(os.stat(sim.KEYS_PATH).st_mode), 0o600)
                self.assertFalse(os.path.exists(sim.KEYS_PATH + ".tmp"))
        finally:
            sim.KEYS_PATH = original

    def test_load_missing_file_is_empty(self):
        original = sim.KEYS_PATH
        try:
            sim.KEYS_PATH = "/nonexistent/keys.json"
            self.assertEqual(sim.load_keys(), {})
        finally:
            sim.KEYS_PATH = original


class FakeResponse:
    def __init__(self, status=200, body=b'{"results":[]}', will_close=False):
        self.status, self.body, self.will_close = status, body, will_close

    def read(self):
        return self.body


class FakeConnection:
    """Stands in for http.client.HTTPSConnection: replies from a script, records calls."""

    def __init__(self, replies):
        self.replies = list(replies)  # FakeResponse, or an exception to raise
        self.requests = 0
        self.closed = False

    def request(self, method, path, body=None, headers=None):
        self.requests += 1
        self.last = (method, path, body, headers)

    def getresponse(self):
        reply = self.replies.pop(0)
        if isinstance(reply, Exception):
            raise reply
        return reply

    def close(self):
        self.closed = True


class KeepAliveTests(unittest.TestCase):
    URL = "https://ingest.example/ingest"

    def run_posts(self, connections, posts):
        """POST `posts` times through one KeepAlive; each new connection is the next fake."""
        pending = list(connections)
        with mock.patch.object(
            sim.http.client, "HTTPSConnection", side_effect=lambda *a, **k: pending.pop(0)
        ) as ctor:
            keepalive = sim.KeepAlive(self.URL)
            results = [keepalive.post({"X-Device-Id": DEVICE}, b"[]") for _ in range(posts)]
        return keepalive, ctor, results

    def test_reuses_one_connection(self):
        conn = FakeConnection([FakeResponse(), FakeResponse(), FakeResponse()])
        keepalive, ctor, results = self.run_posts([conn], 3)
        self.assertEqual(ctor.call_count, 1)
        self.assertEqual(keepalive.handshakes, 1)
        self.assertEqual(conn.requests, 3)
        self.assertEqual([status for status, _ in results], [200, 200, 200])
        ctor.assert_called_once_with("ingest.example", 443, timeout=sim.provision.HTTP_TIMEOUT)
        self.assertEqual(conn.last[:2], ("POST", "/ingest"))

    def test_reconnects_after_server_closes(self):
        first = FakeConnection([FakeResponse(will_close=True)])
        second = FakeConnection([FakeResponse()])
        keepalive, ctor, _ = self.run_posts([first, second], 2)
        self.assertTrue(first.closed)
        self.assertEqual(ctor.call_count, 2)
        self.assertEqual(keepalive.handshakes, 2)

    def test_stale_connection_retried_once_on_a_fresh_one(self):
        # the server dropped the idle connection: the reused one fails, a fresh one succeeds.
        stale = FakeConnection([FakeResponse(), http.client.RemoteDisconnected("idle close")])
        fresh = FakeConnection([FakeResponse(status=200)])
        keepalive, _, results = self.run_posts([stale, fresh], 2)
        self.assertTrue(stale.closed)
        self.assertEqual(keepalive.handshakes, 2)
        self.assertEqual(results[1][0], 200)
        self.assertEqual(fresh.requests, 1)

    def test_failure_on_a_fresh_connection_raises(self):
        # no retry loop: a brand-new connection failing goes to the caller (the canary retries).
        broken = FakeConnection([ConnectionRefusedError("down")])
        with mock.patch.object(sim.http.client, "HTTPSConnection", return_value=broken):
            keepalive = sim.KeepAlive(self.URL)
            with self.assertRaises(ConnectionRefusedError):
                keepalive.post({}, b"[]")
        self.assertTrue(broken.closed)
        self.assertIsNone(keepalive.conn)

    def test_post_body_goes_through_keepalive_and_signs(self):
        conn = FakeConnection([FakeResponse(body=b'{"alert":false}')])
        with mock.patch.object(sim.http.client, "HTTPSConnection", return_value=conn):
            keepalive = sim.KeepAlive(self.URL)
            status, _, payload = sim.post_body(
                self.URL, DEVICE, "k1", "ab" * 32, b"[]", keepalive=keepalive
            )
        self.assertEqual((status, payload), (200, {"alert": False}))
        headers = conn.last[3]
        self.assertEqual(headers["X-Signature"], sim.sign_body("ab" * 32, b"[]"))
        self.assertEqual(headers["X-Device-Id"], DEVICE)


if __name__ == "__main__":
    unittest.main()
