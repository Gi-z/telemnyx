# DEMO: Friday 11:00 America/Denver

Format: live demo (8–10 min), then walkthrough and decision review (7–10 min), then Q&A (5 min).

```sh
Q=https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com
```

## Before (by 10:30)

1. **Laptop:** awake (`caffeinate -d`), on its own Wi-Fi, **not** the iPhone hotspot. The canary has to stay up when the SIM goes off.
2. **Canary:** running for at least 5 minutes:
   ```sh
   caffeinate -i python3 -u simulator/sim.py canary --device sim-canary --interval 60
   curl -s $Q/devices/sim-canary | jq '.device_health | {status, readings_per_min, last_seen_s}'   # ok, ~1
   ```
3. **Board:** on, hotspot joined, LED2 solid, LED1 blinking. In its own terminal: `cd firmware && idf.py -p /dev/cu.usbmodem2101 monitor --no-reset | tee demo.log`. `--no-reset` attaches without restarting the board (it needs `-p`); plain `idf.py monitor` restarts it.
4. **Config:**
   - `config/alerts` has `temp_high_c` 33, so a pinch takes the sensor past it.
   - For a quicker watchdog in step 5: `python3 backend/tools/provision.py alerts --silent-after 90`. Put it back to 180 after the demo.
5. **Simulator devices:** `sim-a`..`sim-d` (one per connection mode) and `sim-canary`, running; see `simulator/RUNBOOK.md`.
6. **SIM:** `python3 tools/sim_state.py status` → `status=enabled`.
7. **Device line** (Telnyx AI Assistant, `tools/assistant.py`): the number is in your phone's contacts, not in the repo.
   - `python3 tools/assistant.py chat "Is esp32c6-01 ok?"` gives a current answer.
   - Phone off silent, speakerphone works, and one test call done. Expect a pause of about 3–6 s per lookup; talk over it ("it's asking the query API now"). The fleet is 7 devices (both boards, `sim-canary`, `sim-a`..`sim-d`), and every device it looks up adds a few seconds to the trends question: if it runs long in rehearsal, use the two-turn version below.
8. **Windows open:**
   - (a) Dashboard: open `tools/dashboard/index.html` in Safari (`open -a Safari tools/dashboard/index.html`). It refreshes every 10 s; the Device picker switches between the boards and the canary.
   - (b) `telnyx-edge logs telemnyx-ingest --tail`
   - (c) serial monitor
   - (d) a shell

## Live demo (8–10 min)

| # | Do | Show | About |
|---|---|---|---|
| 1 | Nothing | Board readings arriving every 60 s: the serial `POST done … status=200` and `Batch result. accepted=1`, the ingest log line, `/metrics` at about 1/min, and `sim_health` (`enabled`, MB used of 512) | 1 min |
| 2 | Pinch or warm the BME280 for 3 readings (about 3 min; talk through the schema meanwhile) | Before: `curl -s $Q/devices/esp32c6-01 \| jq .device_health.alert`. Then: log `alert_transition … temp_c > 33 for 3 readings`, **LED4 turns red from the server's reply**, and `alert.active: true` with `since` after | 3 min, overlaps |
| 3 | Wave at the PIR | Serial `PIR motion … immediate=y`, an immediate reading (`trigger=motion`), `motion_count` up | 30 s |
| 4 | iPhone airplane mode for about 90 s, then off | LED2 blinks and LED3 goes solid (queue growing, `queue_depth` up in serial). After reconnect, one burst POST (`count=2+`), `Batch result. accepted=N`, lag p95 jumps, nothing lost (`gaps` stays 0) | 2.5 min |
| 5 | `python3 tools/sim_state.py disable` | The board goes quiet: LED2 solid (Wi-Fi up) but LED5 slow-blinks (no data). After `silent_after_s`, the log shows `watchdog … class: sim_problem`, and `/devices/esp32c6-01` is `silent`/`sim_problem` with `sim_health.status: disabled`, while **`sim-canary` stays `ok`**. So ingest is fine and the SIM is the problem. Leave the SIM off for 5b | 3 min |
| 5b | While the board is `silent`, call the device line on speakerphone: "How's the fleet? And what are the most recent trends across the devices?" | It calls `get_fleet`, then `get_device` for each device it wants history for (3 lookups in tests), so expect **about 10–15 s of silence**: talk over it. It should say board one is silent because of the SIM (`sim_problem`), the canary is fine, and give each device's temperature trend. Then re-enable the SIM: `python3 tools/sim_state.py enable`. **Check the iPhone's APNs:** on 12-11, re-enabling wiped all of them and greyed out Personal Hotspot. Settings → Cellular → Cellular Data Network: `data00.telnyx` in Cellular Data, LTE Setup and Personal Hotspot; then airplane mode on and off. The boards flush their queues when the hotspot is back | 1.5 min |
| 6 | `python3 backend/tools/provision.py alerts --temp-high 30` | The next board reading flips the alert with no redeploy (KV config). Put it back to 33 | 1 min |

**If the pause is too long in rehearsal:** ask in two turns: "How's the fleet?" (one lookup, about 4 s), then "Any trends on board one?" (one more).

**If the call fails:** `python3 tools/assistant.py chat "Why isn't board one reporting?"` on screen gives the same answer by text.

**Fallback if steps 4 or 5 run long:** `python3 simulator/sim.py run --device sim-a --mode reorder --assert` (stop sim-a's canary first; RUNBOOK) shows duplicates, out-of-order and gaps handled, with PASS lines.

## Walkthrough (7–10 min)

1. **Device and use case:** a cold-room monitor. ESP32-C6, BME280, PIR, 5 status LEDs. LTE through the iPhone hotspot on a Telnyx eSIM (confirmed with Stephen). C firmware with a flash queue that survives reboots and outages.
2. **The software, end to end** (README §7, ARCHITECTURE):
   - **Firmware** (C, ESP-IDF 5.4.2), one FreeRTOS task per job, so sensing never waits on the network:
     - SensorTask: every `interval_s`, reads the BME280 and the PIR count, stamps `seq`, `boot_id` and `ts`, and appends to the flash queue.
     - The flash queue (`store`): fixed-size records in LittleFS segment files, so readings survive outages and reboots. When full, it drops the oldest and counts it.
     - UplinkTask: sends the oldest queued readings as one HMAC-signed batch of up to 20, and frees each only once the server has returned a result for it. Backoff 2 s to 60 s with ±20% jitter. Keep-alive or a fresh connection, per the remote config.
     - Remote config: when the board's `cfg_ver` is out of date, the ingest reply carries `cfg` (interval, connection mode). The board validates it, applies it and saves it in NVS. That's how the benchmark runs switched settings with no reflash.
     - Around them: PIRTask counts motion, LEDTask drives the 5 status LEDs, ResetTask watches the button (hold 10 s to clear the queue), SNTP keeps time, and a health line every 10 minutes logs free heap and each task's stack low-water mark.
   - **Backend** (TypeScript on Telnyx Edge):
     - Ingest function: size cap → the device's key from KV → HMAC check → per-reading validation → one call to the device's actor → a reply with a result per reading, the alert state, and any new config.
     - Device actor: the seq window, counters, lag samples and alert state. Its alarm is the watchdog: on a missed check-in it asks the Wireless API about the SIM, then marks the device silent with a cause.
     - Query function: `/devices/:id` and `/metrics`, reading the same actors, with SIM status cached in KV for 60 s.
     - `backend/shared/`: all of that logic as pure functions with vitest tests, so the code that's tested is the code that runs on Edge.
   - **Around it:** the simulator (duplicates, gaps, bursts and malformed payloads on demand, checked with `--assert`), the benchmark harness, the one-file dashboard, and the phone assistant. CI runs the schema fixtures, firmware host tests (also under ASan/UBSan), the firmware build, backend tests and typecheck, and ruff.
3. **Schema and auth** (README §5):
   - `seq` stays monotonic across reboots, handed out in blocks of 100 from NVS;
   - `boot_id`, and `ts` with a `ts_synced` flag;
   - HMAC-SHA256 over the exact body bytes, with key ids for rotation;
   - replays are caught by `seq`.
4. **Messy devices:** the actor keeps a window of the last 1024 seqs.
   - Duplicates and late readings are handled per reading; anything older than the window is `too_old`.
   - Gaps are counted only within one boot.
   - Malformed readings are rejected per reading; a request that can't be parsed gets 400; a bad signature gets 401.
   - The device frees a queued reading only once it has a result for it.
5. **Function vs Actor vs KV** (ARCHITECTURE):
   - Functions are stateless HTTP: ingest, and the query path.
   - The Actor is one per device. It holds the seq window, alert state, counters and lag; its single-threaded turns make the read-modify-write safe; its alarm is the watchdog.
   - KV holds what changes without a deploy, or is shared: the device registry (key, `sim_card_id`), alert thresholds, per-device remote config, and the SIM-status cache.
6. **Benchmark** (BENCHMARK.md): the question, the method, the result. The biggest threat to validity: the SIM counter lags about 10–12 h and lands in lumps, so each run was measured with the phone's hotspot counter, and device-side bytes give the per-POST distributions. The SIM counter still hadn't shown the runs hours later, so it isn't used. Timing (BENCHMARK Figure 1): a reading is in its actor about 1.4 s after it's taken with keep-alive (3.2 s with a fresh connection), and on the dashboard about 10 s after, most of that the dashboard's own 10 s refresh.
7. **Hardest bug: keeping the connection open crashed the board.**
   - **What happened:** the board reuses one HTTPS connection for every POST, which is where BENCHMARK's 74–81% data saving comes from. In a 2-hour test it crashed after 2 minutes, inside ESP-IDF's own HTTP client.
   - **Why:** after each reply, the board threw away the part it didn't need. The ESP-IDF function that does that leaves a byte count behind. The next reply on the same connection was then read out of step, and the client asserted. Large replies made it happen sooner.
   - **Fix:** we read and discard the rest of each reply ourselves, which keeps the count right. If that fails, the board closes the connection instead of reusing a broken one.
   - **Result:** the next 2-hour test passed, through 29 Wi-Fi drops (airplane mode and hotspot rejoins), with no repeated or missing readings.
   - **The lesson:** keep-alive is the biggest saving in the project, and it was also the riskiest. It saves data only if the connection really is reusable.
   - Details: docs/FIRMWARE-GATE.md, soak attempts 2 and 3 (`assert failed: http_on_body esp_http_client.c:315`; the ESP-IDF call is `esp_http_client_flush_response()`, and our fix is `drain_response()` in `uplink.c`). A smaller follow-on: the Edge function's chunked replies made the same code log TLS errors on every POST, fixed by sending a `Content-Length`.
8. **Clock skew, a short one if there's time: the dashboard said readings arrived before they were sent.**
   - **The signal:** ingest lag (server receive time − the board's timestamp) sat at about −4 s on both boards, while the canary, posting from the laptop, read +0.4 s. Point at the Ingest lag panel: the histogram sits below zero.
   - **First guess, wrong:** the boards' clocks are fast. I said so, then measured instead.
   - **Board clock:** read over JTAG (pause the CPU for ~20 ms, read the hardware timer, compare with the laptop's NTP-synced clock): 0.13–0.21 s *behind*, before and after a reboot.
   - **Server clock, two routes:** every ingest reply carries `server_ts`. Bracketing it between the send and receive times: from the laptop's own internet, within 0.6 s. With the laptop on the iPhone hotspot, through the Telnyx SIM: **4.5–6.1 s slow**, every time, at a different address (153.116.17.2 vs 66.93.176.101).
   - **Result:** the Edge host that serves SIM traffic runs about 5 s slow. The boards' −4.3 s is that offset plus about 0.5 s of real delivery time.
   - **Why it doesn't break anything:** duplicates, late readings and gaps go by `seq`, never by time. Only the lag metric moves.
   - **The lesson:** device time and server time are two clocks; measure both before blaming either. Details: EVIDENCE, "Negative ingest lag".
9. **OpenCode:**
   - `opencode.json` and `.opencode/plugins/telnyx` (our port: the npm plugin fails on v2, see FRICTION).
   - The simulator was built on Qwen3.8-27B through Telnyx.
   - Live: `opencode run --model telnyx/Qwen/Qwen3.8-27B "Say hello in one sentence."`

## Q&A notes

- **10,000 devices?**
  - Actors scale per device, and ingest is stateless.
  - The `/metrics` fan-out doesn't scale. Move it to counters each actor pushes to KV or an aggregate actor, or to log-based metrics.
  - SIM status is already cached in KV for 60 s. At scale, use SIM data-usage notifications instead of polling.
  - See ARCHITECTURE.
- **Every 5 s instead of 60 s?** 12× the readings. With keep-alive, bytes scale nearly linearly with the reading count, plus whatever the carrier and NAT idle timers add. Cost is in BENCHMARK.md's projection table. On battery, the radio never sleeps, since the Wi-Fi to the hotspot stays associated. A real deployment would batch several readings per POST, which the firmware already supports (up to 20).
- **"Why is ingest lag negative?"** The server's clock, not the board's: the Edge host on the SIM's route runs about 5 s slow (walkthrough 8). The board's clock was checked over JTAG to within 0.2 s. A question we're raising with Telnyx.
- **"Can I text it?"** Texts reach the assistant and it fetches the data, but its reply never left. US texts from a local number need 10DLC registration, which takes 1–7 business days. See EVIDENCE.
- **"Your delivery numbers don't match mine" (Reddit):** ask for their raw data and harness config. Rerun ours from `bench/configs/` and compare environments: RAT, signal, interval, connection mode, the SIM counter's delay. Publish both sets of raw data, and change the methodology if theirs exposes a flaw.

## After

```sh
python3 backend/tools/provision.py alerts --temp-high 33 --silent-after 180
python3 tools/sim_state.py status            # enabled
```
