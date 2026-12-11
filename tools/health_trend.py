#!/usr/bin/env python3
# Memory trends from the board's serial logs. The firmware logs a Health line every 10 minutes:
#
#   I (620776) telemnyx: Health. uptime_s=620 heap_free=254436 heap_min=220920
#       stack_min_free: main=7692 sensor=6172 uplink=5184 led=2632 pir=1376 wifi=1436 reset=1692
#
# This splits them into boots (uptime going backwards, or a Boot. line) and prints, per boot:
# free heap (first, lowest, highest, last), the heap low-water mark (lowest free since boot) at
# the end of the first hour and at the end, and each task's lowest free stack. A leak shows as
# free heap and the low-water mark still falling late in a long boot; a low-water mark that
# steps down early and then stays flat is normal (the busiest moment so far).
#
#   python3 tools/health_trend.py                      logs/*.log, *.log, firmware/*.log
#   python3 tools/health_trend.py my-capture.log --csv health.csv
#
# Free heap also depends on the connection mode: about 15 KB more is in use while a keep-alive
# TLS connection is open (conn_mode 1) than between POSTs with conn_mode 0.
# Standard library only.

import argparse
import csv
import glob
import os
import re

ANSI = re.compile(r"\x1b\[[0-9;]*m")
HEALTH = re.compile(
    r"telemnyx: Health\. uptime_s=(\d+) heap_free=(\d+) heap_min=(\d+) stack_min_free: (.*)"
)
BOOT = re.compile(r"telemnyx: Boot\. fw=(\S+) .*boot_id=(\d+)")
DEFAULT_GLOBS = ["logs/*.log", "*.log", "firmware/*.log"]
SETTLE_S = 3600  # the low-water mark is compared at the end of the first hour and at the end
LOW_STACK_BYTES = 1024  # flagged below this


def read_boots(path: str) -> list:
    """
        Returns the boots in one log, each {file, fw, boot_id, points}, in file order.
    """
    boots = []
    current = None
    previous_uptime = None
    pending = None  # the Boot. line comes before that boot's first Health line

    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = ANSI.sub("", line)
            boot = BOOT.search(line)
            if boot:
                pending = {"fw": boot[1], "boot_id": int(boot[2])}
                continue
            health = HEALTH.search(line)
            if not health:
                continue
            uptime = int(health[1])
            if current is None or pending is not None or uptime < previous_uptime:
                current = {"file": path, "fw": None, "boot_id": None, "points": []}
                if pending:
                    current.update(pending)
                    pending = None
                boots.append(current)
            stacks = {k: int(v) for k, v in (kv.split("=") for kv in health[4].split())}
            current["points"].append({
                "uptime_s": uptime,
                "heap_free": int(health[2]),
                "heap_min": int(health[3]),
                "stacks": stacks,
            })
            previous_uptime = uptime
    return boots


def kb(n: int) -> str:
    return f"{n / 1024:.1f}"


def summarise(boot: dict) -> str:
    points = boot["points"]
    free = [p["heap_free"] for p in points]
    first_hour = [p["heap_min"] for p in points if p["uptime_s"] <= SETTLE_S]
    settled = first_hour[-1] if first_hour else points[0]["heap_min"]
    label = f"boot {boot['boot_id']}" if boot["boot_id"] is not None else "boot ?"
    fw = boot["fw"] or "?"
    hours = points[-1]["uptime_s"] / 3600
    return (
        f"{boot['file']:28s} {label:9s} fw={fw:16s} {len(points):3d} samples "
        f"{hours:5.1f} h  heap free KB first {kb(free[0])} low {kb(min(free))} "
        f"high {kb(max(free))} last {kb(free[-1])}  low-water KB 1 h {kb(settled)} "
        f"end {kb(points[-1]['heap_min'])}"
    )


def main():
    parser = argparse.ArgumentParser(description="Heap and stack trends from serial logs.")
    parser.add_argument("logs", nargs="*",
                        help="Log files. (Default: logs/*.log, *.log, firmware/*.log)")
    parser.add_argument("--csv", default=None,
                        help="Also write every sample to this CSV, one row per Health line.")
    parser.add_argument("--min-samples", type=int, default=1,
                        help="Skip boots with fewer Health lines than this. (Default: 1)")
    args = parser.parse_args()

    paths = args.logs or sorted(
        {p for g in DEFAULT_GLOBS for p in glob.glob(g)}, key=os.path.getmtime
    )
    boots = [b for p in paths for b in read_boots(p) if len(b["points"]) >= args.min_samples]
    if not boots:
        print("No Health lines found.")
        return

    print("Per boot (a leak looks like free heap and the low-water mark still falling at the end"
          " of a long boot):")
    for boot in boots:
        print("  " + summarise(boot))

    lowest = {}
    for boot in boots:
        for p in boot["points"]:
            for task, free in p["stacks"].items():
                lowest[task] = min(lowest.get(task, free), free)
    print("\nLowest free stack per task, all boots:")
    for task, free in sorted(lowest.items(), key=lambda kv: kv[1]):
        flag = "  <- under 1 KB" if free < LOW_STACK_BYTES else ""
        print(f"  {task:8s} {free:6d} B{flag}")

    lowest_heap = min(p["heap_min"] for b in boots for p in b["points"])
    print(f"\nLowest free heap seen anywhere: {kb(lowest_heap)} KB")

    if args.csv:
        tasks = sorted(lowest)
        with open(args.csv, "w", newline="", encoding="utf-8") as f:
            writer = csv.writer(f)
            writer.writerow(["file", "boot_id", "fw", "uptime_s", "heap_free", "heap_min"] + tasks)
            for boot in boots:
                for p in boot["points"]:
                    writer.writerow(
                        [boot["file"], boot["boot_id"], boot["fw"], p["uptime_s"],
                         p["heap_free"], p["heap_min"]] + [p["stacks"].get(t) for t in tasks]
                    )
        print(f"Wrote {args.csv}")


if __name__ == "__main__":
    main()
