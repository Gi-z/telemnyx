# INVENTORY — existing firmware, as found

Source: `sensorcoex` + 12 `_components/` imported from throwie @ `fb1135d` (commit `2b8dbe1`).
Written 2026-12-08, before any changes. Line numbers refer to that import.
Names are as found at import. Components have since been renamed `throwie_*` → `telemnyx_*`, and
`sensorcoex` → `telemnyx` (project, binary and log tag).

---

## 1. ESP-IDF version

**Pinned: ESP-IDF v5.4.2.** Evidence: `firmware/dependencies.lock:67` (`idf: version: 5.4.2`), the owner's
`deploy_ota.sh` sourced `esp-idf-v5.4.2/export.sh`, and a clean build with 5.4.2 succeeds.
v5.2.2 is also installed on this machine but isn't used.

5.4.2 is ≥ 5.2, so the `i2c_master` driver is available. We **don't** switch to it, because the BME280 path
goes through `espressif/i2c_bus` 1.4.0, which works (see §3).

Clean build (`rm -rf build && idf.py build`, target esp32c6):

- **exit 0, 7 warnings**, all in existing code: `-Wdiscarded-qualifiers` ×2 (`throwie_bme280.c:66`,
  `throwie_pir.c:31`), unused variable/function ×5. No `-Werror`.
- **The owner's warning standard** is the IDF default `-Wall`, with warnings tolerated. Proposal: new code
  adds **zero** new warnings, and the existing ones go away as their code is removed.
- **App size: `0x10cec0` of `0x110000`, so 1% free.** See §3, partition table. This is the biggest
  practical constraint.

Managed components (exact versions pinned in `dependencies.lock`; the manifest uses `*` for some):
`espressif/bme280 0.1.1`, `espressif/i2c_bus 1.4.0`, `espressif/led_strip 3.0.1~1`,
`espressif/mdns 1.8.2`, `espressif/cmake_utilities 0.5.3`. Plus IDF's `protobuf-c`.

---

## 2. Pin map, as found in code

| Function | GPIO | Where | Notes |
|---|---|---|---|
| I2C SDA | **6** | `throwie_bme280.c:11` | `I2C_NUM_0`, 100 kHz, internal pull-ups on |
| I2C SCL | **7** | `throwie_bme280.c:12` | |
| BME280 address | **0x76** | `BME280_I2C_ADDRESS_DEFAULT`, `espressif__bme280/include/bme280.h:12` | |
| PIR output | **11** | `throwie_pir.c:8` | input, pull-down, rising-edge interrupt |
| LEDs | **8** | `throwie_reset.c:12` | ⚠ **one WS2812-style addressable chain of 5 pixels** (`led_strip`, RMT, `max_leds = 5`), *not* 5 discrete GPIOs. Active-high/low doesn't apply. |
| Button | **9** | `throwie_reset.c:11` | pull-up, falling edge. GPIO9 is the C6 BOOT strapping pin. |

Unused definitions: `throwie_board_defs.h` defines `COLLECTOR_EN 19`, `DEBUG_SWITCH 8` and `LED_PIN 9`
for a "throwie v2" board. Its include is commented out (`throwie_defs.h:1`), so nothing uses them.

Oddity: `main.c:302` does `gpio_set_level(8, 0)` ("Disable RGB LED on C6 devboard") *after* `led_strip`
has taken GPIO8. The pin was never configured as a GPIO output, so the call almost certainly does nothing.

**→ Owner question Q1** (LED hardware) and **Q2** (PIR part number) in §6.

---

## 3. What exists and whether it works

| Area | What's there | State |
|---|---|---|
| **Wi-Fi station** | `wifi_sta.c`: `wifi_init_sta(tag, ssid, pass)` with SSID/password from NVS; event group; blocks until IP | Works, but **any disconnect calls `esp_restart()`** (`wifi_sta.c:36-38`). No reconnect or backoff, and the reason code isn't logged. Also sets up mDNS and injector-only MAC spoofing. |
| **Credential provisioning** | `main.c:200-261`: with no stored SSID, listens for a 96-byte ESP-NOW broadcast on channels 1–11, writes SSID and password to NVS, reboots | Works, but it's unauthenticated and **logs the password** (`main.c:220`). Being replaced by `gen_nvs.py` → `nvs.bin` (handoff §5.2). |
| **BME280** | `throwie_bme280.c`: legacy-style `i2c_bus` + Espressif's `bme280` component. `bme280_default_init` → **normal mode**, ×16 oversampling on all three, filter off, 0.5 ms standby. Own task, every 60 s → protobuf → UDP | Driver works. **Compensation is correct**: the component uses Bosch's integer formulas from datasheet §4.2.3, with `t_fine` shared, and humidity re-reads temperature first. Problems: read errors are ignored and the reading becomes `0.0` (`throwie_bme280.c:27-49`); each read waits 300 ms; `bme280_default_init` is called twice (`:108` and in the log at `:116`). **Forced mode is supported** by the component (`bme280_set_sampling(..., BME280_MODE_FORCED, ...)` + `bme280_take_forced_measurement`) but isn't used. |
| **PIR** | `throwie_pir.c`: IRAM ISR → `xQueueSendFromISR` → `PIRTask` with an IDLE/ACTIVE state machine (500 ms cool-down, re-trigger aware; this is the recent stability fix) → protobuf level 1/0 → UDP | Works. **No warm-up handling.** Relies on `gpio_install_isr_service` having already been called by `set_up_reset()` (an ordering dependency). |
| **LEDs** | `throwie_reset.c`: `led_strip` init; `set_led_red/green/blue/orange` (pixel 0 only); startup animation task across all 5 pixels; `cycle_rgb`, `identify` | Works. No per-LED state machine. |
| **Button** | `throwie_reset.c:180-226`: long press (≥5 s) → "WPS mode" flag (blue LED, 10 s); **5 short presses within 3 s → `nvs_flash_erase()` + reboot** | Works. **→ Q5**: a factory reset would also erase the HMAC secret, `seq_ceil` and `boot_id`. |
| **HTTP / TLS** | Only in `throwie_ota.c`: `esp_http_client` with `crt_bundle_attach = esp_crt_bundle_attach`, GET with `user_data` buffer + event handler | Works, for OTA. **No POST and no telemetry uplink.** Useful as a pattern reference. |
| **NVS** | `throwie_nvs.c`: one global handle on namespace `"storage"`; string read/write; int read; erase | Partly works. Bugs: `write_int_to_nvs` writes the literal key `"key"` (`:58`), and its header prototype takes no value (`throwie_nvs.h:5` vs `.c:56`). `read_string_from_nvs` mallocs on every call and is never freed, and returns `"NONE"` when the key is missing (`:92-105`). No u32 or blob. A failed commit is logged and then ignored. |
| **Time** | `sntp_recv.c`: resets the RTC to 0 at boot, starts SNTP (`pool.ntp.org`, poll mode), **blocks up to ~20 s** for the first sync, logs local time | Works. Uses the older `esp_sntp_*` API (the handoff names `esp_netif_sntp`). There's no "synced" flag the rest of the code can read. Periodic re-sync loop commented out (the SNTP poll default is 1 h anyway). |
| **Filesystem** | none | — |
| **Logging** | `ESP_LOGx` throughout, mixed tag styles (see STYLE.md) | Works. No boot banner. |
| **Partition table** | `firmware/partitions.csv`: nvs 16 K, otadata, phy, factory 1.06 M, ota_0 1.06 M, ota_1 1.06 M (ends at `0x340000`, so 768 K of the 4 MB is free) | **The app is at 99% of its partition.** No LittleFS or coredump partition. Rollback is on (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). |
| **Watchdogs** | IDF defaults: task WDT on, 5 s, checks idle; interrupt WDT on | OK, keep. 2026-12-09: task WDT now panics (`CONFIG_ESP_TASK_WDT_PANIC=y`) so a hang reboots; see FRICTION.md. |
| **Core dump** | not enabled | Needs enabling, plus a partition. |
| **Other (not relevant to this project)** | CSI capture + gain control (`main.c:40-198`), miniz compression (`throwie_compression`), unauthenticated TCP command server on :6970 (`throwie_control_forwarder`: reboot, set location, …), mDNS advert, OTA polling `ea.573.sh`, protobuf messages, UDP to an mDNS-discovered proxy (`throwie_util.c`, **reboots after 50 send failures**) | **→ Q3** (cut list). |

**Memory-safety issues found in the existing code** (all in code I propose to cut; listed so nothing is left unknown):

- `wifi_sta.c:88-99` `get_instance()`: `sprintf` of `"sensorcoex" + " " + 12 hex` = 23 chars + NUL into
  `static char mac_str[19]`. This is a **5-byte overflow on every boot**.
- `throwie_control_forwarder.c:74-81` `SET_LOCATION`: `calloc(len)` then `strncat(..., len)` leaves no room for
  the NUL (1-byte overflow). The NULL check logs but carries on, and the over-length check logs but carries on.
- `main.c:212-223`: the ESP-NOW provisioning callback runs in the Wi-Fi task and blocks for 3 s; the comment
  there calls it unsafe.

---

## 4. Missing, compared with handoff §5

- Readings model: `seq` with block-persisted `seq_ceil`, `boot_id`, `reset_reason`, `uptime_ms`, `ts`/`ts_synced`, `queue_depth`, `dropped`
- JSON encoding of the §5.4 schema (IDF's bundled `json` / cJSON is available: **a new dependency, needs approval**)
- HMAC-SHA256 signing (`mbedtls_md_hmac`; mbedTLS is already linked)
- HTTPS POST uplink with batching, the per-reading response contract, backoff + jitter, 401/400 rules
- Connection modes 0/1/2, with per-POST RTT, handshake and byte measurement
- LittleFS ring queue (`joltwallet/littlefs`: **new dependency, needs approval**) + partition
- PIR warm-up ignore, `motion_count`, "first motion after ≥2 min quiet" immediate reading, 10 s rate limit
- LED state machine for the 5 meanings in §5.6
- Wi-Fi reconnect with backoff and reason-code logging; optional b/g/n + PMF settings
- One-time `ipinfo.io` check
- NVS: namespace `tlm`, u32/u8/blob types, provisioning tool `tools/gen_nvs.py`
- Runtime config from server `cfg` (SHOULD)
- Boot banner, structured `key=value` log lines (§5.10)
- Core dump to flash
- Host-testable `telemetry` component + Unity tests + CI

---

## 5. Adaptation plan (reuse first)

| Item | Plan | What changes |
|---|---|---|
| `throwie_bme280` | **Reuse, wrap** | Keep the I2C setup, pins and the Espressif component. Switch to forced mode via the component's own `bme280_set_sampling` / `bme280_take_forced_measurement`. Check every `esp_err_t` and report failure instead of `0.0`. Drop the protobuf/UDP send and its own 60 s task; `sensor_task` calls it. |
| `throwie_pir` | **Reuse, adapt** | Keep the ISR → queue → task and the IDLE/ACTIVE machine. Replace `send_pir_update_message` with incrementing `motion_count` and asking for an immediate reading (≥2 min quiet, ≤1 per 10 s). Add warm-up ignore. Drop protobuf. |
| `throwie_reset` (LEDs + button) | **Reuse, extend** | Keep the `led_strip` init and the colour helpers. Add `led_task` driven by an event group, with LED1–5 = pixels 0–4. Startup animation: keep, until Wi-Fi is up. Button: Q5. |
| `wifi_sta` | **Reuse, fix** | Keep the init sequence. Replace disconnect→reboot with reconnect + backoff + reason log. Remove CSI MAC spoofing, the injector branches, mDNS and the fake SSID/password log lines. Keep the station up permanently. |
| `throwie_nvs` | **Reuse, fix** | Keep the init and the single-handle pattern. Fix `write_int_to_nvs`. Add u32/u8/blob. Return `esp_err_t` from commit so `seq_ceil` writes are checked. Strings read into caller buffers (no leak). Namespace `tlm`. |
| `sntp_recv` | **Reuse, adapt** | Keep the structure. Expose `ts_synced`, log the clock step on sync, and don't block boot indefinitely (it already caps at ~20 s). Switching to `esp_netif_sntp` is optional; keep `esp_sntp` unless it gets in the way. |
| `throwie_util` | **Reuse partly** | Keep `get_app_version`, `get_mac`, `xx_time_get_time` (returns **µs**, despite the name). Drop the UDP/mDNS helpers. |
| `throwie_ota` | **Cut** (handoff §12 cuts OTA) | Its `esp_http_client` + cert-bundle code is the reference for `uplink`. |
| `throwie_control_forwarder`, `throwie_compression`, `proto`, CSI, ESP-NOW provisioning, mDNS | **Cut** (Q3) | Removing them frees flash and removes an unauthenticated control port and two overflows. |
| **new** `telemetry` | **New, pure C** | Reading struct, seq/ceil math, JSON build, HMAC, response parse. Host-testable. |
| **new** `store` | **New** | LittleFS ring. |
| **new** `uplink` | **New** | POST, modes, backoff, measurements. |
| `partitions.csv` | **Change** | Drop `otadata`/`ota_0`/`ota_1` (OTA is cut). Proposed: nvs 24 K, phy 4 K, factory ≈1.9 M, coredump 64 K, littlefs 1 M (≈2000 readings × ~300 B ≈ 600 K + headroom). Turn rollback off. |
| `sdkconfig.defaults` | **Change** | Remove `CONFIG_ESP_WIFI_CSI_ENABLED` and the OTA URL. Add coredump-to-flash, `LWIP_STATS` (for byte counts), and later TLS session tickets. |

Layout: following §2a ("if the owner's codebase organizes things differently, follow theirs"), components
stay in `_components/` at the repo root, and the project stays in `firmware/`. **→ Q7.**

PIR: **Panasonic EKMB1307113K** (EKMB low-current PaPIRs, LCSC C17450114). The EKMB family datasheet gives
a *circuit stability time* of about 25 s (typ.) for the 2 µA type. No part-specific figure was found, so the
firmware ignores triggers for **30 s** after power-on. Verify on the bench by logging the raw PIR level from
boot; tighten it if the output settles sooner.

---

## 6. Questions for the owner (batched)

**Hardware / scope**
- **Q1. LEDs.** The code drives **one 5-pixel WS2812 chain on GPIO8**, not 5 separate GPIOs. Is that the
  real hardware (onboard pixel + 4 more, or a 5-pixel strip)? Proposal: LED1–LED5 (§5.6) = pixels 0–4, each
  with its own colour (e.g. heartbeat dim white, Wi-Fi blue, uplink green, alert red, error orange).
- **Q2. PIR part number** (for warm-up time; 30 s assumed until then).
- **Q3. Cut list.** Remove CSI, ESP-NOW provisioning, the TCP control server, OTA, mDNS, protobuf, compression
  and the UDP proxy path from this repo? (They all stay in throwie.)
- **Q4. Repartition** as in §5 (drops the OTA slots). This is needed anyway: the app is at 99%.
- **Q6. New dependencies:** `joltwallet/littlefs` (handoff choice) and IDF's bundled cJSON (`json` component)
  for building the request and parsing the response. The alternative to cJSON is a hand-rolled `snprintf`
  builder plus a tiny parser for our fixed response shape, which avoids a dependency but adds code to
  defend. Recommendation: cJSON. It's part of IDF, so it isn't really a new third party, and it's host-buildable.

**Serious-error conflicts (§2a.4).** For each: what the existing style does → failure → recommendation.

- **Q5. Factory-reset button wipes all NVS.** → After 5 quick presses the device loses its HMAC secret
  (every POST then gets 401) and `seq_ceil`/`boot_id` (`seq` restarts at 0, so the backend treats new
  readings as duplicates or late ones). Options:
  - (a) Remove the multi-press reset.
  - (b) Keep it, but erase only Wi-Fi creds and keep `tlm` keys.
  - (c) Keep it as is and document "re-flash `nvs.bin` and reset the backend device record".

  **Recommend (a)**: the button is on the BOOT pin and is easy to press by accident in a demo.
- **S1. Wi-Fi disconnect → `esp_restart()`.** → The handoff gate (airplane mode, hotspot off/on) requires
  no reboot; every iPhone hotspot blip would reboot the board and bump `boot_id`. **Fix** (required):
  reconnect with backoff, in the same event-handler structure.
- **S2. Sensor read errors become `0.0`.** → In a cold room, a disconnected sensor reports 0 °C as if it
  were real (fabricated data, possibly false alerts). **Fix**: check `esp_err_t`, skip that reading, LED5
  pattern, log once.
- **S3. NVS helpers.** `"NONE"` sentinel + leak + `write_int` bug + unchecked commit. → A `seq_ceil` commit
  failure would go unnoticed, and the next boot would reuse `seq` values (backend drops them as duplicates
  = data loss). **Fix**: return `esp_err_t` from the helpers we use; caller-supplied buffers.
- **S4. Cross-task flags as plain `int` globals** (`IS_READY`, `IS_CHECKING` busy-wait). → New shared
  state (queue depth, alert, error bits, config) would be read and written from several tasks
  unsynchronised. **Proposal**: an event group for LED/state bits (the owner already uses one in
  `wifi_sta.c`), a queue for PIR → sensor, a mutex around the store. Existing patterns, no new ones.
- **S5. Secrets in logs.** Password logged (`main.c:220`); `write_string_to_nvs` logs the value on error
  (`throwie_nvs.c:86`). → The new `secret`/`wifi_pass` keys could end up on serial. **Fix**: never log
  values of secret keys. The offending code goes with the cut.

- **Q7. Layout and naming.**
  - Keep `_components/` at the root (your layout) rather than `firmware/components/` (handoff)?
  - Should new components follow your `throwie_` prefix (`throwie_telemetry`, `throwie_store`,
    `throwie_uplink`), or should this project drop the prefix (`telemetry`, `store`, `uplink`) and rename
    the reused ones?

  Recommendation: keep `_components/` and the `throwie_` prefix for reused components, and use plain names
  for the new ones as the handoff does. If you'd rather it be consistent, say which way.

---

## 7. Owner answers (2026-12-08)

- Q1: yes, a 5-pixel chain. LED1–LED5 = pixels 0–4.
- Q2: EKMB1307113K (see §5).
- Q3: cut. Done in `6e3a3da`.
- Q4: repartition. Done in `e16f5d2`: nvs 16K (unchanged), phy 4K, factory 1920K, coredump 64K,
  littlefs 1M. NVS kept at its old offset and size so stored credentials survive.
- Q5: keep a button reset as **BOOT held 10 s while running**, with an orange countdown blink from 3 s and
  then solid red, after which it clears the reading queue and restarts. It never touches identity, secret,
  wifi creds, `boot_id` or `seq_ceil`. A full reset is a laptop reflash. The 5-press NVS wipe, the
  long-press "WPS" mode and `wipe_nvs()` are removed. RST is the chip-enable line and can't be seen by the
  firmware, and BOOT held through a reset enters ROM download mode, so both gestures happen at runtime only.
- Q6: approved: `joltwallet/littlefs` (pinned) and IDF's bundled `json` (cJSON). Both get added in M1
  with the code that uses them.
- Log format `"Sentence. key=value ..."` for parsed lines: approved.
- Q7: `_components/` stays; new components use plain names.
- Naming (follow-up): all `throwie`/`sensorcoex` names → `telemnyx` in the code. The startup pattern
  uses Telnyx green `#00E3AA` on black.
- S1–S5: approved and done (`7e920d7`, `de6ab3c`, `244aeff`, `ead6f34`). See STYLE.md "Approved deviations".
- Provisioning (follow-up): `firmware/tools/gen_nvs.py` builds `nvs.bin` from `.env` and can flash just the
  nvs partition. The NVS namespace moved `storage` → `tlm`, and the keys `ssid`/`password` → `wifi_ssid`/`wifi_pass`
  (handoff §5.2), so credentials stored by throwie are no longer read.

---

## 8. Open TODOs

- **BME280 board temperature offset** (`telemnyx_bme280.c`, TODO near the top). The sensor sits on a board
  with the C6 radio and regulator, so it reads warmer than the air around it. Measure the offset against a
  reference thermometer:
  - **Setup:** reference probe next to the sensor in still air, not touching the PCB. Wait 30+ min after boot
    with Wi-Fi reporting at the normal interval, because the offset depends on radio duty cycle.
  - **Points:** room temperature, a fridge (~4 °C) and a freezer (~−18 °C), since the offset may change with
    ambient temperature. Log both readings for ~15 min at each point.
  - **No reference available (owner has none, 2026-12-08):** estimate self-heating alone. Leave the board
    unpowered for an hour, power it up, note the first reading, then note where it settles after 30+ min of
    normal reporting. The rise is roughly the self-heating offset. It's uncalibrated, and the first reading is
    already slightly warm because the sensor starts after Wi-Fi and SNTP.
  - **Then:** decide where the correction lives (firmware constant vs per-device value in the backend), and
    correct RH too: the BME280 reports RH at its own warmer temperature, so RH reads low when temperature
    reads high.
- Partition follow-up (M1 step 2, flagged to the owner): added `nvs_state` (16K at 0x300000) for
  device-written state (`boot_id`, `seq_ceil`, later runtime cfg). Flashing `nvs.bin` replaces the whole `nvs`
  partition, so with one partition, re-provisioning would reset `seq` to 0 and the backend would drop new
  readings as duplicates or too old. Revert by removing one line from `partitions.csv`.
- PIR warm-up (owner decision, 2026-12-09): **no warm-up ignore.** It was built (30 s) and removed because it's
  too long for the device. This departs from handoff 5.1 and firmware gate check 7 ("triggers during warm-up
  are ignored"). The 21 triggers seen during the 30 s window on the board were real motion (the owner was
  next to the lens), not settling noise, so there's no evidence yet that this EKMB needs a warm-up at all.

