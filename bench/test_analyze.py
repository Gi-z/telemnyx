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
                    "counters": {"accepted": accepted, "late": 0, "gaps": 0}}

        # 1 h at 60 s: 60 readings, 0.061 MB, of which 1000 bytes are baseline -> 1000 B/reading.
        self.write_run("A", {"config": {"interval_s": 60, "conn_mode": 0, "duration_min": 60},
                             "start_unix_ms": 0, "end_unix_ms": hour,
                             "start": snap(100, 10), "end": snap(160, 70)},
                       [sim_row(0, "2.000000"), sim_row(hour, "2.061000", "y")])

        args = Namespace(run="A", serial=None, baseline="0", price_per_mb=0.5, sim_csv=None,
                         settle_min=0)
        r = analyze.analyze(args)
        self.assertEqual(r["readings_delivered"], 60)
        self.assertEqual(r["delivery_rate"], 1.0)
        self.assertEqual(r["baseline_bytes"], 1000)
        self.assertEqual(r["sim_bytes_per_reading"], 1000.0)
        at_60 = [p for p in r["projections"] if p["interval_s"] == 60][0]
        self.assertEqual(at_60["mb_per_month"], 43.2)  # 43200 readings x 1000 B
        self.assertEqual(at_60["usd_per_month"], 21.6)


if __name__ == "__main__":
    unittest.main()
