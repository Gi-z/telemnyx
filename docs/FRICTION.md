# FRICTION

Everything that didn't work the first time, with the evidence. Newest first within each part.

## Telnyx Edge Compute

| What | Expected | What happened | Evidence / fix |
|---|---|---|---|
| KV key names | The handoff's `device:{id}`, `config:alerts` | `400`, `"Invalid key format. Allowed characters: a-z A-Z 0-9 - _ / = ."` (code 10015). The KV docs show `/` in keys but don't list the allowed characters. | Keys use `/`: `device/{id}`, `config/alerts`, `config/device/{id}`, `sim/{id}`. 2026-12-09 |
| Python backend | Owner preferred Python for the backend | Stateful Actors are TypeScript classes only, with no REST fallback; the KV, actor and Telnyx API `env` bindings are TypeScript-only too ([Bindings](https://developers.telnyx.com/docs/edge-compute/runtime/bindings.md), "Bindings from other languages"). | Backend in TypeScript; simulator, benchmark and tools in Python. ARCHITECTURE.md decision 1. 2026-12-09 |
| Shared actor scaffolding | A flag for a reference-only function | None exists. Scaffold with `--actor`, delete the class, keep the `type` (as the Shared Actors doc says). | `backend/telemnyx-query`. 2026-12-09 |
| `@telnyx/opencode` install command | The README's install line works | The npm README for v0.1.6 says `opencode plugin @telnyx/opencode`, which is missing the `add` subcommand. The working command is `opencode plugin add @telnyx/opencode`. | Owner, 2026-12-09, with a screenshot of the npm page. |
| `@telnyx/opencode` on OpenCode v2 | The latest plugin works with the installed OpenCode | The plugin (v0.1.6, published 2026-12-07) doesn't load on OpenCode v2 (installed: v2.5.1), so Telnyx-hosted models weren't available in OpenCode. Its default allowlist also names two models the API no longer offers (`zai-org/GLM-5.1-FP8`, `MiniMaxAI/MiniMax-M2.7`), and newer ones (`Qwen/Qwen3.8-27B`, `zai-org/GLM-5.3`, `moonshotai/Kimi-K3`) have to be added by hand. | Owner ported it to v2 on 2026-12-09, using one of OpenCode's free models: `tools/opencode-telnyx/`. The simulator was then built on `Qwen/Qwen3.8-27B` through it. During the port the agent printed the API key once in tool output (sent to that model, kept in OpenCode's local log); the key was rotated the same evening. |
| `telnyx-edge ship` hang | About 40 s, like the previous deploys | 2026-12-09 01:36Z: the CLI sat at "Monitoring deployment status" for 10 min. `telnyx-edge deployments telemnyx-ingest` still shows the revision as `deploying`, but its code was serving (the board's TLS errors stopped). A second ship got `409 Function Busy`. | Killed the CLI; the new code was live anyway. Check with `telnyx-edge deployments <func>` and `/healthz`. |
| Responses are chunked | — | `Response.json()` goes out with `Transfer-Encoding: chunked`. esp_http_client then reads past the body for the last chunk: `mbedtls_ssl_fetch_input error=28928` (-0x7100) twice per POST (`backend-first.log`), although the POST succeeded. | Ingest sets `Content-Length` itself. The errors stopped. |
| Typing a reference-only actor binding | `telnyx-edge types` types it | It types the binding as a bare `ActorNamespace` and says to hand-roll the stub. | `DeviceStub` in `telemnyx-query/src/index.ts`, kept in step with `device.ts` by hand. 2026-12-09 |
| SIM data limit | `data_limit` on the SIM | `null` when the limit is set on the SIM group (ours: 200 MB on Default), so `sim_health.used_pct` is null. | Open: read the group's limit too. 2026-12-09 |
| CLI login lifetime | — | `telnyx-edge auth login` (OAuth) expires after about an hour; deploys after that need a new login. | `auth status`: `Expires: 2026-12-09 18:37:16 MST`. |

## Firmware (ESP-IDF 5.4.2, ESP32-C6, iPhone hotspot)

| What | What happened | Evidence / fix |
|---|---|---|
| `esp_http_client_flush_response` on a kept connection | Leaves a stale `raw_len`; the next request on the connection asserts in `http_on_body` (soak crash 2). | `docs/FIRMWARE-GATE.md` soak attempt 2; `drain_response()` in `uplink.c`. |
| `xTaskGetHandle` with a long name | Asserts when the name is over 15 characters ("WiFiReconnectTask"): a boot crash from the Health line. | Renamed `WiFiRetryTask`; `stack_free()` checks the length. Commit `ace473c`. |
| BME280 forced mode right after `bme280_default_init()` | Every forced read failed: the driver leaves the sensor in normal mode at ×16, and a mode change waits for the running conversion (up to 113 ms). Also, `bme280_getctrl_meas()` shifts `osrs_p` by 3, not 2. | 150 ms wait in `init_bme280()`. Commit `f2f5877`. |
| `i2c_bus_create` logs an error on every boot | `i2c.master` logs `E` when asked for an existing bus (there never is one). Logged by both i2c_bus 1.4.0 and 1.5.2. | Log hidden around the call. `docs/EVIDENCE.md`. |
| Joining the iPhone hotspot | Reason 201 (no AP found) until the SSID matched exactly: iPhone names use a curly apostrophe (’). Rejoining is quicker with the Personal Hotspot screen open. | README reason-code table; `.env.example`. |
| Interrupt-watchdog reset after the board was moved (open) | fw `c415611`, 2026-12-09: `rst:0x8 (TG1_WDT_HPSYS)` at 518 s with no panic output, during a soak with DEV mode. On the next boot the Wi-Fi task hung in `hal_mac_deinit` (task watchdog printing every 5 s, no recovery) until a cold power cycle. The owner had just moved the board; a wiggle test didn't reproduce it. PIR activity isn't the trigger (the clean 2 h soak had a similar rate). Same signature as soak attempt 1. | `new-soak.log`. Watching for a repeat. `CONFIG_ESP_TASK_WDT_PANIC=y` (sdkconfig.defaults): a hang like this now panics and reboots after 5 s, the banner shows `reset_reason=task_watchdog` and the core dump is kept. A software reboot may not clear the radio the way a power cycle did; if it loops, that is visible in the boot log. |
| SensorTask stack | 4 KB likely overflowed in LittleFS metadata compaction (soak crash 1, no core dump). | Raised to 8 KB; `Health.` line logs every task's margin. |
