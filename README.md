# telemnyx

A cold-room monitor on a Telnyx eSIM. An ESP32-C6 with a BME280 (temperature, humidity, pressure) and a PIR motion sensor sends signed telemetry over LTE to a backend on **Telnyx Edge Compute**:
- an ingest function;
- a per-device Stateful Actor;
- KV for the device registry, config and SIM-status cache;
- a query function for `/devices/:id` and `/metrics`.

Three consecutive readings over a threshold raise an alert, which the board shows on an LED from the server's reply. If a device goes silent, the backend checks the SIM's state through the Telnyx API to tell a dead device from a dead SIM.

| | |
|---|---|
| Ingest (POST) | `https://telemnyx-ingest-a868f254-6.telnyxcompute.com/ingest` |
| Device state | `https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com/devices/esp32c6-01` |
| Fleet metrics | `https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com/metrics` |
| Health | `GET /healthz` on either: `{"ok":true,"build":"<git sha>"}` |

**Docs:**
- [ARCHITECTURE](docs/ARCHITECTURE.md): why each piece is a Function, an Actor or KV, and the 10,000-device answer.
- [BENCHMARK](BENCHMARK.md): bytes and cost per device per month.
- [FRICTION](docs/FRICTION.md): everything that didn't work the first time, with evidence.
- [DEMO](docs/DEMO.md): the demo script.
- [FIRMWARE-GATE](docs/FIRMWARE-GATE.md): device-side acceptance tests, with logs.

---

## 1. Connectivity

```
ESP32-C6 ──Wi-Fi 2.4 GHz──► iPhone Personal Hotspot ──LTE──► Telnyx eSIM ──► internet ──HTTPS──► Edge Compute
```

| | |
|---|---|
| Modem | The iPhone's LTE modem; the ESP32-C6 has no cellular radio. The board reaches it over the hotspot's Wi-Fi. This setup was confirmed with Telnyx (Stephen) as acceptable for the challenge. |
| SIM | Telnyx eSIM, installed on the iPhone as its data line |
| RAT | LTE (Field Test Mode: band B66, 10 MHz, RSRP −98 dBm, RSRQ −15 dB, SNR 12.4; network 310 410). See `bench/raw/0/environment.json`. |
| APN | `data00.telnyx`, set in **both** Cellular Data and Personal Hotspot APN fields |
| Proof the data goes through Telnyx | At each boot the board looks up its public IP: `org="AS63440 TELNYX LLC"`. The SIM's data counter moves with the board's traffic ([BENCHMARK](BENCHMARK.md) §4). |
| Data limit | SIM group "Default", 512 MB. It was 200 MB until iOS's own downloads pushed usage toward it ([BENCHMARK](BENCHMARK.md) §4). `/devices/:id` shows usage against it. |

**Provisioning the eSIM.** Everything that didn't work the first time is in [FRICTION](docs/FRICTION.md).
1. Telnyx Portal → Wireless → SIM Cards: order an eSIM. Install it on the iPhone; the activation code is single-use.
2. Create a SIM Card Group with a data limit, so a runaway device can't burn credit, and put the SIM in it. Enable the SIM.
3. On the iPhone, under Cellular:
   - make the Telnyx line the data line;
   - turn **Allow Cellular Data Switching** off;
   - turn data roaming on;
   - set APN `data00.telnyx` in both the Cellular Data and Personal Hotspot fields.
4. Personal Hotspot: **Allow Others to Join** on, and **Maximize Compatibility** on (the C6 is 2.4 GHz only).
5. Note the `sim_card_id`: `python3 bench/sim_poll.py --list`.

## 2. Hardware

| Part | Part number | Notes |
|---|---|---|
| MCU | ESP32-C6 (on the owner's PCB) | ESP-IDF v5.4.2, target `esp32c6` |
| Temp/RH/pressure | Bosch BME280 | I2C address `0x76` |
| Motion | Panasonic EKMB1307113K PIR | Digital output |
| Status LEDs | 5 × WS2812-style pixels, one chain | LED1–LED5 = pixels 0–4 |
| Phone | iPhone with the Telnyx eSIM | Personal Hotspot |

| Signal | GPIO |
|---|---|
| I2C SDA (BME280) | 6 |
| I2C SCL (BME280) | 7 |
| PIR output | 11 (input, pull-down, rising edge) |
| LED chain data | 8 |
| BOOT button | 9 (hold 10 s while running: clears the reading queue and restarts) |

**LEDs:**
| LED | Meaning |
|---|---|
| LED1 | Heartbeat: 1 Hz blink means the firmware is alive |
| LED2 | Wi-Fi: solid when joined with an IP, blinking when not connected |
| LED3 | Uplink: solid while readings are queued; white flash for each sent POST |
| LED4 | **Alert:** red while the server says the alert is on |
| LED5 | Error: fast blink for auth, solid for the sensor, slow blink for sending |

## 3. From zero to a reading (about 15 minutes with the hardware in hand)

**You need:**
- ESP-IDF **v5.4.2**;
- Node **≥ 20**;
- Python **3.12**;
- `telnyx-edge` CLI **v0.8.0**;
- a Telnyx account and API key.

All versions are pinned: `firmware/dependencies.lock`, `backend/*/package-lock.json`, `simulator/requirements-dev.txt`.

### 3.1 Deploy the backend (once per account)

```sh
telnyx-edge auth login
telnyx-edge storage kv create          # note the namespace id
telnyx-edge bindings create            # Telnyx API binding for the functions (SIM status)
```

For each of `backend/telemnyx-ingest` and `backend/telemnyx-query`:
1. Put the KV id in `[storage.kv.IOT] id`.
2. Create the function with `telnyx-edge new-func --actor -n <name>` in a scratch folder, and copy its `[edge_compute] func_id` into our `telnyx.toml`.
3. Deploy, ingest first, since it owns the actor class:

```sh
cd backend && (cd telemnyx-ingest && npm ci) && (cd telemnyx-query && npm ci)
./ship.sh telemnyx-ingest && ./ship.sh telemnyx-query
curl -s https://<ingest-host>/healthz        # {"ok":true,"build":"<sha>"}
```

### 3.2 Provision the device

```sh
cp .env.example .env    # fill in WIFI_SSID/PASS, DEVICE_ID, KEY_ID, INGEST_URL, TELNYX_API_KEY (with an editor)
python3 backend/tools/provision.py device --sim <sim_card_id>
```
Expected output:
```
Wrote device/esp32c6-01: {"sim_card_id": "<sim_card_id>", "keys": {"k1": "<64 hex chars>"}, "active_kid": "k1"}
```
`provision.py` writes the device's key to KV. If `.env` has no `DEVICE_SECRET`, run `gen_nvs.py` once first (step 3.3); it generates the key and adds it to `.env`. No tool ever prints a secret.

**Another board:** no backend change. Give it its own file, named `*.env` so git ignores it (for example `board2.env`), with `WIFI_SSID`, `WIFI_PASS`, `KEY_ID`, `INGEST_URL` and a new `DEVICE_ID`, and **no** `DEVICE_SECRET` and no API key. Then, with only that board plugged in:
```sh
python firmware/tools/gen_nvs.py --env board2.env --port <port>                         # makes its own key
python3 backend/tools/provision.py --device-env board2.env device --sim <sim_card_id>   # API key still from .env
cd firmware && idf.py -p <port> flash
```
It appears in `/metrics` on its first reading. Add its ID to the Grafana device list in `tools/grafana/dashboards/telemnyx.json`.

### 3.3 Flash

```sh
source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
cd firmware && idf.py set-target esp32c6 && idf.py build && cd ..
python firmware/tools/gen_nvs.py --port <port>     # Wi-Fi, identity, key, URL → the nvs partition only
cd firmware && idf.py -p <port> flash monitor
```

Expected serial output (real, from `esp32c6-01`):
```
I (544) telemnyx: Boot. fw=b40b43b idf=v5.4.2 chip=esp32c6 rev=v0.2 boot_id=39 reset_reason=usb seq=3900
I (550) telemnyx: Config. device_id=esp32c6-01 key_id=k1 ingest_host=telemnyx-ingest-….telnyxcompute.com cfg_ver=0 interval_s=60 conn_mode=1 dev_accept_any_2xx=n
I (1145) telemnyx: Reading stored. seq=3900 trigger=interval ts_synced=false temp_c=31.59 rh_pct=17.6 pressure_hpa=845.5 motion_count=0 queue_depth=0
I (9190) wifi_sta: Got IP. ip=172.20.10.2
I (13053) uplink: Public IP lookup done. ip=64.16.243.225 org="AS63440 TELNYX LLC" status=200 rtt_ms=1828
I (16469) uplink: POST done. seq=3900-3901 count=2 mode=1 hs=y rtt_ms=3393 status=200 tx_body=427 rx_body=136
I (16487) uplink: Batch result. accepted=2 late=0 duplicate=0 rejected=0 kept=0 alert=n
```

### 3.4 See it arrive

```sh
curl -s https://<query-host>/devices/esp32c6-01 | jq '.device_health | {status, last_seen_s, readings_per_min, counters, lag_ms}'
telnyx-edge logs telemnyx-ingest --since 5m
```
```json
{"status":"ok","last_seen_s":39,"readings_per_min":1,"counters":{"accepted":16,"duplicate":0,"gaps":0,"late":0,"rejected":0},"lag_ms":{"p50":1417,"p95":1501,"p99":1501,"samples":12}}
```
```
{"evt":"ingest","device":"esp32c6-01","seq":3902,"boot_id":39,"outcome":"accepted","reason":null,"batch":1,"latency_ms":768,"lag_ms":1417,"ts_synced":true}
```

### Wi-Fi disconnect reasons you may see

| Reason | Meaning | Usual fix |
|---|---|---|
| 201 | No AP with that SSID found | The hotspot isn't advertising (open its settings screen), Maximize Compatibility is off, or the SSID has a typo. iPhone names use a curly `’`; copy it from Settings > General > About > Name. |
| 15 / 204 | 4-way handshake failed | Wrong password |
| 2 / 8 | Auth expired / left | Normal while the hotspot toggles; the board reconnects by itself (1, 2, 4, 8 s, then every 10 s) |

## 4. No hardware? Run the cloud side with the simulator

`simulator/sim.py` speaks the same schema and HMAC as the firmware. It was built with OpenCode on Telnyx-hosted Qwen3.8-27B (§8).

```sh
python3 simulator/sim.py provision --device sim-01
python3 simulator/sim.py run --device sim-01 --mode dup --assert
```
The simulator prints UTC (02:39Z on 12-10 is 19:39 MST on 12-09):
```
2026-12-10T02:39:31Z sim-01 seq 11..15 200 rtt=921 ms accepted=5 late=0 duplicate=0 rejected=0
2026-12-10T02:39:32Z sim-01 seq 16..20 200 rtt=1005 ms accepted=5 late=0 duplicate=0 rejected=0
2026-12-10T02:39:33Z sim-01 seq 18..20 200 rtt=942 ms accepted=0 late=0 duplicate=3 rejected=0
PASS  accepted +10
PASS  duplicate +3
dup: 5/5 checks passed
```

| Mode | What it sends |
|---|---|
| `normal` | Readings in order, in batches |
| `dup` | Resends the last N readings |
| `reorder` | Readings shuffled within and across batches |
| `burst` | Readings from minutes offline, sent at once |
| `gap` | A seq jump, then the missing seqs |
| `reboot` | A new `boot_id`, with seq jumped by 100 |
| `skew` | Device clock off, and unsynced readings |
| `malformed` | Bad JSON, schema violations, wrong signature, unknown key id, device mismatch |
| `too_old` | A reading too far behind the device's latest |
| `canary` | One reading every 60 s, forever |

`--assert` checks the backend's counters before and after the run, and exits 1 on any mismatch. See [simulator/HANDOFF.md](simulator/HANDOFF.md) §8 and [simulator/RUNBOOK.md](simulator/RUNBOOK.md).

## 5. Telemetry schema and auth

Schema: [`schema/telemetry.v1.schema.json`](schema/telemetry.v1.schema.json) (JSON Schema 2020-12). It's checked against the fixtures in CI, by the firmware's host tests and by the backend's validator. A request body is one reading or an array of 1–20 readings, at most 64 KB.

```json
{"v":1,"device_id":"esp32c6-01","boot_id":12,"seq":48211,"ts":1765242000123,"ts_synced":true,
 "uptime_ms":360012,"temp_c":4.62,"rh_pct":71.3,"pressure_hpa":849.2,"motion_count":2,
 "wifi_rssi_dbm":-48,"queue_depth":0}
```

| Field | Meaning |
|---|---|
| `seq` | Monotonic per device, kept across reboots. Handed out in blocks of 100 from NVS, so a reboot jumps to the next block. |
| `boot_id` | Bumped on each boot |
| `ts` | Device time in ms (SNTP). Must be `0` while `ts_synced` is false. |
| Metrics | `temp_c`, `rh_pct`, `pressure_hpa`, `motion_count` (PIR triggers since the last reading) |
| Health | `wifi_rssi_dbm`, `queue_depth` (readings waiting on flash), `uptime_ms` |
| Optional | `reset_reason` (first reading after boot), `dropped` (queue overflow), `cfg_ver` (remote config in effect) |

**Response:**
```json
{"results":[{"seq":100,"outcome":"accepted"},{"seq":98,"outcome":"late"},{"seq":97,"outcome":"duplicate"},{"seq":101,"outcome":"rejected","reason":"temp_c out of range"}],"alert":false,"state":"ok","server_ts":1765242001456}
```
- `results` has one entry per reading, in request order. The device deletes a reading from its flash queue once it has a result for it: accepted, late, duplicate, or rejected (a rejected reading would fail again on retry). A reading with no result stays queued and is sent again.
- `cfg` (`{ver, interval_s, conn_mode}`) is added only until the device reports that `cfg_ver`.

**Auth:**
- Each device has a 32-byte secret, stored in its NVS and in KV under `device/{id}`.
- The device signs every request: `X-Signature` = lowercase hex HMAC-SHA256 over the **exact body bytes**, plus `X-Device-Id` and `X-Key-Id`.
- The server checks the signature in constant time (WebCrypto `verify`). The shared test vector is `schema/fixtures/hmac/vector-1.json`.
- Replays are caught by `seq`: a replayed reading is a `duplicate`.

**Rotation:** keys are named by key id.
1. Add `k2` to `device/{id}.keys` in KV (both keys now verify).
2. Flash the new `KEY_ID`/secret with `gen_nvs.py`, which writes only the `nvs` partition, so seq and the queue survive.
3. Once the device posts with `k2`, remove `k1`.

## 6. Observability

- **Logs:** one JSON line per reading, from `telnyx-edge logs telemnyx-ingest`:
  - `{evt:"ingest", device, seq, boot_id, outcome, reason, batch, latency_ms, lag_ms, ts_synced}`
  - plus `alert_transition`, `auth_fail` (with why), `watchdog`, `sim_fetch_failed` and `config_ignored`.
- **Metrics:** `GET /metrics`, per device and for the fleet:
  - readings/min (last 5 min);
  - duplicate, late and rejected rates;
  - ingest lag p50/p95/p99 (server receive − device `ts`);
  - seconds since last seen, alert state;
  - SIM status and data used vs limit.
- **Watchdog:** each batch pushes the device's actor alarm back by `silent_after_s` (180 s, set in KV). If the alarm fires, the actor reads the SIM's status through the Telnyx API and marks the device `silent` with a cause: `device_silent` or `sim_problem`.
- **Dashboard:** `tools/grafana/run.sh` starts a local Grafana at http://localhost:3000 (needs `brew install grafana`; the first run installs the Infinity plugin, pinned).
  - It reads the public `/devices/:id` and `/metrics` endpoints through a local read cache (`tools/grafana/cache_proxy.py`, port 3001), with no database.
  - It shows the selected device's status, alert, latest reading, liveness, the last 60 readings as charts, delivery counters, lag, SIM status and data used, plus a fleet table.
  - History is only what the actor keeps (the last 60 readings).
  - **Without Grafana:** the same board as one HTML file, `tools/dashboard/index.html`, with no libraries and nothing to install: open it in a browser. It reads the query API directly, which allows any origin (`Access-Control-Allow-Origin: *`; the data is public anyway). The read cache also serves it at http://127.0.0.1:3001/, reading the cache instead. `#sim-canary` in the URL picks the device; `?temp_high=34` moves the alert line.
- **Canary:** `sim-canary` posts from the laptop's own internet every 60 s. It tells "ingest is broken" apart from "the device or SIM is down".

**Within a minute, which one is it?**

| | (a) The device went silent | (b) Ingest broke | (c) The SIM is disabled or out of data |
|---|---|---|---|
| `/metrics` → the device | `last_seen_s` climbs; `overdue`, then `silent` with `device_silent` | `last_seen_s` climbs | `last_seen_s` climbs; `silent` with `sim_problem` |
| `sim-canary` | Still `ok`, about 1/min | **Also stops**; `/healthz` fails or ingest logs show errors | Still `ok` |
| `sim_health` | `enabled`, usage under the limit | Unchanged | `disabled` / `data_limit_exceeded`, or `used_pct` ≥ 100 |
| Ingest logs | No lines from the device | `ingest_error` or nothing at all | No lines from the device |
| On the device (if you can see it) | Rebooting, dead, LED2 blinking (no Wi-Fi) | LED5 slow blink; LED3 solid (queue growing) | LED2 solid but LED5 slow blink: Wi-Fi is up but there's no data |

A device can look silent while the SIM is fine, so the SIM gets checked before the firmware gets blamed. The watchdog does exactly that, and `/devices/:id` shows `device_health` and `sim_health` side by side.

### Ask an AI assistant (phone or chat)

`tools/assistant.py` sets up a Telnyx AI Assistant that answers questions like "Is esp32c6-01 OK?" from the live data. It has two webhook tools that call the public query API: `get_fleet` (`/metrics`) and `get_device` (`/devices/{device_id}`). Nothing in the backend changes; it's one more reader, like Grafana.

```sh
python3 tools/assistant.py apply                      # create it, or update it to match the script
python3 tools/assistant.py chat "Is esp32c6-01 ok?"   # ask by text; no phone number needed
python3 tools/assistant.py show                       # its id, tools, and the TeXML app id
```
```
Yes, esp32c6-01 is OK — it reported 6 seconds ago with a temperature of 32.5 Celsius and no active alert. Humidity is 15 percent.
```
To call it, point a Telnyx number with voice at the TeXML app that `show` prints (the assistant creates it). SMS isn't set up: replies by SMS to US phones also need 10DLC registration (Telnyx: "US A2P messaging requires 10DLC registration"). Without it, texts arrive and the assistant fetches the data, but no reply is sent (EVIDENCE). Costs (telnyx.com/pricing, 2026-12-11): a US local number is $1 up front and $1/month; Voice AI is $0.05/min. Text chat bills only the model's inference.

### Readings queued on the device

The board stores every reading in a flash queue first, and deletes it only once the server has given a result for it. During an outage the queue grows, by one reading per interval. The backend can only learn about the queue from readings that arrive, so where you look depends on when.

| Where | During the outage | After it reconnects |
|---|---|---|
| **LED3** | Solid Telnyx green: readings are waiting. Normally it's dark, with a white flash for each POST sent. | White flashes as the queue drains in batches of up to 20, then dark |
| **Serial log** | Each `Reading stored.` line ends with `queue_depth=N`. The board also logs `Queue depth above/below N` when the queue crosses 20, 100, 500, 1,000 or 1,500. | `Queue flush started. queue_depth=N`, then one `POST done.` per batch |
| **Backend** (`/devices/:id`, Grafana) | It can't see the queue. `last_seen_s` climbs, and the status goes `overdue`, then `silent`. If the board is alive, that's when it's queuing. | Every reading carries `queue_depth`: how many readings were already waiting when it was taken, not counting itself. Normally 0. The readings in a burst show it climbing, and the newest one shows the peak. Grafana's "Queued on device" panel shows the newest reading's value, so it shows that peak until the next normal reading brings it back to 0. Lag p95/p99 jump at the same time, because those readings waited on the device. |

The queue holds 2,000 readings (`STORE_CAPACITY`), about 33 hours at 60 s intervals. Once it's full, each new reading pushes out the oldest one. From then on, every reading carries a `dropped` field: how many readings have been dropped since boot.

## 7. Repo map

| Path | What |
|---|---|
| `firmware/`, `_components/` | ESP-IDF app: sensors, flash queue, signed uplink with retries and backoff, LEDs, remote config |
| `backend/telemnyx-ingest/` | `POST /ingest`; owns the Device actor (`src/device.ts`) |
| `backend/telemnyx-query/` | `GET /devices/:id`, `GET /metrics`; reads the same actor (shared actor) |
| `backend/shared/` | Pure logic with vitest tests: seq window, alerts, validation, HMAC, SIM status, metrics |
| `backend/tools/provision.py` | KV records: device key and SIM id, alert thresholds, per-device remote config |
| `schema/` | Wire schema, fixtures, HMAC test vector |
| `simulator/` | Fake devices and an end-to-end `--assert` |
| `bench/` | Benchmark harness, run configs and raw data |
| `tools/opencode-telnyx/`, `.opencode/`, `opencode.json` | The Telnyx provider for OpenCode v2 |

CI (`.github/workflows/ci.yml`) runs:
- schema fixtures;
- firmware host tests, also under ASan/UBSan;
- the firmware build;
- backend tests and typecheck;
- simulator tests and ruff;
- the benchmark analysis tests.

## 8. OpenCode with Telnyx inference

The published `@telnyx/opencode` 0.1.6 doesn't load on OpenCode v2 (see FRICTION), so this repo ships a port: `.opencode/plugins/telnyx` links to `tools/opencode-telnyx/`.

```sh
opencode auth login telnyx
opencode run --model telnyx/Qwen/Qwen3.8-27B "Say hello in one sentence."
```

The simulator was built in OpenCode on **Qwen/Qwen3.8-27B (Telnyx-hosted)**; its commits are marked "(OpenCode, Qwen3.8-27B)". The rest was built with Claude Code. Details are in [tools/opencode-telnyx/README.md](tools/opencode-telnyx/README.md).

## 9. Host tests (firmware)

```sh
source ~/esp/esp-idf/esp-idf-v5.4.2/export.sh
cmake -S _components/telemetry/test/host -B build/host-tests && cmake --build build/host-tests && ./build/host-tests/test_telemetry
cmake -S _components/store/test/host -B build/store-tests && cmake --build build/store-tests && ./build/store-tests/test_store
```

## License

MIT, see [LICENSE](LICENSE).
