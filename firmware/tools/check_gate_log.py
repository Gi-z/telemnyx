#!/usr/bin/env python3
# Reads a captured serial log and summarises what the firmware gate (handoff 5.10) checks:
# reboots, seq gaps or repeats, queue depth draining back to 0, POST results, Wi-Fi drops and
# error lines.
#
#   cd firmware && idf.py -p <port> monitor | tee ../gate-soak.log      (Ctrl+] to stop)
#   python firmware/tools/check_gate_log.py gate-soak.log
#
# It only reads the log. Exit code 1 if it found something that fails a gate check.

import re
import statistics
import sys

ANSI = re.compile(r"\x1b\[[0-9;]*m")
# "I (12345) tag: message"
LINE = re.compile(r"^([IWE]) \((\d+)\) ([^:]+): (.*)$")
KEY_VALUE = re.compile(r"(\w+)=(\"[^\"]*\"|\S+)")
# log lines from different tasks can come out a little out of order.
UPTIME_JITTER_MS = 10000


def fields(message):
    return {k: v.strip('"') for k, v in KEY_VALUE.findall(message)}


def acked_seqs(posts: list) -> set:
    acked = set()
    for p in posts:
        if 200 <= p["status"] < 300:
            acked.update(range(p["first"], p["last"] + 1))
    return acked


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: check_gate_log.py <serial log>")

    boots = []  # (boot_id, reset_reason, fw)
    stored = []  # (boot index, seq, queue_depth)
    posts = []  # dicts from "POST done." lines
    wifi_drops = []  # reason codes
    errors = {}  # "tag: message start" -> count
    flushes = []
    sensor_errors = 0
    queue_full = 0
    last_uptime_ms = -1
    boot_line_due = False  # a restart was seen; the next "Boot." line belongs to it

    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = ANSI.sub("", raw).strip()
            match = LINE.match(line)
            if not match:
                continue
            level, uptime, tag, message = match.groups()
            values = fields(message)

            # uptime going back means the board restarted, even if the monitor reconnected too
            # late to catch the "Boot." line (unplug and replug).
            uptime_ms = int(uptime)
            if uptime_ms + UPTIME_JITTER_MS < last_uptime_ms:
                boots.append(("?", "unknown (no Boot. line in log)", None))
                boot_line_due = True
            last_uptime_ms = uptime_ms

            if tag == "telemnyx" and message.startswith("Boot."):
                boot = (values.get("boot_id"), values.get("reset_reason"), values.get("fw"))
                if boot_line_due:
                    boots[-1] = boot
                else:
                    boots.append(boot)
                boot_line_due = False
            elif tag == "telemnyx" and message.startswith("Reading stored."):
                stored.append((len(boots), int(values["seq"]), int(values["queue_depth"])))
            elif tag == "uplink" and message.startswith("POST done."):
                first, last = values["seq"].split("-")
                posts.append({
                    "first": int(first),
                    "last": int(last),
                    "status": int(values["status"]),
                    "rtt_ms": int(values["rtt_ms"]),
                    "hs": values.get("hs"),
                    "mode": values.get("mode"),
                })
            elif tag == "wifi_sta" and message.startswith("Disconnected"):
                wifi_drops.append(values.get("reason"))
            elif tag == "uplink" and message.startswith("Queue flush"):
                flushes.append(message)
            elif "reading BME280" in message:
                sensor_errors += 1
            elif message.startswith("Queue full."):
                queue_full += 1

            if level == "E":
                key = f"{tag}: {message[:60]}"
                errors[key] = errors.get(key, 0) + 1

    problems = []

    # -- reboots --
    print(f"Boots in log: {len(boots)}")
    for boot_id, reason, fw in boots:
        print(f"  boot_id={boot_id} reset_reason={reason} fw={fw}")
    for boot_id, reason, _ in boots[1:]:
        if reason not in ("power_on", "external", "software", "usb", "unknown (no Boot. line in log)"):
            problems.append(f"crash-type reboot: boot_id={boot_id} reset_reason={reason}")

    # -- seq on the device side: increasing, no repeats, gaps listed --
    print(f"\nReadings stored: {len(stored)}")
    gaps = []
    repeats = 0
    for (boot_a, seq_a, _), (boot_b, seq_b, _) in zip(stored, stored[1:]):
        if seq_b <= seq_a:
            repeats += 1
            problems.append(f"seq did not increase: {seq_a} then {seq_b}")
        elif boot_a == boot_b and seq_b != seq_a + 1:
            gaps.append((seq_a, seq_b))
    if stored:
        print(f"  seq {stored[0][1]} .. {stored[-1][1]}")
    print(f"  repeats: {repeats}")
    print(f"  gaps within a boot: {len(gaps)} {gaps[:5]}")
    if gaps:
        problems.append("seq gap within a boot (a reading was lost after its seq was taken)")

    # -- queue depth --
    depths = [depth for _, _, depth in stored]
    if depths:
        back_to_zero = sum(1 for a, b in zip(depths, depths[1:]) if a > 0 and b == 0)
        print(f"\nQueue depth (at each reading): max={max(depths)} last={depths[-1]}"
              f" times_back_to_0={back_to_zero}")
        # the queue counts as drained if a 2xx POST after the last reading covered it.
        if depths[-1] > 1 and stored[-1][1] not in acked_seqs(posts):
            problems.append(f"queue_depth={depths[-1]} at the end of the log (should drain to 0)")
    print(f"  queue-full drops: {queue_full}")
    for message in flushes:
        print(f"  {message}")

    # -- POSTs --
    print(f"\nPOSTs: {len(posts)}")
    if posts:
        statuses = {}
        for p in posts:
            statuses[p["status"]] = statuses.get(p["status"], 0) + 1
        print(f"  by status: {dict(sorted(statuses.items()))}")
        print(f"  handshakes: {sum(1 for p in posts if p['hs'] == 'y')} of {len(posts)}"
              f" (modes {sorted(set(p['mode'] for p in posts))})")
        ok = [p["rtt_ms"] for p in posts if 200 <= p["status"] < 300]
        if len(ok) >= 2:
            q = statistics.quantiles(ok, n=20, method="inclusive")
            print(f"  rtt_ms (2xx): p50={statistics.median(ok):.0f} p95={q[18]:.0f} max={max(ok)}")

        # every stored reading should end up in a 2xx POST, unless still queued at the end.
        acked = acked_seqs(posts)
        not_sent = [seq for _, seq, _ in stored if seq not in acked]
        print(f"  stored but not seen in a 2xx POST: {len(not_sent)} {not_sent[:10]}")

    # -- Wi-Fi --
    print(f"\nWi-Fi disconnects: {len(wifi_drops)} reasons={sorted(set(wifi_drops))}")

    # -- errors --
    print(f"\nError lines: {sum(errors.values())} (sensor read failures: {sensor_errors})")
    for key, count in sorted(errors.items(), key=lambda item: -item[1])[:10]:
        print(f"  {count:4d}  {key}")

    print()
    if problems:
        print("CHECK FAILED:")
        for problem in problems:
            print(f"  - {problem}")
        sys.exit(1)
    print("No gate problems found in this log.")


if __name__ == "__main__":
    main()
