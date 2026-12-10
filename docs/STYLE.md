# STYLE — how the owner's firmware is written

Derived from the imported throwie code (`firmware/main/main.c`, `_components/*`). New code follows this.
Where the existing code is inconsistent, the **majority pattern in the owner's own code** wins.
Code clearly pasted from ESP-IDF examples (`sntp_recv.c`, parts of `wifi_sta.c`, `throwie_ota.c` event
handlers, the TCP server) is noted but doesn't set the rule.

`.clang-format` is in the repo root (LLVM base, 4 spaces, 99 columns). The code isn't strictly formatted with
it, but it matches most of it. New files are formatted with it.

> **Naming:** the throwie components were renamed `throwie_*` → `telemnyx_*` after import (owner's request,
> 2026-12-08), and `sensorcoex` → `telemnyx`. The examples below use the new names. `file:line` references
> point at the import commit `2b8dbe1`, where the files still had their throwie names. Components that were
> cut (`throwie_ota`, `throwie_control_forwarder`) keep their original names.

---

## 1. Naming

| Thing | Convention | Example |
|---|---|---|
| Functions | `snake_case`, verb first, plain English. Rarely a module prefix | `set_up_pir()`, `init_bme280()`, `read_temperature()`, `write_string_to_nvs()` (`telemnyx_nvs.h:7`), `play_startup_pattern()` |
| "Set up" | `set_up_x` for starting a subsystem (with its task); `init_x` for initialising hardware or buffers | `set_up_reset()`, `set_up_proxy_socket()`, `init_bme280()`, `init_compression_buffers()` |
| Task functions | named for what they do, not `_task` | `check_pir_state`, `update_bme280_reading`, `check_reset_state` |
| FreeRTOS task names | `PascalCase` + `Task` | `"PIRTask"`, `"BME280Task"`, `"ResetTask"`, `"StartupPatternTask"` |
| Task handles | `PascalCase` + `TaskHandle` | `BME280TaskHandle`, `PIRTaskHandle`, `StartupPatternTaskHandle` |
| Queues | `camelCase` + `Queue` | `pirInterruptQueue` (`telemnyx_pir.c:18`), `interruptQueue` |
| Mutable global flags/state | `UPPER_SNAKE` | `IS_READY`, `IS_BME_CONNECTED`, `PIR_STATE`, `RESET_STATE`, `MSG_BATCH_SIZE` |
| Locals | `snake_case` (some `camelCase` in ISR code: `pinNumber`) | `press_count`, `first_press_time`, `held_time` |
| Macros / constants | `UPPER_SNAKE`, grouped by subsystem prefix, units in a comment or suffix | `#define PIR_PIN GPIO_NUM_11`, `#define BME280_UPDATE_INTERVAL 60000 // 1 min in ms`, `RESET_LONGPRESS_TIME` |
| Types | `snake_case_t` | `mdns_service_info_t` (`telemnyx_util.h:7`), `type_str_pair_t` |
| Enums | anonymous `enum { UPPER, ... }` for codes and states | `enum { REBOOT = 0x1, ... }` (`throwie_control_forwarder.c:23`), `enum { STATE_IDLE, STATE_ACTIVE }` (`telemnyx_pir.c:54`) |
| Files / components | `telemnyx_<area>/telemnyx_<area>.{c,h}` | `_components/telemnyx_pir/telemnyx_pir.c` |
| Log tags | one per file: `const char *<AREA>_TAG = "telemnyx_<area>";` (prefixed so the non-static globals don't clash) | `const char *PIR_TAG = "telemnyx_pir";`, `BME_TAG`, `RESET_TAG`, `UTIL_TAG`; `main.c` uses `static const char *TAG = "telemnyx";` |

---

## 2. Formatting

- 4 spaces, no tabs (`telemnyx_pir.c:35-40` has stray tabs; that's an accident, not the rule).
- Braces attached (K&R) for functions and blocks: `void set_up_pir() {`. Allman braces appear only in
  example-derived code (`check_reset_state`, `sntp_recv.c`).
- Always braces, even for one-line bodies (`InsertBraces: true`).
- Line limit 99. Long calls: one argument per line, closing paren on its own line:
  ```c
  ESP_LOGI(
      BME_TAG,
      "Sending BME280Reading with temperature: %f, humidity: %f, pressure: %f",
      temperature,
      humidity,
      pressure
  );
  ```
  (`telemnyx_bme280.c:52-58`; same in `xTaskCreatePinnedToCore` calls, `telemnyx_bme280.c:121-123`.)
- Casts have a space: `(int) args`, `(void *) PIR_PIN`, `(uint8_t *) malloc(...)`.
- Pointer star on the name: `const char *key`, `uint8_t *mac_addr`.
- Designated initialisers for config structs, trailing member on its own line:
  ```c
  gpio_config_t pir_config = {
      .pin_bit_mask = (1ULL << PIR_PIN),
      .mode = GPIO_MODE_INPUT,
      .pull_down_en = true,
      .intr_type = GPIO_INTR_POSEDGE
  };
  ```
  (`telemnyx_pir.c:108-113`)
- One blank line between logical steps inside a function; no blank-line padding at the start of blocks.
- Includes: system and IDF headers first, then the project's own `telemnyx_*` headers. Order is mostly, not
  strictly, alphabetical. Quotes are sometimes used for libc (`"string.h"`). New code: `<libc>` → IDF/FreeRTOS
  → `telemnyx_*` / own headers, alphabetical within each group.

---

## 3. Files, modules, headers

- One component per subsystem under `_components/`, each `CMakeLists.txt` the same three lines:
  ```cmake
  idf_component_register(SRCS "telemnyx_pir.c"
                         REQUIRES "telemnyx_util" "driver" "proto"
                         INCLUDE_DIRS ".")
  ```
- Header = the component's public function list, nothing else. Usually **no include guard** and empty
  parameter lists:
  ```c
  void init_bme280();

  float read_temperature();
  ```
  (`telemnyx_bme280.h`). A few headers have `#pragma once` + `extern "C"` copied from examples.
  New headers: `#pragma once` (harmless, prevents double-include), same terse function list.
- Shared state goes out as `extern` in the header: `extern int IS_READY;` (`throwie_control_forwarder.h:10`).
- `static` is rare. Most file-level variables and helpers are non-static globals; `static` is used for
  handles that really are private (`static led_strip_handle_t led_strip;`, `static EventGroupHandle_t
  s_wifi_event_group;`) and for the ISR (`static void IRAM_ATTR gpio_interrupt_handler`).
- Each component owns its hardware constants at the top of its `.c` (`#define PIR_PIN`, I2C pins in
  `telemnyx_bme280.c`), not in a shared board header.

---

## 4. Error handling

The owner's pattern, in order of frequency:

1. **Setup calls: `ESP_ERROR_CHECK`** (abort on failure):
   `ESP_ERROR_CHECK(esp_wifi_init(&cfg));` (`wifi_sta.c:189`),
   `ESP_ERROR_CHECK(led_strip_new_rmt_device(...))` (`telemnyx_reset.c:257`).
2. **Runtime calls: check, log with `ESP_LOGE`, carry on.** No propagation to the caller:
   ```c
   esp_err_t err = nvs_commit(my_handle);
   if (err != ESP_OK) {
       ESP_LOGE(TAG, "Failed to commit NVS changes!");
   }
   ```
   (`telemnyx_nvs.c:46-49`). Sometimes with the name: `esp_err_to_name(err)` (`telemnyx_nvs.c:78`).
3. **Sentinel return values** instead of error codes: `"NONE"` for a missing string, `-1` for a missing
   int, `0.0` for a failed sensor read, zeroed struct for a failed mDNS lookup.
4. **Early `return`** after logging, for optional hardware: `if (result != 0) { // no bme connected
   return; }` (`telemnyx_bme280.c:109-112`).
5. **`esp_restart()` as recovery** for hard states (Wi-Fi drop, 50 UDP failures, config change).

Not used: `ESP_RETURN_ON_ERROR`, `ESP_GOTO_ON_ERROR`, `goto cleanup`.

**For new code:** keep 1, 2 and 4. Where a caller must react (store, NVS writes of `seq_ceil`, uplink,
sensor reads), return `esp_err_t` and check it at the call site, written in style 2: `if (err != ESP_OK)
{ ESP_LOGE(...); ...; }`. That is the minimum change from the owner's pattern. 3 and 5 are the
serious-error cases in INVENTORY §6 (S1–S3) and aren't used in new code.

---

## 5. Logging

- `ESP_LOGI` for nearly everything, `ESP_LOGW` for "not found" or soft problems, `ESP_LOGE` for failures.
  `ESP_LOGD` only in copied event handlers.
- Messages are **sentence-case, often end with a full stop**, and say what's happening:
  `"Setting up PIRTask."`, `"Waiting for credentials over ESP-NOW."`, `"Resetting compression buffers."`,
  `"Long press detected: %lld us"`.
- Values are written as `name: value` inside the sentence:
  `"Sending BME280Reading with temperature: %f, humidity: %f, pressure: %f"`, `"Short press %d/5"`.
- Errors say what failed and include `errno` or the error name: `"Unable to create socket: errno %d"`,
  `"Error (%s) reading int for key: %s"`.

**For the benchmark/gate lines (§5.10)**: keep the owner's sentence form and put the machine-parsed
part in `key=value` pairs after it, e.g.
`ESP_LOGI(UPLINK_TAG, "POST done. seq=48200-48211 mode=1 hs=n rtt_ms=412 status=200 tx=1830 rx=210");`
Confirmed by the owner (2026-12-08).

---

## 6. Tasks, queues, events

- Created with `xTaskCreatePinnedToCore(fn, "NameTask", stack, NULL, prio, &Handle, 0)`, **always core 0**.
  The C6 is single-core, so pinning is harmless; kept for consistency.
  Stacks are 2048–8192; priority 1 for background, 5 for workers.
- Task body: `void fn(void *params)` (some have no params), `while (true) { ... vTaskDelay(ms /
  portTICK_PERIOD_MS); }`, then `vTaskDelete(...)` after the loop (`telemnyx_bme280.c:82-94`).
- Delays written as `ms / portTICK_PERIOD_MS`; `pdMS_TO_TICKS` appears once. New code: `ms /
  portTICK_PERIOD_MS`.
- **ISR → queue → task** for GPIO: an `IRAM_ATTR` handler does only `xQueueSendFromISR`, and the task does the
  work (`telemnyx_pir.c:45-48`, `telemnyx_reset.c:35-39`). The pin number is passed as the `void *` arg.
- **Event group** for waiting on Wi-Fi (`wifi_sta.c:19`, `WIFI_CONNECTED_BIT BIT0`).
- Cross-task signalling is otherwise done with **plain global int flags**, polled (`IS_READY`,
  `IS_CHECKING`; `setup_ota` busy-waits on one at `throwie_ota.c:248`). New code uses the event-group and queue
  patterns above instead (S4).
- Small state machines are a local `enum` + `int state` in the task (`telemnyx_pir.c:54-58`).

---

## 7. Config and constants

- **`#define` at the top of the `.c`** for pins, intervals, sizes, with the unit in a comment:
  `#define RESET_BUTTON_TIMELIMIT 3000000 // 3 seconds in ns?`.
- Runtime/device config lives in **NVS** (`ssid`, `password`, `location`), read at boot with the
  `telemnyx_nvs` helpers.
- Kconfig is barely used (`Kconfig.projbuild` is mostly an IDF OTA example menu). `main.c` uses `#define
  CONFIG_...` to fake Kconfig names.
- `const` locals for tuning numbers inside a function (`telemnyx_reset.c:61-70`).

New code: `#define` per component for constants; NVS for per-device values and secrets (handoff §5.2);
Kconfig only for the dev-only "2xx = accepted" switch (§5.9a), so it shows up in `menuconfig` and in
`sdkconfig.defaults`.

---

## 8. Comments and abstraction

- Short `//` comments, mostly lowercase, saying *why* or what the next block does:
  `// wait for bme280 to start up`, `// restart because that's easier than refactoring mdns code`.
  Numbered step comments in the newer PIR code (`// 1. First, check if motion is *still* happening`).
- `TODO:` notes are common (`// TODO: Reduce stack size once log state can be removed.`).
- Commented-out old code is often left in place. New code: don't add commented-out code.
- Doxygen only where copied from IDF.
- **Little abstraction**: no function pointers or callbacks of their own, no generic containers, no
  opaque handles of their own. A module is a `.c` with globals and plain functions. One `typedef struct`
  per real need.

---

## 9. Python (simulator, benchmark, tools)

From the owner's public repo [CSIKit](https://github.com/Gi-z/CSIKit) (owner's pointer, 2026-12-09), the
`CSIKit/` package at the default branch.

- **Naming:** PascalCase classes (`CSIData`, `IWLBeamformReader`), snake_case functions and variables
  (`get_reader`, `read_file`, `push_frame`, `expected_frames`), UPPER_SNAKE module constants
  (`READERS`, `VALID_BEAMFORMING_MEASUREMENT`, `SIZE_STRUCT`). Module files are lowercase
  (`reader_selector.py`, `csidata.py`).
- **Type hints** on parameters and return values: `def get_reader(path: str) -> Reader:`,
  `def push_frame(self, frame: CSIFrame, timestamp: float):`.
- **Double quotes** for strings.
- **f-strings** for formatting. CSIKit uses `"...".format()`; the owner prefers f-strings now
  (owner decision 2026-12-09).
- **CLIs:** `argparse` in a `main()`, called under `if __name__ == "__main__":` (`CSIKit/__main__.py`).
  Help strings on every argument, defaults spelled out in the help text ("(Default: amplitude)").
- **Docstrings:** triple-quoted, describing what the function does, with a "Parameters:" list where it
  helps (`print_length_error` in `util/errors.py`).
- **Comments:** short, saying why (`# Quick heuristic for Linux 802.11n CSI Tool files`).
- **Little abstraction:** plain classes with plain methods, a module-level list for dispatch
  (`READERS`), no metaclasses or decorators beyond `@staticmethod`.
- **Packaging:** declare dependencies with pinned versions (handoff: pinned deps, ruff-clean).
- **Not carried over:** `open(path).read()` without `with` (new code uses `with open(...)`), and
  `raise Exception(...)`. New code raises or exits with a specific message (`sys.exit("usage: ...")`).

## 10. TypeScript (Edge Compute backend)

The owner has no TypeScript to match. Per the handoff (2a.2), the C and Python conventions carry over,
and the code stays plain: no frameworks, decorators, clever generics or meta-programming.

- **Naming:** snake_case for our own functions and variables, as in both the C and the Python
  (`verify_signature`, `apply_reading`, `highest_seq`). PascalCase for classes and types (`Device`,
  `Reading`). UPPER_SNAKE for constants (`MAX_BATCH`, `SEEN_WINDOW`). Platform APIs keep their own
  camelCase names (`idFromName`, `setAlarm`).
- **Errors:** check and handle explicitly at each step, as the C does at runtime. A bad request gets a
  status code and a log line; it never throws out of the handler.
- **Logging:** one JSON object per line (handoff 6.5), with an `evt` field naming the event.
- **Formatting:** 4 spaces, double quotes, semicolons, 99 columns, like the C.
- Pure logic (seq handling, alerts) lives in plain functions in `logic.ts` so it can be unit tested
  without the platform.

---

## Approved deviations

Every place the code departs from this style for a serious-error reason. Each one also carries a
`// STYLE-DEVIATION: <reason>` comment in the code.

| File | Line | Reason | Approved |
|---|---|---|---|
| `_components/wifi_sta/wifi_sta.c` | 33 | S1: reconnect with backoff (`WiFiRetryTask`) instead of `esp_restart()` on disconnect | 2026-12-08 |
| `_components/telemnyx_bme280/telemnyx_bme280.c` | 22 | S2: reads return `esp_err_t`; a failed read is skipped instead of reported as `0.0` | 2026-12-08 |
| `_components/telemnyx_nvs/telemnyx_nvs.c` | 27 | S3: helpers return `esp_err_t`, read into caller buffers (no `"NONE"` sentinel, no leak) | 2026-12-08 |
| `_components/telemnyx_nvs/telemnyx_nvs.c` | 50 | S5: NVS errors log the key, never the value | 2026-12-08 |
| `_components/telemnyx_reset/telemnyx_reset.c` | 31 | S4: startup pattern stop/done via event group, so two tasks never drive the LED strip at once | 2026-12-08 |
