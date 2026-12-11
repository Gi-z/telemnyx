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
| 2 | 2-hour soak on the hotspot, no reboots, `queue_depth` keeps returning to 0 | log for 2 h+, run the checker: 1 boot, `last=0`, no failure | ✅ 2026-12-09, fw `465f1a0` |
| 3 | Airplane mode 2–5 min: no reboot, queue grows, drains after, no missing/repeated seq | during the soak, or its own log | ✅ 2026-12-09, fw `465f1a0` |
| 4 | Power cycle mid-run: `boot_id` +1, `seq` resumes above the last one, queued readings survive and are sent | airplane mode on → wait 3 readings → unplug → plug in → airplane mode off | ✅ 2026-12-09, fw `b348f2e` |
| 5 | Hotspot off and on (not airplane mode): reconnects by itself; note how long | Personal Hotspot off for a minute, then on; time from `Disconnected` to `Got IP` | ✅ 2026-12-09, fw `73f8b7e`. ~61 s offline; back within ≤12 s of the hotspot returning |
| 6 | Sensor fault: error logged, LED5 solid, no crash, keeps retrying, recovers | unplug the BME280 (or its SDA) for 2–3 readings, plug back in | **Waived** (owner decision 2026-12-09: the board is a finished PCB with the BME280 soldered on, so the sensor can't be disconnected) |
| 7 | PIR: motion counted; immediate reading on first motion after 2 min quiet; ≤1 per 10 s | wave after 2+ min still: `immediate=y` + `trigger=motion`; wave again: `immediate=n` | ✅ 2026-12-09, fw `92a0d9c`. **Warm-up part waived** (owner decision 2026-12-09, see INVENTORY.md) |
| 8 | Both `conn_mode` 0 and 1 work; `hs=` as expected | mode 1: `hs=y` first, then `hs=n` while the connection lasts. mode 0 (menuconfig): `hs=y` on every POST | ✅ 2026-12-09, fw `4b57d94` (mode 0), `465f1a0` (mode 1) |
| 9 | Host tests pass | CI `host-tests` job (also under ASan/UBSan) | ✅ CI |
| 10 | Owner walkthrough (handoff 2a.6) and sign-off | `docs/WALKTHROUGH-M1.md` | ✅ 2026-12-09, owner giz |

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

**Attempt 3: passed (fw `465f1a0`, 2026-12-08 23:33 to 2026-12-09 01:40 MST, 2 h 6 min, uptime 7561 s).**
The run includes the owner's airplane-mode and hotspot-rejoin tests (29 Wi-Fi drops) and the check 3
outage. Checker output:
```
Boots in log: 1
  boot_id=26 reset_reason=usb fw=465f1a0
Readings stored: 138
  seq 2500 .. 2637
  repeats: 0
  gaps within a boot: 0 []
Queue depth (at each reading): max=5 last=0 times_back_to_0=4
  queue-full drops: 0
POSTs: 130
  by status: {200: 130}
  handshakes: 14 of 130 (modes ['1'])
  rtt_ms (2xx): p50=676 p95=3441 max=3765
  stored but not seen in a 2xx POST: 0 []
Wi-Fi disconnects: 29 reasons=['2', '200', '201', '205']
Error lines: 6 (sensor read failures: 0)
     3  transport_base: poll_write select error 113, errno = Software caused connect
     3  HTTP_CLIENT: Error write request
No gate problems found in this log.
```
The 6 error lines are 3 POSTs over a kept connection that died while Wi-Fi was down. Each one was
logged, the connection was reopened, and the batch was sent (`Kept connection was closed. Reconnecting.`).

The last Health line is the same as at 10 min. Heap and stacks are flat, with no leak:
```
Health. uptime_s=7219 heap_free=241396 heap_min=224728 stack_min_free: main=7692 sensor=6144 uplink=5392 led=2632 pir=1264 wifi=1424 reset=1708
```

### 3. Airplane mode
Same log as the attempt 3 soak (fw `465f1a0`). Airplane mode was on for 5 min: from `Disconnected` at
7228.5 s to `Associated` at 7528.8 s. That covered 6 readings, seq 2631–2636, including one motion-triggered
reading. When Wi-Fi returned, one POST sent all of them:
```
W (7228516) wifi_sta: Disconnected from access point. reason=200 rssi=-8
I (7228522) wifi_sta: Reconnecting to Wi-Fi. attempt=1 backoff_ms=1000
W (7231935) wifi_sta: Disconnected from access point. reason=201 rssi=-128
...                                                   (backoff 2, 4, 8, 16 s, then every 30 s)
I (7261097) telemnyx: Reading stored. seq=2631 trigger=interval ... queue_depth=0
I (7321098) telemnyx: Reading stored. seq=2632 trigger=interval ... queue_depth=1
I (7368560) telemnyx: Reading stored. seq=2633 trigger=motion ... queue_depth=2
I (7381100) telemnyx: Reading stored. seq=2634 trigger=interval ... queue_depth=3
I (7441100) telemnyx: Reading stored. seq=2635 trigger=interval ... queue_depth=4
I (7501101) telemnyx: Reading stored. seq=2636 trigger=interval ... queue_depth=5
I (7528817) wifi_sta: Associated with access point.
I (7529873) wifi_sta: Got IP. ip=172.20.10.2
W (7530126) uplink: Kept connection was closed. Reconnecting.
I (7533254) uplink: POST done. seq=2631-2636 count=6 mode=1 hs=y rtt_ms=3121 status=200 tx_body=1303 rx_body=3920
I (7561105) telemnyx: Reading stored. seq=2637 trigger=interval ... queue_depth=0
```
The board didn't reboot. All 6 readings were sent, with no missing or repeated seq, and the queue was
back to 0 at the next reading. Under this firmware the retry backoff reaches 30 s, so the board can take
up to 30 s to notice the hotspot is back. `37e1c68` caps the backoff at 10 s; it hasn't been flashed yet.

### 4. Power cycle
fw `b348f2e`, owner's `../logs/check4.log`, 2026-12-09. Airplane mode went on at 44.7 s into boot 30, and
4 readings (seq 3002–3005) queued. Then the board was unplugged and plugged back in. The monitor
reconnected about 1 s into the new boot, so that boot's `Boot.` line isn't in the log. The uptime
going back to ~1 s shows the restart, and so does seq jumping to 3100. That jump is boot 30's saved
ceiling (`seq_ceil=3100`), which only `count_boot()` hands out at startup, in the same step that adds 1
to `boot_id`. The 4 queued readings survived the power loss and were sent in the first POST after
Wi-Fi came back:
```
I (498) telemnyx: Boot counted. boot_id=30 seq=3000 seq_ceil=3100
...
W (44698) wifi_sta: Disconnected from access point. reason=200 rssi=-23
I (61091) telemnyx: Reading stored. seq=3002 trigger=interval ts_synced=true ... queue_depth=0
I (121092) telemnyx: Reading stored. seq=3003 trigger=interval ts_synced=true ... queue_depth=1
I (181094) telemnyx: Reading stored. seq=3004 trigger=interval ts_synced=true ... queue_depth=2
I (241139) telemnyx: Reading stored. seq=3005 trigger=interval ts_synced=true ... queue_depth=3
                                       (unplugged, plugged back in: uptime restarts)
I (1134) telemnyx: Reading stored. seq=3100 trigger=interval ts_synced=false ... queue_depth=4
I (1418) telemnyx: Reading stored. seq=3101 trigger=motion ts_synced=false ... queue_depth=5
I (2737) wifi_sta: Got IP. ip=172.20.10.2
I (11914) uplink: POST done. seq=3002-3101 count=6 mode=1 hs=y rtt_ms=2945 status=200 tx_body=1294 rx_body=3914
```
Checker: 2 boots, no repeats, no gaps within a boot, every stored reading in a 2xx POST, 0 error lines.
(`check_gate_log.py` now spots a restart from the uptime going back, for logs like this one where the
`Boot.` line is missing.) While Wi-Fi was down, reconnect attempts came every ~12 s, which is the 10 s
backoff cap plus the scan.

### 5. Hotspot off/on
fw `73f8b7e`, owner's `../logs/check5.log`, 2026-12-09. The hotspot was off for about a minute. The board noticed
right away (reason 200: beacons stopped), then retried with backoff 1, 2, 4, 8 s and then every 10 s
(the cap), with no reboot. From `Disconnected` to `Got IP` took **60.9 s**, nearly all of it the
hotspot being off. Retries came every ~12.4 s (10 s backoff plus the scan), so the board rejoins within
about 12 s of the hotspot coming back. The kept connection had died, so the first POST failed on write.
The uplink reopened the connection, and the reading taken while offline (seq 3302) was sent:
```
W (35373) wifi_sta: Disconnected from access point. reason=200 rssi=-30
I (35379) wifi_sta: Reconnecting to Wi-Fi. attempt=1 backoff_ms=1000
W (38792) wifi_sta: Disconnected from access point. reason=201 rssi=-128
...                                                   (backoff 2, 4, 8 s, then 10 s)
I (61092) telemnyx: Reading stored. seq=3302 trigger=interval ts_synced=true ...
W (84839) wifi_sta: Disconnected from access point. reason=201 rssi=-128
I (84839) wifi_sta: Reconnecting to Wi-Fi. attempt=7 backoff_ms=10000
I (95180) wifi_sta: Associated with access point.
I (96240) wifi_sta: Got IP. ip=172.20.10.2
E (97101) transport_base: poll_write select error 113, errno = Software caused connection abort, fd = 54
E (97109) HTTP_CLIENT: Error write request
W (97115) uplink: Kept connection was closed. Reconnecting.
I (100201) uplink: POST done. seq=3302-3302 count=1 mode=1 hs=y rtt_ms=3079 status=200 tx_body=216 rx_body=1035
I (121800) uplink: POST done. seq=3303-3303 count=1 mode=1 hs=n rtt_ms=696 status=200 tx_body=216 rx_body=1035
```
Checker: 1 boot, no repeats or gaps, every stored reading in a 2xx POST.

### 6. Sensor fault
Waived, 2026-12-09. The board is a finished PCB with the BME280 soldered on, so the sensor can't be disconnected. The fault path has not run on hardware: `read_bme280()` failing → `SENSOR_ERROR_BIT` → LED5 solid → re-init on the next reading. Soak attempt 3 had 0 sensor read failures in 138 readings.

### 7. PIR
fw `92a0d9c`, `../logs/gate-checks.log`, 2026-12-09 01:45. First motion 3.6 min after boot, with no motion
before it. That motion got an immediate reading. A second motion 1.2 s later was counted but got no
reading, because readings are at most one per 10 s:
```
I (217458) telemnyx_pir: PIR motion. motion_count=1 immediate=y
I (217492) telemnyx: Reading stored. seq=2804 trigger=motion ts_synced=true temp_c=32.48 rh_pct=13.3 pressure_hpa=839.4 motion_count=1 queue_depth=0
I (218020) uplink: POST done. seq=2804-2804 count=1 mode=1 hs=n rtt_ms=518 status=200 tx_body=216 rx_body=1035
I (218358) telemnyx_pir: PIR motion ended.
I (218692) telemnyx_pir: PIR motion. motion_count=1 immediate=n
```
`motion_count` counts motions since the last reading, so it starts again at 1 after seq 2804.

### 8. Connection modes
**Mode 0** (fresh TLS per POST): fw `4b57d94`, owner's `../logs/check8.log`, 2026-12-09. Built with
`CONFIG_UPLINK_CONN_MODE=0`. Every POST did a handshake, all returned 200, and the checker found no problems:
```
I (556) telemnyx: Config. device_id=esp32c6-01 key_id=k1 ingest_host=httpbin.org cfg_ver=0 interval_s=60 conn_mode=0 dev_accept_any_2xx=y
I (18524) uplink: POST done. seq=3400-3401 count=2 mode=0 hs=y rtt_ms=3033 status=200 tx_body=427 rx_body=1611
I (64025) uplink: POST done. seq=3402-3402 count=1 mode=0 hs=y rtt_ms=2925 status=200 tx_body=216 rx_body=1035
I (124405) uplink: POST done. seq=3403-3403 count=1 mode=0 hs=y rtt_ms=3302 status=200 tx_body=216 rx_body=1035
```
**Mode 1** (keep-alive): from the soak (attempt 3, fw `465f1a0`). 14 of 130 POSTs did a handshake: the
first one, plus one after each Wi-Fi drop. The rest reused the connection, so at 60 s a kept connection
does survive idle on this path (handoff 9). Reused POSTs take ~0.7 s, against ~3 s with a handshake:
```
rtt_ms (2xx): p50=676 p95=3441 max=3765      handshakes: 14 of 130 (modes ['1'])
```

### 9. Host tests
CI run [48239349359](https://github.com/Gi-z/telemnyx/actions/runs/48239349359), commit `0a71c60`:
```
19 Tests 0 Failures 0 Ignored     (telemetry)
10 Tests 0 Failures 0 Ignored     (store)
19 Tests 0 Failures 0 Ignored     (telemetry, ASan + UBSan)
10 Tests 0 Failures 0 Ignored     (store, ASan + UBSan)
```

### 10. Sign-off
Signed off by the owner (giz), 2026-12-09, after reading `docs/WALKTHROUGH-M1.md`. Final firmware:
`b26391d` (build with `conn_mode=1`). Checks 1–5 and 7–9 passed. Check 6 was waived because the
sensor is soldered to the PCB. **The firmware gate is passed, and backend work can start.**
