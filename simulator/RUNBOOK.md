# RUNBOOK: Friday demo (11:00 America/Denver)

Owner keeps canary and laptop alive. This is the sequence and the recovery paths.

## Thursday after freeze (dev cleanup)

Done Friday morning: `sim-01` and `sim-02` are removed for good. The fleet is the two boards,
`sim-canary`, and one simulated device per benchmark connection mode (BENCHMARK.md §5):

| Device | Interval | Connection | Command |
|---|---|---|---|
| `sim-a` | 60 s | fresh (conn_mode 0) | `python3 -u sim.py canary --device sim-a --interval 60 --conn fresh` |
| `sim-b` | 60 s | keep-alive (conn_mode 1) | `python3 -u sim.py canary --device sim-b --interval 60 --conn keepalive` |
| `sim-c` | 10 s | keep-alive (conn_mode 1) | `python3 -u sim.py canary --device sim-c --interval 10 --conn keepalive` |
| `sim-d` | 10 s | fresh (conn_mode 0) | `python3 -u sim.py canary --device sim-d --interval 10 --conn fresh` |

The dashboard labels them with the mode (`DEVICE_LABELS` in `tools/dashboard/index.html`).
Run from `simulator/`, logging to `logs/`, e.g.
`nohup python3 -u sim.py canary --device sim-a --interval 60 --conn fresh > ../logs/sim-a.log 2>&1 &`.
The 10 s devices settle near 5/min, not 6: the next reading waits 10 s after the POST returns.

Leave `sim-canary` and `sim-a`..`sim-d` provisioned **and their processes running**.

## Friday morning, before the demo

1. **Laptop awake, Wi-Fi on, won't sleep.** `caffeinate` or the sleep settings; lid open if
   the demo is on the laptop itself.
2. **Canaries alive?** Five processes: `sim-canary`, `sim-a`..`sim-d`.
   ```
   pgrep -fl "sim.py canary"                       # processes running?
   ```
   Restart it if not:
   ```
   cd simulator && python3 -u sim.py canary --device sim-canary --interval 60
   ```
   (`-u`: unbuffered, so the log line shows up the moment a batch goes out.)
   A restart after dead time is safe: it reads the surviving actor state, resumes the seq,
   and stamps missed intervals as they were taken.
3. **Canary healthy in the backend?** This is demo step 5's canary half:
   ```
   curl -s https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com/devices/sim-canary | python3 -m json.tool
   ```
   Want: `"status": "ok"`, `"readings_per_min"` ≈ 1, `"last_seen_s"` small.
   It takes up to ~180 s to show 1/min after a cold restart — check with margin, not last-minute.
4. **Edge-case device:** `sim-a` (see below). Nothing to provision.

## During the demo

```
# canary vs silent board (step 5)
curl -s .../devices/sim-canary | python3 -m json.tool     # ok, 1/min
curl -s .../devices/esp32c6-01 | python3 -m json.tool     # silent

# edge cases on demand on sim-a, each self-checking (PASS/FAIL lines, exit 1 on failure).
# stop sim-a's canary first: it keeps its next seq in memory, so a run would make its
# next readings duplicates, and a canary reading mid-run would break the counter asserts.
pkill -f "sim.py canary --device sim-a "
python3 simulator/sim.py run --device sim-a --mode reorder --assert
python3 simulator/sim.py run --device sim-a --mode dup --assert
python3 simulator/sim.py run --device sim-a --mode burst --assert
# then restart it; it resumes from the backend's highest seq.
cd simulator && nohup python3 -u sim.py canary --device sim-a --interval 60 --conn fresh >> ../logs/sim-a.log 2>&1 &
```

`burst`'s lag p95 info line is lower on sim-a than on a never-run device: its lag buffer
already holds the canary's ~1 s samples (by design, see NOTES.md). Its alert should not trip.

## If something goes wrong

- **Canary POSTs failing** (errors in its log): it survives, keeps the unsent stamps, and
  retries every 3 s. Once the network is back the batch flushes as one old-stamped burst —
  fine for the demo (it *is* a burst).
- **Canary process dead:** restart (step 2, or the table above for `sim-a`..`sim-d`). Seq and
  counters resume from the backend actor, never from the laptop.
- **Forgot to stop `sim-a`'s canary before a run:** its next readings count as duplicates until
  it passes the run's seqs. Restart it; it re-reads the highest seq.
- **`readings_per_min` low right before the demo:** give it minutes, not seconds — the rate
  is over the last 5 min. A 2 h run before the demo is the safe posture.
- **Board not silent (it IS sending):** that's the real-device side, not the simulator.
- **A `--assert` run FAILs mid-demo:** show it — a FAIL line is also a working demo of the
  end-to-end check. Rerun the mode to confirm the backend state is what the PASSes expect.

## After the demo

Make sure `sim-a`'s canary is running again. Keep `sim-canary` and `sim-a`..`sim-d`
provisioned unless the owner decides otherwise.