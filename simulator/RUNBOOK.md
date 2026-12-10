# RUNBOOK: Friday demo (11:00 America/Denver)

Owner keeps canary and laptop alive. This is the sequence and the recovery paths.

## Thursday after freeze (dev cleanup)

```
python3 simulator/sim.py remove --device sim-01
python3 simulator/sim.py remove --device sim-02
```

Leave `sim-canary` provisioned **and the canary process running** over the weekend.

## Friday morning, before the demo

1. **Laptop awake, Wi-Fi on, won't sleep.** `caffeinate` or the sleep settings; lid open if
   the demo is on the laptop itself.
2. **Canary alive?**
   ```
   pgrep -fl "sim.py canary"                       # process running?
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
4. **Re-provision the demo edge-case devices** (removed Thursday):
   ```
   python3 simulator/sim.py provision --device sim-01 --device sim-02
   ```
   Re-provisioning resumes the surviving counters/highest seq — the simulator always queries
   first, so nothing needs resetting.

## During the demo

```
# canary vs silent board (step 5)
curl -s .../devices/sim-canary | python3 -m json.tool     # ok, 1/min
curl -s .../devices/esp32c6-01 | python3 -m json.tool     # silent

# edge cases on demand, each self-checking (PASS/FAIL lines, exit 1 on failure)
python3 simulator/sim.py run --device sim-01 --mode reorder --assert
python3 simulator/sim.py run --device sim-01 --mode dup --assert
python3 simulator/sim.py run --device sim-02 --mode burst --assert
```

`burst`'s lag p95 info line is most impressive on a never-run device; after other runs the
cumulative lag buffer lowers it (by design, see NOTES.md).

## If something goes wrong

- **Canary POSTs failing** (errors in its log): it survives, keeps the unsent stamps, and
  retries every 3 s. Once the network is back the batch flushes as one old-stamped burst —
  fine for the demo (it *is* a burst).
- **Canary process dead:** restart (step 2). Seq and counters resume from the backend actor,
  never from the laptop.
- **`readings_per_min` low right before the demo:** give it minutes, not seconds — the rate
  is over the last 5 min. A 2 h run before the demo is the safe posture.
- **Board not silent (it IS sending):** that's the real-device side, not the simulator.
- **A `--assert` run FAILs mid-demo:** show it — a FAIL line is also a working demo of the
  end-to-end check. Rerun the mode to confirm the backend state is what the PASSes expect.

## After the demo

```
python3 simulator/sim.py remove --device sim-01
python3 simulator/sim.py remove --device sim-02
```

Keep `sim-canary` provisioned unless the owner decides otherwise.