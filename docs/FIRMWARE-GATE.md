# FIRMWARE GATE — handoff 5.10

Backend work starts only after every check below passes and the owner signs off. Each check
records the firmware version (`fw=` in the boot banner), the date, and real serial output or a log
summary. Paste evidence in place, or link a log in `docs/evidence/`.

## Capturing a log

```sh
source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
cd firmware
idf.py -p <port> monitor | tee ../gate-<check>.log     # Ctrl+] to stop
cd ..
python firmware/tools/check_gate_log.py gate-<check>.log
```

`check_gate_log.py` reads the log and reports:
- boots and reset reasons;
- whether `seq` only goes up, with any repeats or gaps;
- how deep the queue got, and whether it drained back to 0;
- POST statuses, handshakes and round-trip times;
- Wi-Fi drops with reason codes;
- error lines.

It exits 1 if it finds something that fails a check.

Until the backend exists, the build under test has **DEV ONLY: treat any 2xx as accepted** on (see
the README) and posts to httpbin. The banner shows `dev_accept_any_2xx=y`.

---

## Checks

| # | Check | How | Status |
|---|---|---|---|
| 1 | Clean checkout builds with the pinned IDF for esp32c6, no new warnings | CI `firmware` job (IDF v5.4.2 container) | ✅ CI |
| 2 | 2-hour soak on the hotspot, no reboots, `queue_depth` keeps returning to 0 | log for 2 h+, run the checker: 1 boot, `last=0`, no failure | ⏳ owner |
| 3 | Airplane mode 2–5 min: no reboot, queue grows, drains after, no missing/repeated seq | during the soak, or its own log | ⏳ owner |
| 4 | Power cycle mid-run: `boot_id` +1, `seq` resumes above the last one, queued readings survive and are sent | airplane mode on → wait 3 readings → unplug → plug in → airplane mode off | ⏳ owner |
| 5 | Hotspot off and on (not airplane mode): reconnects by itself; note how long | Personal Hotspot off for a minute, then on; time from `Disconnected` to `Got IP` | ⏳ owner |
| 6 | Sensor fault: error logged, LED5 solid, no crash, keeps retrying, recovers | unplug the BME280 (or its SDA) for 2–3 readings, plug back in | ⏳ owner |
| 7 | PIR: motion counted; immediate reading on first motion after 2 min quiet; ≤1 per 10 s | wave after 2+ min still: `immediate=y` + `trigger=motion`; wave again: `immediate=n` | ⏳ owner. **Warm-up part waived** (owner decision 2026-12-09, see INVENTORY.md) |
| 8 | Both `conn_mode` 0 and 1 work; `hs=` as expected | mode 1: `hs=y` first, then `hs=n` while the connection lasts. mode 0 (menuconfig): `hs=y` on every POST | ⏳ owner |
| 9 | Host tests pass | CI `host-tests` job (also under ASan/UBSan) | ✅ CI |
| 10 | Owner walkthrough (handoff 2a.6) and sign-off | — | ⏳ |

Also watch during the soak:
- LED behaviour, as listed in the README and the step 6 notes:
  - heartbeat blinking;
  - Wi-Fi solid;
  - a white flash per POST;
  - LED5 off.
- `UplinkTask stack after first POST. min_free_bytes=…` stays well above 1 KB.
- Whether `hs=n` lasts between POSTs at 60 s. If the connection is closed while idle,
  `Kept connection was closed. Reconnecting.` appears and mode 1 acts like mode 0. Measure it, don't
  assume (handoff 9, threats to validity).

---

## Evidence

### 1. Build
CI run [48239349359](https://github.com/Gi-z/telemnyx/actions/runs/48239349359), commit `0a71c60`, 2026-12-09.
Clean checkout in `espressif/idf:v5.4.2`:
```
-- App "telemnyx" version: 0a71c60
telemnyx.bin binary size 0x10d0f0 bytes. Smallest app partition is 0x1e0000 bytes. 0xd2f10 bytes (44%) free.
```
One compiler warning, pre-existing in the owner's code (`telemnyx_reset.c`: unused `total_frames` in the
startup animation). No warnings from new code.

### 2. Soak

**Attempt 1 — failed (fw `23c0cc8`, 2026-12-09).** After ~5 min (uptime 301 s), right after a stored reading
and a successful POST, the board reset with `rst:0x8 (TG1_WDT_HPSYS)` (interrupt watchdog). The panic
handler then crashed itself (nested `Guru Meditation … (<null>)`, impossible core numbers), so no backtrace
was printed and no core dump was written (`coredump-info`: partition blank). The next boot ran cleanly for
10 min.

Most likely cause: `SensorTask` stack overflow. It had 4 KB, and each reading formats floats and calls
`store_push()` → VFS → LittleFS, which recurses deeply when it compacts metadata (only every so many writes,
which fits the delay). An overflow past the canary corrupts neighbouring memory, which fits the corrupted
panic output. `UplinkTask` (8 KB, also LittleFS) peaked at ~2.7 KB used. Not confirmed (no dump).

Fix: `SensorTask` stack 4 → 8 KB, and a `Health.` line every 10 min with free heap, the lowest free heap,
and every task's minimum free stack, so the soak shows the real margins.

**Attempt 2 — failed (fw `ace473c`, 2026-12-09).** At uptime 121 s, UplinkTask aborted inside IDF's HTTP
client, with a full backtrace this time:
```
assert failed: http_on_body esp_http_client.c:315 (res_buffer->orig_raw_data == res_buffer->raw_data)
#3  http_on_body (length=206) esp_http_client.c:315
#5  esp_http_client_fetch_headers
#6  post_on_client uplink.c:238   (conn_mode 1, reused connection)
```
Cause: an ESP-IDF 5.4.2 HTTP client bug, triggered by how we drained responses. To keep the
connection reusable, the uplink dropped any response past its 2 KB buffer with
`esp_http_client_flush_response()`. That runs the parser, whose body callback adds every dropped byte
to `response->buffer->raw_len`, and nothing resets it. On the next request over the same connection,
body bytes that arrive with the headers are cached behind that stale count. If the cache comes out
bigger than our buffer, it's only partly read, and the following request asserts. httpbin echoes
the whole request back, so a batch of several readings gives a reply big enough to start this.

Fix (`uplink.c`, `drain_response()`): drain the rest of the body with our own `esp_http_client_read()`
loop, which resets the count on each chunk. A drain error fails the POST, so the kept connection is
closed rather than reused out of sync. The same bug may explain attempt 1 (it also crashed just after
a POST). The SensorTask stack fix stays either way.

**Attempt 3:** _checker output, fw, start/end time, last Health line._

### 3. Airplane mode
_log excerpt: Disconnected … POST failed … Queue flush started/finished._

### 4. Power cycle
_banner before and after, first POST after reboot._

### 5. Hotspot off/on
_reconnect time._

### 6. Sensor fault
_error lines, recovery line, LED5 observation._

### 7. PIR
_motion lines._

### 8. Connection modes
_POST lines for mode 0 and mode 1._

### 9. Host tests
CI run [48239349359](https://github.com/Gi-z/telemnyx/actions/runs/48239349359), commit `0a71c60`:
```
19 Tests 0 Failures 0 Ignored     (telemetry)
10 Tests 0 Failures 0 Ignored     (store)
19 Tests 0 Failures 0 Ignored     (telemetry, ASan + UBSan)
10 Tests 0 Failures 0 Ignored     (store, ASan + UBSan)
```

### 10. Sign-off
_owner, date._
