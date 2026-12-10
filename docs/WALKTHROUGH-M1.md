# WALKTHROUGH — firmware M0 + M1 (handoff 2a.6, gate check 10)

What changed since the import (`2b8dbe1`), how a reading travels through the code, and what could
come up in Q&A. Function lists are one line each. "New" means written for telemnyx; "changed"
means it was your function and was changed.

## 1. Data flow

```
boot (app_main)
  NVS: wifi_ssid/pass, device_id, key_id, secret, ingest_url   ── missing? red LED, stop
  count_boot(): boot_id+1, seq starts at the saved ceiling      (nvs_state partition)
  load_runtime_cfg(): interval_s, conn_mode from the last server cfg, else Kconfig
  store_mount + store_init: LittleFS queue at /lfs, finds what's still queued
  SensorTask starts ─────────────────────────────────────────────────────────────┐
  Wi-Fi (waits for an IP; reconnects with backoff forever) → SNTP → ipinfo once   │
  UplinkTask starts, LEDTask starts, Health line every 10 min                     │
                                                                                  │
SensorTask (take_readings)                                                        │
  every interval_s, or right away when PIRTask asks (first motion after 2 min)  ◄─┘
  take_reading(): BME280 forced read → seq_take() → timestamp (0 until SNTP)
                  → motion_count, rssi, queue_depth, cfg_ver → store_push() → wake UplinkTask
  sensor read fails: no reading, LED5 solid, sensor re-initialised next time

UplinkTask (send_readings)
  queue empty → sleep until woken (or 5 s)
  no Wi-Fi → wait
  store_peek() up to 20 oldest → build_batch_json() → sign_body() HMAC-SHA256
  post_batch(): conn_mode 0 = new TLS each time; 1 = kept connection, one reconnect if stale
  2xx → handle_response(): per-seq outcomes → store_pop() the front ones that are done;
        alert → LED4; new cfg → apply_runtime_cfg() (saved, used from the next reading)
  401 → keep everything, wait 5 min, LED5 4 Hz
  400 → retry twice, then drop that batch (firmware bug, would block the queue)
  network/TLS/5xx → keep everything, backoff 2..60 s with jitter, LED5 1 Hz

LEDTask (show_status), redrawn every tick
  LED1 heartbeat (white, 1/255)  LED2 Wi-Fi (blue)  LED3 POST flash / queue (green)
  LED4 alert from the server (red)  LED5 errors (orange: 4 Hz auth, solid sensor, 1 Hz send)
```

A reading is only removed from flash after the server gives it an outcome. Every failure path keeps
it. That's what checks 2–5 showed.

## 2. Files and functions

### `firmware/main/main.c` (changed)
CSI, ESP-NOW, WPS, mDNS and OTA are gone (approved cuts). `app_main` is still your boot sequence, with
the steps above added.
- `load_identity` (new): reads device_id, key_id, secret and ingest_url from NVS and checks them.
- `count_boot` (new): adds 1 to boot_id and starts seq at the saved ceiling.
- `reset_reason_name` (new): esp reset reason → the schema's name (`power_on`, `panic`, ...).
- `ingest_host` (new): just the host part of ingest_url, for the banner (no path in logs).
- `log_boot_banner` (new): the `Boot.` and `Config.` lines.
- `take_reading` (new): one reading, start to finish, into the queue.
- `take_readings` (new): SensorTask loop: interval schedule plus PIR readings.
- `stack_free`, `log_health` (new): the `Health.` line (heap and each task's free stack).

### `_components/telemetry/` (new, pure C, host tested)
The wire format and the seq rules, with no ESP-IDF calls, so they run in the host tests.
- `seq_boot`, `seq_take`: seq handed out in blocks of 100; tells the caller when to save the next ceiling.
- `is_valid_device_id`, `is_valid_key_id`: the schema's character rules.
- `build_reading_json`, `build_batch_json`: reading → JSON with bounded `snprintf` (`fits()` checks).
- `sign_body`: HMAC-SHA256 of the exact body bytes, as hex (mbedTLS).
- `outcome_name`, `outcome_removes_reading`: `accepted`, `late`, `duplicate` and `rejected` leave the queue; unknown stays.
- `parse_ingest_response` (+ `read_ingest_response`, `parse_cfg`, `get_u32`): the server's reply with cJSON, range-checked.

### `_components/store/` (new, host tested)
The offline queue: LittleFS files `q<segment>.bin`, 50 records each, plus a `pos` file.
- `store_mount` / `store_init`: mount the `littlefs` partition; `scan()` finds the segments and reads `pos`.
- `store_push`: append one record (magic + reading + CRC). Full queue: drop the oldest, count it.
- `store_peek`: read up to N oldest without removing them. A record with a bad CRC is dropped (and counted) once it's the oldest.
- `store_pop`: move the head past N records and save `pos` (tmp file, then rename); delete empty segments.
- `store_clear`, `store_count`, `store_dropped`: housekeeping and counters.
- Internals: `lock`/`unlock` (mutex: SensorTask pushes while UplinkTask peeks), `crc32`, `segment_path`,
  `segment_records`, `records_in`, `delete_segment`, `parse_segment_name`, `save_pos`, `load_pos`,
  `advance_head`, `read_record`.

### `_components/uplink/` (new)
- `log_public_ip`: one GET to ipinfo at boot; the log shows `AS63440 TELNYX LLC` (proof of the path).
- `send_readings`: UplinkTask loop (section 1).
- `post_batch`: conn_mode 0 or 1; `create_client` / `close_client` / `uplink_http_event` around it.
- `drain_response`: reads any response past our 2 KB buffer and throws it away, so a kept connection stays in step.
- `handle_response`, `find_outcome`: turn the reply into how many readings leave the queue.
- `next_backoff`, `with_jitter`: 2, 4, 8 ... 60 s, ±20%.
- `log_depth_change`: one line when the queue crosses 20/100/500/1000/1500.
- `notify_reading_stored`, `is_alert_active`, `has_auth_error`, `has_send_error`, `take_post_success`:
  event-group bits other tasks read (SensorTask wakes it; LEDTask reads its state).

### `_components/runtime_cfg/` (new)
- `load_runtime_cfg`: the last server cfg from `nvs_state` if valid, else the Kconfig defaults.
- `apply_runtime_cfg`: check range (interval 5–3600 s, conn_mode ≤ 1), save, then use.
- `get_cfg_ver`, `get_interval_s`, `get_conn_mode`.

### Your components
- `telemnyx_nvs` (changed): helpers return `esp_err_t` and read into caller buffers (S3). New:
  `read_u32_from_nvs`/`write_u32_to_nvs`, `read_blob_from_nvs` (the secret),
  `read_u32_from_state`/`write_u32_to_state` (the `nvs_state` partition: boot_id, seq_ceil, cfg).
  Errors log the key, never the value (S5).
- `telemnyx_bme280` (changed): forced mode, ×1, filter off; reads return `esp_err_t` (S2);
  `read_bme280` (new) does one measurement; `has_sensor_error` (new) for LED5. The old protobuf send
  is gone.
- `telemnyx_pir` (changed): `check_pir_state` is still your loop, now counting motion and asking for
  a reading on the first motion after 2 min quiet, at most one per 10 s. New: `count_motion`,
  `take_motion_count`, `wait_for_motion_reading`. No warm-up (your call).
- `telemnyx_reset` (changed): Telnyx colours in the startup pattern, `stop_startup_pattern` waits
  until the pattern has stopped (S4), and factory reset is a 10 s BOOT hold. New: `show_status`
  (LEDTask), `start_led_status`, `set_status_pixel`, `blink`. WPS is gone.
- `wifi_sta` (changed): `reconnect_wifi` (new, WiFiRetryTask): backoff 1, 2, 4, 8, then every 10 s
  instead of `esp_restart()` (S1). New: `is_wifi_connected`, `get_wifi_rssi`. mDNS is gone.
- `sntp_recv` (changed): `is_time_synced` and the `Time synced. first_sync=…` line.
- `telemnyx_util`: unchanged apart from the cuts (sockets, mDNS lookup).

### Tools, tests, CI
- `firmware/tools/gen_nvs.py`: `.env` → `nvs.bin` (and flashes only the nvs partition with `--port`).
  Makes `DEVICE_SECRET` if missing; never prints secrets.
- `firmware/tools/check_gate_log.py`: the gate checker. `firmware/tools/serial_log.py`: logging without a terminal.
- `schema/`: JSON schema, valid/invalid fixtures, HMAC test vector, `validate.py`.
- Host tests (Unity): telemetry (19) and store (10), also under ASan/UBSan. CI: schema, host tests, firmware build.

## 3. Things that could come up in Q&A

- **seq jumps by up to 100 after a reboot** (3005 → 3100 in check 4). seq_ceil is saved once per 100
  readings, not on every reading (flash wear). A new boot starts at the saved ceiling, so seq never
  repeats. `boot_id` tells the server not to count that jump as missing readings.
- **`queue_depth` in a reading counts the readings waiting before it**, not including itself. So a
  reading taken while offline can show `queue_depth=0`.
- **Readings before SNTP have `ts_synced=false` and no timestamp.** No made-up times. The server orders
  by seq and uses its own receive time.
- **DEV mode is on in your local build** (`dev_accept_any_2xx=y` in the banner): any 2xx from httpbin
  empties the batch. It's off in the repo and must be off for the real backend; the banner and a
  warning line show it.
- **LED4 (alert) never lights yet.** The device never decides an alert itself; only the server's reply
  turns it on.
- **Remote cfg hasn't run end to end.** The parsing is host tested; applying it needs the backend.
- **The BME280 reads ~30 °C indoors:** board heat. The offset TODO is in INVENTORY.md.
- **ipinfo GET at every boot** costs cellular data: a TLS handshake plus the reply. TODO: skip it during benchmark runs.
- **Two IDF bugs we worked around:** `esp_http_client_flush_response` on a kept connection (soak
  crash 2, `drain_response`), and the BME280 driver's mode-switch timing (150 ms wait in `init_bme280`).
- **Main task stack is 10 KB**, set during the crash hunt. The Health lines show 7.7 KB free; it can come
  down to 7 KB later.
- **Why HMAC-SHA256, and why no timestamp in the signature?** Compared with the salt + time-bucket
  schemes some arcade and game clients use, e.g. `SHA256(payload || minute || static_salt)`:
  - *Per-device key, not one shared salt.* A static salt ships in every client, so one extracted binary
    can sign for everyone. Our key is generated per board by `gen_nvs.py` and stored under that
    device's KV entry. A stolen board exposes only its own key, and `key_id` allows rotation.
  - *HMAC, not a plain hash.* HMAC is the standard keyed construction. `hash(secret || msg)` is open
    to length extension, and HMAC avoids it whatever the order. Python's `hmac`, Node's `createHmac`
    and mbedTLS all produce the same output; `schema/fixtures/hmac/` checks that.
  - *What it covers.* The exact body bytes, so changing any reading breaks the signature. TLS keeps
    the data private. The signature proves which device sent it and that nothing was changed.
  - *seq instead of time.* A minute-bucket signature only works if the clocks agree, and a request
    sent just before a minute rolls over fails. It can't work here: readings from before SNTP sync have
    no real time, and after an outage a batch is sent long after its readings were taken (check 3).
    A replayed batch passes the signature check but changes nothing: the actor already has those seqs
    and returns `duplicate`, or `too_old` past 1024 behind. A replay still costs the server one
    ingest's work.
  - *Responses aren't signed.* The device trusts the reply (`cfg`, `alert`) because TLS checks the
    server's certificate. Signing replies with the same device key is possible hardening (it would change
    the wire contract), listed in ARCHITECTURE.md and not planned for the demo.
- **Check 6 (sensor unplug) was waived.** The board is a finished PCB, so the fault path hasn't run on
  hardware.

### Code that needs more than a two-line comment
- `drain_response` (uplink.c) and the comment above it: why our own read loop, not the IDF flush.
- `scan()` (store.c): rebuilding the queue at boot from segment files plus `pos`, including after a clear.
- `seq_take` (telemetry.c): when the ceiling must be saved before the reading is stored.
- `take_readings` (main.c): the schedule maths when the interval changes or a reading runs late.

## 4. Sign-off

Gate status: checks 1–5, 7, 8 and 9 pass, and check 6 is waived. Evidence is in `docs/FIRMWARE-GATE.md`.

- [x] Owner has read this walkthrough and can explain each part.
- [x] Firmware gate signed off. Owner: giz. Date: 2026-12-09.
