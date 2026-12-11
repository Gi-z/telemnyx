#!/usr/bin/env python3
# Unit tests for bench/analyze.py. No network.
#
#   python -m unittest bench/test_analyze.py

import csv
import json
import os
import shutil
import sys
import tempfile
import unittest
from argparse import Namespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import analyze  # noqa: E402

# real lines from backend-first.log, colour codes included.
POST_LINES = [
    "\x1b[0;32mI (16469) uplink: POST done. seq=3900-3901 count=2 mode=1 hs=y rtt_ms=3393"
    " status=200 tx_body=427 rx_body=136\x1b[0m\n",
    "I (63064) uplink: POST done. seq=3902-3902 count=1 mode=1 hs=n rtt_ms=1917 status=200"
    " tx_body=215 rx_body=102\n",
    "I (63075) uplink: Batch result. accepted=1 late=0 duplicate=0 rejected=0 kept=0 alert=y\n",
    "I (90000) uplink: POST done. seq=3903-3903 count=1 mode=1 hs=n rtt_ms=0 status=0"
    " tx_body=215 rx_body=-1\n",
]


class TestParse(unittest.TestCase):
    def test_post_lines_in_seq_range(self):
        posts = analyze.parse_post_lines(POST_LINES, 3901, 3903)
        self.assertEqual([p["first"] for p in posts], [3902, 3903])
        self.assertEqual(posts[0]["tx_body"], 215)
        self.assertEqual(posts[0]["hs"], "n")
        self.assertEqual(posts[1]["status"], 0)

    def test_ansi_stripped(self):
        posts = analyze.parse_post_lines(POST_LINES[:1], 0, 10**9)
        self.assertEqual(posts[0]["rx_body"], 136)

    def test_percentile_matches_backend(self):
        self.assertIsNone(analyze.percentile([], 50))
        self.assertEqual(analyze.percentile([5, 1, 3], 50), 3)
        self.assertEqual(analyze.percentile(list(range(1, 101)), 95), 95)
        self.assertEqual(analyze.percentile([7], 99), 7)


def sim_row(unix_ms: int, consumed: str, changed: str = "n") -> dict:
    return {"utc": "", "unix_ms": unix_ms, "status": "enabled", "consumed": consumed,
            "unit": "MB", "updated_at": "", "changed": changed}


class TestRun(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.saved_dir = analyze.BENCH_DIR
        analyze.BENCH_DIR = self.tmp

    def tearDown(self):
        analyze.BENCH_DIR = self.saved_dir
        shutil.rmtree(self.tmp)

    def write_run(self, name: str, meta: dict, rows: list):
        run_dir = os.path.join(self.tmp, "raw", name)
        os.makedirs(run_dir)
        with open(os.path.join(run_dir, "meta.json"), "w", encoding="utf-8") as f:
            json.dump(meta, f)
        with open(os.path.join(run_dir, "sim_samples.csv"), "w", newline="",
                  encoding="utf-8") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
            writer.writeheader()
            writer.writerows(rows)

    def test_bytes_per_reading_with_baseline(self):
        hour = 3_600_000
        # baseline: 0.001 MB (1000 bytes) per hour.
        self.write_run("0", {"config": {"baseline": True, "duration_min": 120},
                             "start_unix_ms": 0, "end_unix_ms": 2 * hour},
                       [sim_row(0, "1.000000"), sim_row(2 * hour, "1.002000", "y")])

        def snap(seq: int, accepted: int) -> dict:
            return {"highest_seq": seq,
                    "counters": {"accepted": accepted, "late": 0, "gaps": 0, "rejected": 0}}

        # 1 h at 60 s: 60 readings, 0.061 MB, of which 1000 bytes are baseline -> 1000 B/reading.
        self.write_run("A", {"config": {"interval_s": 60, "conn_mode": 0, "duration_min": 60},
                             "start_unix_ms": 0, "end_unix_ms": hour,
                             "start": snap(100, 10), "end": snap(160, 70)},
                       [sim_row(0, "2.000000"), sim_row(hour, "2.061000", "y")])

        args = Namespace(run="A", serial=None, baseline="0", price_per_mb=0.5, sim_csv=None,
                         settle_min=0, telnyx_tiers=False)
        r = analyze.analyze(args)
        self.assertEqual(r["readings_delivered"], 60)
        self.assertEqual(r["delivery_rate"], 1.0)
        self.assertEqual(r["baseline_bytes"], 1000)
        self.assertEqual(r["sim_bytes_per_reading"], 1000.0)
        # no hotspot readings in this run's meta: projections fall back to the SIM counter.
        self.assertEqual(r["projection_source"], "sim")
        at_60 = [p for p in r["projections"] if p["interval_s"] == 60][0]
        self.assertEqual(at_60["mb_per_month"], 43.2)  # 43200 readings x 1000 B
        self.assertEqual(at_60["usd_per_month"], 21.6)

    def test_hotspot_is_the_measure(self):
        hour = 3_600_000
        def snap(seq: int, accepted: int) -> dict:
            return {"highest_seq": seq,
                    "counters": {"accepted": accepted, "late": 0, "gaps": 0, "rejected": 0}}

        # 100 readings, hotspot 2.38 -> 2.61 MB: 230,000 bytes, 2,300 B/reading, ±100 B.
        # the SIM counter says something else entirely, and is ignored for the projections.
        self.write_run("B", {"config": {"interval_s": 60, "conn_mode": 1, "duration_min": 100},
                             "start_unix_ms": 0, "end_unix_ms": hour,
                             "hotspot_counter_start": "2.38MB", "hotspot_counter_end": "2.61MB",
                             "start": snap(0, 0), "end": snap(100, 100)},
                       [sim_row(0, "2.000000"), sim_row(hour, "52.000000", "y")])
        args = Namespace(run="B", serial=None, baseline=None, price_per_mb=None, sim_csv=None,
                         settle_min=0, telnyx_tiers=True)
        r = analyze.analyze(args)
        self.assertEqual(r["hotspot"]["bytes"], 230_000)
        self.assertEqual(r["hotspot_bytes_per_reading"], 2300.0)
        self.assertEqual(r["hotspot_plus_minus_per_reading"], 100.0)
        self.assertEqual(r["readings_sent"], 100)
        self.assertEqual(r["projection_source"], "hotspot")
        at_60 = [p for p in r["projections"] if p["interval_s"] == 60][0]
        self.assertEqual(at_60["mb_per_month"], 99.36)  # 43200 x 2300 B
        self.assertEqual(at_60["usd_per_month"], 7.75)  # all within tier 1 at $0.078/MB


    def test_rejected_readings_count_as_sent(self):
        hour = 3_600_000

        def snap(seq: int, accepted: int, rejected: int) -> dict:
            return {"highest_seq": seq, "counters": {"accepted": accepted, "late": 0,
                                                     "gaps": rejected, "rejected": rejected}}

        # 94 sent, 47 rejected by the backend: the hotspot carried all 94.
        self.write_run("A", {"config": {"interval_s": 60, "conn_mode": 0, "duration_min": 94},
                             "start_unix_ms": 0, "end_unix_ms": hour,
                             "hotspot_counter_start": "1.51MB", "hotspot_counter_end": "2.45MB",
                             "start": snap(0, 0, 0), "end": snap(94, 47, 47)},
                       [sim_row(0, "2.000000")])
        args = Namespace(run="A", serial=None, baseline=None, price_per_mb=None, sim_csv=None,
                         settle_min=0, telnyx_tiers=False)
        r = analyze.analyze(args)
        self.assertEqual(r["delivery_rate"], 0.5)
        self.assertEqual(r["readings_sent"], 94)
        self.assertEqual(r["hotspot_bytes_per_reading"], 10000.0)


class TestHotspot(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(analyze.parse_hotspot("1.51MB"), (1_510_000, 10_000))
        self.assertEqual(analyze.parse_hotspot("1.498 MB"), (1_498_000, 1_000))
        self.assertEqual(analyze.parse_hotspot("45.5 KB"), (45_500, 100))
        self.assertIsNone(analyze.parse_hotspot(""))
        self.assertIsNone(analyze.parse_hotspot(None))
        self.assertIsNone(analyze.parse_hotspot("about 2 MB"))

    def test_tiered_cost(self):
        self.assertAlmostEqual(analyze.tiered_cost(100), 7.8)
        self.assertAlmostEqual(analyze.tiered_cost(500), 7.8 + 15.6)
        self.assertAlmostEqual(analyze.tiered_cost(2400), 7.8 + 15.6 + 29.25 + 6.0)
        self.assertIsNone(analyze.tiered_cost(6000))  # tier 5 price not captured


if __name__ == "__main__":
    unittest.main()
