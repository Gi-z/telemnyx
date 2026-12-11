# EVIDENCE — real output captured during the build

Each section is pasted serial output or a screenshot, with what it proves. Nothing here is edited
except where marked.

---

## M0 — data path over Telnyx (2026-12-08, 21:39 MST)

Firmware `e42d335`, ESP-IDF 5.4.2, ESP32-C6 → iPhone Personal Hotspot → Telnyx IoT eSIM (LTE).
The iPhone had Wi-Fi off, so its only uplink was the Telnyx SIM.

```
I (14713) sntp_recv: The current date/time in London is: Wed Dec  9 04:39:46 2026
I (14713) uplink: Looking up public IP. url=https://ipinfo.io/json
I (15928) esp-x509-crt-bundle: Certificate validated
I (16981) uplink: Public IP lookup done. ip=64.16.243.225 org="AS63440 TELNYX LLC" status=200 rtt_ms=2261
I (16982) uplink: Posting echo test. url=https://httpbin.org/post
I (19125) esp-x509-crt-bundle: Certificate validated
I (20462) uplink: Echo POST done. status=200 rtt_ms=3471 tx_body=37 rx_body=418
I (20462) telemnyx: Main task stack after TLS. min_free_bytes=7732
```

What it shows:

- **Egress is Telnyx.** The board's public IP belongs to `AS63440 TELNYX LLC`, so its traffic leaves through
  Telnyx's packet core, not a home ISP.
- **HTTPS works end to end** with the IDF certificate bundle (both servers validated) over the cellular path.
- **A fresh connection costs seconds on LTE.** The certificate is validated ~1.2 s (ipinfo) and ~2.1 s (httpbin)
  into the request, and total RTT is 2.3–3.5 s for a 37-byte body. Connection setup dominates. This is
  what `conn_mode` 0 vs 1 in the benchmark measures.
- **Stack:** the main task's peak use was ~2.5 KB of 10 KB during TLS (mbedTLS buffers are on the heap).
  This sizes `uplink_task` in M1.
- The "London" wording is inherited. The board's clock is set to `GMT0`, so the time printed is UTC: 04:39:46 UTC on 12-09 is **21:39:46 MST on 12-08**.

**SIM counter** (iPhone Settings > Cellular, Telnyx eSIM line):

| | Current period | Roaming | System Services |
|---|---|---|---|
| before ([m0-sim-before.png](evidence/m0-sim-before.png)) | 4.27 MB | 4.26 MB | 2.59 MB |
| after ([m0-sim-after.png](evidence/m0-sim-after.png)) | 4.80 MB | 4.79 MB | 3.11 MB |
| change | **+0.53 MB** | +0.53 MB | +0.52 MB |

- The increase is under System Services, which is where iOS counts Personal Hotspot traffic. Per-app
  counters (News, Stocks, …) didn't move.
- **The counter proves the SIM carried traffic, not how much the board sent.** The M0 requests are
  a few kB each (two TLS handshakes plus small bodies). Most of the 0.53 MB is iPhone background traffic
  that also goes over the hotspot SIM. This is the "iPhone background traffic" threat to validity in the
  benchmark plan: runs need Low Data Mode, background refresh off, a baseline run to subtract, and longer
  windows than this.
- The SIM shows as roaming, as expected for a Telnyx IoT SIM on a partner LTE network.
- The proof that the board's traffic goes over Telnyx is the `AS63440 TELNYX LLC` egress above; the counter
  backs it up.

---

## Per-client hotspot counter: one boot = 14.7 KB (2026-12-08, 22:00 MST)

iOS lists Personal Hotspot usage **per connected client**; the board appears as `espressif`. Unlike the SIM
total above, this counter excludes the iPhone's own background traffic.

| | `espressif` client |
|---|---|
| before ([m1-hotspot-client-before.png](evidence/m1-hotspot-client-before.png), 21:59 MST) | 45.5 KB |
| after one boot ([m1-hotspot-client-after.png](evidence/m1-hotspot-client-after.png), 22:00 MST) | 60.2 KB |
| **one boot** | **14.7 KB** |

That boot did DHCP, SNTP, DNS, and two full HTTPS requests (ipinfo GET, httpbin POST), each with its own TLS
handshake:

```
I (2145) wifi_sta: Got IP. ip=172.20.10.2
I (7188) sntp_recv: Notification of a time synchronization event
I (10061) uplink: Public IP lookup done. ip=64.16.243.225 org="AS63440 TELNYX LLC" status=200 rtt_ms=1882
I (13235) uplink: Echo POST done. status=200 rtt_ms=3164 tx_body=36 rx_body=416
```

What it means:

- **This is the benchmark's measurement instrument.** It counts the board's own traffic as the iPhone sees
  it (IP level, both directions), shown at 0.1 KB resolution. Runs read it before and after; the SIM
  counter remains a cross-check. Exact definition (IP vs link layer, rounding) to be pinned down in
  BENCHMARK.md.
- **Application bodies are tiny next to connection overhead:** 36 B sent and 416 B received in the
  bodies, out of ~14.7 KB total. Most of it is TLS handshakes (certificate chains) plus DNS/NTP/DHCP.
  This is why `conn_mode` (fresh vs keep-alive vs resumed TLS) matters so much for bytes per day.

Also in this log: `i2c.master: this port has not been initialized` (E). At first this was blamed on
`espressif/i2c_bus` drifting 1.4.0 → 1.5.2 when the lock file was regenerated, and every managed component
was pinned back to its original exact version (still right: versions shouldn't drift). **Correction:** 1.4.0
logs the same line. On IDF ≥ 5.3 both versions first ask the new `i2c_master` driver for an existing bus,
and that lookup logs an error when there isn't one. It's harmless. The firmware now hides `i2c.master`
logs only for the duration of `i2c_bus_create()`.

---

## M3: radio environment at the start of benchmark run 0 (2026-12-09, 20:13 MST)

iOS Field Test Mode (20:13 MST, 12-09) and the Personal Hotspot client list (20:12 MST). **The TAC,
cell ID and phone number are blacked out**; nothing else is edited.

| | Value |
|---|---|
| Field Test ([m3-field-test-2026-12-09-redacted.png](evidence/m3-field-test-2026-12-09-redacted.png)) | LTE, PLMN 310 410 (AT&T; the screen labels it "TIM"), band B66 at 10 MHz, EARFCN 66986, PCI 324, RSRP −98 dBm, RSRQ −15 dB, SNR 12.4. Other bands: B2 20 MHz, B14 10 MHz, B66 15 MHz |
| Hotspot client ([m3-hotspot-espressif-2026-12-09.png](evidence/m3-hotspot-espressif-2026-12-09.png)) | `espressif` 1.49 MB, last seen 4 minutes earlier (board just switched off) |

What it shows:

- The radio conditions behind the benchmark. The same values are in `bench/raw/0/environment.json`.
  Each run's start RSRP/RSRQ/band is in its `meta.json`.
- The starting point of the per-client hotspot counter that the runs read.

---

## M3: the SIM counter, the runs, and the iPhone's own traffic (2026-12-10 MST)

**Telnyx portal, Data usage** ([m3-telnyx-portal-data-usage-2026-12-10.png](evidence/m3-telnyx-portal-data-usage-2026-12-10.png)),
covering Dec 3–9:

| Data used | Daily average | Data spend | Busiest day | Network |
|---|---|---|---|---|
| 9.48 MB | 1.35 MB | $0.71 | Dec 9, 9.37 MB | AT&T, 100% |

**`bench/run.py` output for runs 0, A, B and the start of C**
([m3-bench-runs-terminal-2026-12-10.png](evidence/m3-bench-runs-terminal-2026-12-10.png)):

```
2026-12-10T12:44:09+00:00 SIM counter moved: 10.336546 -> 12.674874 MB      (run 0, board off)
2026-12-10T23:45:46+00:00 Board applied cfg_ver=3. highest_seq=4207
2026-12-10T23:45:46+00:00 Run A started. Ends in 90 min.
2026-12-11T00:44:44+00:00 SIM counter moved: 12.679984 -> 62.910736 MB
2026-12-11T01:32:44+00:00 Board applied cfg_ver=4. highest_seq=4319
2026-12-11T01:54:09+00:00 SIM counter moved: 62.910736 -> 62.911309 MB
```

`run.py` prints UTC, as in the screenshot. The same times in MST, all on 12-10: 05:44:09, 16:45:46, 16:45:46, 17:44:44, 18:32:44, 18:54:09.

| Run | Hotspot `espressif` start → end | Field Test at start (RSRP/RSRQ/band) |
|---|---|---|
| 0 (board off) | 1.498 MB → 1.49 MB | −98/−14/B66 |
| A (60 s, new connection per POST) | 1.51 MB → 2.38 MB | −96/−12/B66 |
| B (60 s, keep-alive) | 2.38 MB → 2.61 MB | −107/−13/B66 |
| C (10 s, keep-alive) | 2.61 MB → (in `bench/raw/C/meta.json`) | −103/−12/B66 |

**iPhone, Settings → Cellular**, 20:29 and 20:35 MST on 12-10
([m3-iphone-cellular-usage-2026-12-10.png](evidence/m3-iphone-cellular-usage-2026-12-10.png),
[m3-iphone-system-services-2026-12-10.png](evidence/m3-iphone-system-services-2026-12-10.png)):

- **Current period:** 144 MB, all of it roaming, so all over the Telnyx eSIM.
- **System Services:** 140 MB. Every app together comes to under 2 MB: News 1.46 MB, Stocks 145 KB, Weather 55.5 KB and so on.
- **The System Services breakdown:**

| Service | Used |
|---|---|
| Messaging Services | 82.9 MB |
| Security Services | 25.5 MB |
| User Education | 8.05 MB |
| DNS Services | 7.75 MB |
| General | 3.16 MB |
| Software Updates | 2.45 MB |
| Networking, Mapping, AI/ML, Media, Time & Location, Apple Account, Diagnostics, Push | each under 1.6 MB |

What it shows:

- **The SIM counter arrives in lumps, hours late.** With the board off overnight it moved +573 B about every 2 h. Then +2.34 MB arrived at 05:44 MST on 12-10, about 10–12 h after the board traffic that caused it.
- **The +50.2 MB jump at 17:44 MST on 12-10 was not the board.**
  - The board's own hotspot counter moved 0.87 MB in the whole of run A.
  - The laptop wasn't on the hotspot.
  - The phone itself had used 140 MB on System Services, mostly "Messaging Services".
  - The phone has no Apple ID and iMessage was never set up, so what Messaging Services is doing is unknown.
- **So the SIM counter can't separate a device from the phone sharing its SIM.** Each run's real bytes come from the per-client hotspot counter. The SIM group's data limit was raised from 200 MB to 512 MB that evening.
- **The portal's spend works out to $0.075/MB**, consistent with Tier 1 pay-as-you-go ($0.078/MB) below.

---

## Telnyx IoT data pricing, as published (read 2026-12-10)

From [telnyx.com/pricing/iot-data-plans](https://telnyx.com/pricing/iot-data-plans), "Data Usage in United
States - Zone 1", pay as you go:

| Tier | Volume | Price |
|---|---|---|
| 1 | up to 100 MB | $0.0780 per MB |
| 2 | 100 MB – 500 MB | $0.0390 per MB |
| 3 | 500 MB – 2 GB | $0.0195 per MB |
| 4 | 2 GB – 5 GB | $0.0150 per MB |
| 5 | 5 GB+ | (not captured) |

This is the source of the cost figures in BENCHMARK.md §7.

---

## Telnyx Edge Compute pricing and our usage (read 2026-12-11, 00:30 MST)

**Published prices** (pay-as-you-go, monthly free allowance first):

| Meter | Free each month | Then | Source |
|---|---|---|---|
| Function requests | 3.6 M | $0.21 per million | [platform/pricing](https://developers.telnyx.com/docs/edge-compute/platform/pricing.md) |
| Function CPU time | 36 M ms | $0.014 per million ms | same |
| KV reads | 10 M | $0.35 per million | [kv/pricing](https://developers.telnyx.com/docs/edge-compute/kv/pricing.md) |
| KV writes, deletes, lists | 1 M each | $3.50 per million | same |
| KV storage | 1 GB | $0.35 per GB-month | same |

- "These are the only two meters — there is no charge for deploying, for the number of functions you keep, or for idle functions." KV: "Egress is free."
- **Stateful Actors: no published price.** Neither the pricing pages nor the [Stateful Actors overview](https://developers.telnyx.com/docs/edge-compute/stateful-actors.md) give one. An earlier note in this project said "$0 during the beta, billed per actor-hour at GA"; it couldn't be confirmed on 2026-12-11.
- `https://telnyx.com/pricing/edge-compute` returns 404, and the main pricing page has no Edge Compute section.
- Limits ([platform/limits](https://developers.telnyx.com/docs/edge-compute/platform/limits.md)): request timeout 30 s by default (max 60 s), 128 MB memory per container (max 256 MB), 10 MB request and response bodies, 1,000 API requests per minute, 100 functions per organization. KV: keys up to 256 characters, values up to 1 MiB.

**Our account:** `GET /v2/balance` at 00:30 MST on 12-11 returned a balance of **$46.62**, pending $0.00. That's the same as earlier on 12-10, so no Edge Compute or new data charges had posted. Data charges arrive late (§ "The SIM counter…" above), so this doesn't prove nothing is pending.

**Measured request time** (`telnyx-edge logs <function> --type invocations`, the last 250 requests to each, 12-10 evening). This is wall time, which includes waiting on KV and the actor; Telnyx bills CPU time, which isn't shown anywhere we found:

| Function | p50 | p95 | p99 |
|---|---|---|---|
| `telemnyx-ingest` (POST) | 923 ms | 1,056 ms | 1,189 ms |
| `telemnyx-query` (GET) | 1,514 ms | 3,084 ms | 3,898 ms |

---

## AI assistant answering from live device data (2026-12-11, 00:53–01:00 MST)

`python3 tools/assistant.py chat "<question>"` against the assistant `telemnyx device line` (model `zai-org/GLM-5.3-Flash`, Telnyx-hosted). esp32c6-02 had been unplugged about an hour before; esp32c6-01 and `sim-canary` were reporting.

```
Q: How is the fleet doing?
Mostly good: two of three devices are OK — board one last reported 50 seconds ago, the SIM canary 57 seconds ago, and no temperature alerts anywhere. Board two has gone silent though, with no readings for about an hour — it looks like a device issue, not the SIM, ...

Q: Is esp32c6-01 ok right now?
Yes, esp32c6-01 is OK — it reported 6 seconds ago with a temperature of 32.5 Celsius and no active alert. Humidity is 15 percent.

Q: What's the temperature on board one, and how much SIM data has it used?
Board one is OK: 32.5 degrees Celsius, last seen 10 seconds ago. The SIM has used 63 megabytes of its 512 megabyte limit, about 12 percent.

Q: Why is board two not reporting?
Board two is silent from the device side, not the SIM — the SIM is fine (enabled, 12% used). Its last reading came about an hour ago (3646 seconds), and it stopped reporting after that, so it likely lost power or froze.
```

- The conversation record shows the model's `get_fleet` tool call and the `/metrics` JSON it got back. The query function's invocation log shows the matching GETs (2.4–3.2 s each).
- It tells device trouble from SIM trouble the same way the watchdog does: `silent_class` plus `sim_health`.
- The chat API sometimes replied with empty content when a tool call was still running; the script then reads the final answer from the conversation's messages.

---

## The device line by phone and SMS (2026-12-11, 00:57–01:10 MST)

**Phone call (00:57):** the assistant answered, mapped "ESP three two c six zero one" to `esp32c6-01`, and gave the right status. The caller noticed a long pause after saying the device name. The conversation record and the query API's invocation log show why:

```
[07:57:26.669Z] GET 200 3817.092109ms     first get_device; the assistant recorded "The request timed out."
[07:57:27.884Z] GET 200 1785.896003ms     the retry, which it answered from
```

- The tool's `timeout_ms` was 10,000 at the tool level, so the cut-off after under 4 s isn't explained.
- The query API takes 1.5–4 s per request, and `/devices/:id` sends about 10 KB (the 60-reading window) to the model.
- Status questions now use `get_fleet` (`/metrics`, about 2.5 KB), keeping `get_device` for history.
- I also added filler speech to both tools (`request_start` "One moment, checking the devices.", and `request_response_delayed` after 4 s) and turned on `messaging`. The next call (01:04 MST) went silent after the caller spoke. The conversation record holds only the greeting: no user turn and no tool call, and the query API got no request. I reverted both changes rather than guess which one did it; text chat worked again straight away.

**SMS (00:58 and 01:01):** both texts arrived (the messaging detail records show `inbound received`). The second, after the number was put on the assistant's messaging profile, opened an `sms_chat` conversation. The assistant called `get_device` and the query API answered (08:01:43Z, 200, 2.8 s). But no reply text was stored and **no outbound message record exists**, so the reply never left Telnyx. The likely cause is US carrier rules: Telnyx says "US A2P messaging requires 10DLC registration" (developers.telnyx.com/llms.txt), and this number has no 10DLC campaign. Registration takes 1–7 business days, so SMS replies are out for the demo.

---

## Keep-alive on the wire: sim-b (2026-12-11, about 10:40 MST)

A 3.5-minute capture on the laptop's Wi-Fi of the ingest traffic (`tcpdump`, headers only), with sim-b's open sockets listed every 2 s (`lsof`). sim-b posts every 60 s with keep-alive; the canary posts every 60 s on a fresh connection. Decoded capture and port log: `bench/raw/keepalive/`.

| | sim-b (keep-alive) | canary (fresh) |
|---|---|---|
| Connections opened (SYN) | 0: one socket, local port 61472, for the whole capture | 1 per POST (4) |
| FIN or RST | 0 | 1 FIN and 1 RST per POST |
| Packets per POST | 5 | 27 |
| TLS payload per POST | 515 B up, 353 B down (868 B) | 1.2–1.8 KB up, 5.9 KB down (7.0–7.7 KB) |
| Time per POST | 1.5–3.8 s | 2.0–3.4 s |

Between POSTs the connection carried one exchange with no payload (an ACK each way, 37 s after a POST). A fresh connection carries about 8.5 times the TLS payload of a reused one, mostly the server's certificate chain, which agrees with §5 of BENCHMARK (keep-alive removes 74% of the bytes at 60 s), from a different client on a different network.

---

## Telnyx KV errors before the demo (2026-12-11, from about 10:20 MST)

The dashboard showed "Can't reach the query API" on about one refresh in four. `/metrics` returned HTTP 500 after 15.2 s, while `/healthz` (0.16 s) and `/devices/esp32c6-01` (4.7 s) answered. The query function's logs (`telnyx-edge logs telemnyx-query`) gave the cause:

- **KV `put` fails:** `sim_fetch_failed … env KV put("sim/182e4ae0-…") failed: HTTP 500 … "code":"10007","title":"Unexpected error"`: 180 times from 10:30:31 to 10:36:02 MST. The SIM-status cache is never written, so every board read fetches the SIM from the Wireless API again: the boards' `/devices` reads went from about 2 s (09:31) to about 5 s. The Wireless API itself answered the laptop in 0.45 s.
- **KV `list` fails:** `query_error … /metrics … env KV list() failed: HTTP 503 … 10007`: 7 of 53 `/metrics` calls in the same window, each a 500 to the dashboard. Successful ones took 6.7–17.2 s with 7 devices.
- **Ingest, 10:22–10:36 MST:** 248 readings accepted, 2 requests failed on KV `get` (`device/sim-d`, `config/device/sim-c`, HTTP 500, 10007). Devices resend a failed batch, so nothing is lost.
- Nothing in our code changed between 09:31, when the same reads were fast, and 10:20. The errors are from the KV service. The dashboard keeps the last good data on screen, dimmed, and recovers on the next refresh. To raise with Telnyx.

---

## Overnight, 12-11 02:16 to 08:55 MST

- **esp32c6-01:** one boot (48) from 02:16 to 08:53, seq 6001 to 6404: no new gaps or late readings. At 08:53 it reset, while the owner was moving things near it: a motion-triggered reading (seq 6404, 08:52:59) went out 4 s after the interval one, then the board restarted as boot 49 at seq 6500. It resent 6404 in its first batch, which the backend counted as a duplicate; nothing was lost. The hardware reset cause, read over JTAG from `LP_CLKRST_RESET_CAUSE_REG` (0x600B0410): 0x12, `SYS_SUPER_WDT` (ESP-IDF reports it as `ESP_RST_WDT`). Not a firmware crash: a panic or task-watchdog timeout restarts through the panic handler as `CPU0_SW` (0x0C), and the firmware stores a coredump to flash. Most likely a power or USB disturbance while the board was moved; not confirmed.
- **esp32c6-02:** one boot (3) since 02:31, no gaps, 2 duplicates (retries).
- **sim-canary:** 517 POSTs returned 200, and one returned HTTP 500 at 04:35:29 MST (seq 279, "no results"). The canary resent it 4 s later and it was accepted. The cause isn't known: it is older than the 250 lines the platform logs return. All 250 ingest invocations from 07:31 to 08:54 MST returned 200.

---

## Negative ingest lag: the board's clock is right, the server's receive time isn't (2026-12-11, 02:14 MST)

The dashboard showed esp32c6-01's ingest lag (`received_ms - ts`) at p50 -3.9 s, p99 -1.2 s: arrival before sending, if both clocks were right. The canary, posting from this Mac at the same time, showed +0.3 to +0.4 s.

- **Board clock read over JTAG** (`bench/raw/clock/`): OpenOCD halted 01, latched and read system timer unit 0 (esp_timer's counter, 16 ticks/us), and resumed, with the Mac's clock read before and after the halt (`ms`, 22 ms apart). The board's wall clock is `ts - uptime_ms` of its last reading (boot time, by its own clock) plus that counter. Result: **0.13 s behind the Mac** (-147 to -125 ms). The Mac is within 2 ms of time.apple.com, pool.ntp.org, time.google.com and time.cloudflare.com. Slightly behind is what SNTP without delay compensation gives (`SNTP_COMP_ROUNDTRIP 0` in IDF 5.4.2): the clock is set to the server's send time, so it's late by the one-way delay.
- **So the server stamps the board's POSTs about 4.2 s early.** It isn't the board: 01's lag held at -3.9 to -4.4 s from 01:09 to 02:13, across a reboot at about 02:01 (new SNTP sync, new TLS connection).
- **The canary's route is different:** the Mac is on its own network (10.57.30.x), not the phone's hotspot, so its POSTs don't travel the SIM's path. Most likely the Edge host that the SIM's traffic reaches has a clock about 4 s slow. Not confirmed: that host can't be seen from here.
- Earlier runs' p50 lag: A +1.3 s, B -1.0, C -3.2, D -1.8; so that offset has moved over the evening, by about 5 s.
- esp32c6-02's +174 s is separate: JTAG profiling (above) stalled its timer for about 3 minutes in all; it's corrected at its next SNTP sync.
- Delivery isn't affected: duplicates, late readings and gaps are decided by seq, not time.
- **Re-checked at 02:31–02:40 MST, after both boards rebooted and re-synced:**
  - 01's clock read over JTAG again (boot 48; `bench/raw/clock/openocd_2.log`): 0.21 s behind the Mac.
  - The ingest function's own clock, from the Mac: four duplicate canary POSTs (seq 161 resent; they show as 4 duplicates on `sim-canary`) bracket the reply's `server_ts` against the Mac's send and receive times. The clock is between 0.6 s behind and 0.3 s ahead of the Mac each time.
  - esp32c6-02, fresh boot 3 and its own SNTP sync: lag -4.38, -4.29, -4.37 s, the same as 01.
  - So both boards' clocks are right, and the ingest function's clock is right as reached from the Mac's network, yet readings over the SIM are stamped about 4.5 s before they were taken. The remaining explanation is a different Edge host on the SIM's route, with a clock about 4.5 s slow. Test to confirm: put the Mac on the phone's hotspot and repeat the `server_ts` bracket.
- **Confirmed over the SIM (02:41 MST):** the Mac joined the phone's hotspot (172.20.10.4, public IP AS63440 TELNYX LLC; NTP over that path still within 5 ms). The same four-POST `server_ts` bracket (canary seq 170 resent: 4 more duplicates) put the ingest function's clock **4.5 to 6.1 s behind the Mac**, every time (tightest: -4.66 to -6.03 s), against within 0.6 s from the Mac's own network minutes earlier. The ingest hostname resolved to 153.116.17.2 over the SIM, and to 66.93.176.101 from the Mac's own network (CenturyLink, AS209): two different front ends. The platform's invocation records (`telnyx-edge logs telemnyx-ingest --type invocations`, `bench/raw/pipeline/ingest_invocations.json`) name the region: matched by timestamp to the function's own log lines (within 7 ms), all 151 board POSTs from 08:15 to 09:48 UTC ran in **us-east-2**, and 93 of 99 canary POSTs from the Mac's network in **us-west-1**; the other 6 canary POSTs, in us-east-2, are the ones sent while the Mac was on the hotspot. So the Edge region that serves traffic from the Telnyx SIM has a clock about 5 s slow, and the boards' -4.3 s is that offset plus about 0.5 s of real delivery time. A question for Telnyx. The Mac's traffic over the SIM during the test was a few KB, plus the canary's POSTs while it ran there.

---

## SIM poller gap, 12-10 23:13 to 12-11 02:06 MST

`bench/sim_poll.py` held its CSV open for the whole run. At 23:13 MST the file was replaced on disk (a git operation rewrote `bench/raw/cadence/sim_samples.csv`), and from then on the poller wrote to the old, unlinked file (`lsof`: inode 305133368, 255,695 B, against 305553221 on disk). Those rows are lost; the file couldn't be reopened by its ID.

- The poller's console log has every change it saw in the gap: one, `62.913580 → 62.914153 MB` (+573 B), first seen at 00:55:20 MST. The restarted poller's first row has `updated_at` 07:55:08Z (00:55:08 MST) for it. So the gap holds only one of the usual small steps, and the A–D traffic still hadn't appeared at 02:06 MST.
- Fix: the poller now opens the CSV for each row, so a replaced file is picked up at the next sample. Restarted at 02:06 MST.

---

## CPU profile over USB-JTAG, fresh vs keep-alive (2026-12-11, 01:49–01:56 MST)

On esp32c6-02, with no reflash: OpenOCD (ESP-IDF's `openocd-esp32` v0.12.0-esp32-20250422, `board/esp32c6-builtin.cfg`, bound to 02 by its USB serial) ran `profile <s>`, which halts the core, reads the PC and resumes, about 29 times a second. `tools/pc_profile.py` maps the logged PCs to functions from the app ELF and the C6 ROM ELF. Raw logs: `bench/raw/profile/`.

- **Firmware match first:** `mdw 0x420c0020 60` on the board read the app descriptor `fbc60e4-dirty`, built Dec 10 2026 23:40:44, IDF v5.4.2: the same as `firmware/build/telemnyx.elf`. (Board 01 runs `cb18295-dirty`, whose ELF isn't on disk, so it wasn't profiled; it's also the demo board.)
- **Config** through KV `config/device/esp32c6-02`, as in the benchmark: 10 s keep-alive (ver 1, 3), 10 s fresh (ver 2); put back to 60 s keep-alive (ver 4) afterwards.

| Run | Window | Samples | Readings | CPU busy | TLS and crypto |
|---|---|---|---|---|---|
| keep-alive | 60 s | 1,743 | 3 | 2.5% | 0.06% of all |
| fresh | 120 s | 3,475 | 5 | **10.7%** | **7.34% of all, 68.5% of busy** |
| keep-alive | 120 s | 3,487 | 5 | 2.7% | 0.03% of all |

- Fresh, top busy functions: `mbedtls_mpi_core_mla` 96, `mpi_hal_wait_op_complete` 31, `mbedtls_mpi_cmp_mpi` 16, `mbedtls_mpi_core_sub` 15, `mbedtls_mpi_core_bitlen` 14, `mpi_hal_read_result_hw_op` 12: the handshake's big-number arithmetic, partly in software and partly on the MPI accelerator.
- Keep-alive's busy time is housekeeping: flash polling, timers, the watchdog, the LED driver (RMT), the tick hook, Wi-Fi.
- **Sampling slows the board's clock:** each halt stalls the system timer, so 02 sent about 5 readings per 120 s at a 10 s interval, instead of 12. Which code runs doesn't change, so the shares hold, and both 120 s runs had the same number of readings, so busy share compares per reading. Absolute CPU time per POST isn't measured.
- OpenOCD's own `gmon.out` was unusable (a broken address range, and gprof can't find ESP-IDF's code sections), hence the PC-log route.

---

## The `@telnyx/opencode` install line (2026-12-09)

The npm page for `@telnyx/opencode` 0.1.6 ([friction-opencode-npm-install-line.png](evidence/friction-opencode-npm-install-line.png))
gives the install command as `opencode plugin @telnyx/opencode`, which is missing the `add` subcommand. The
working command is `opencode plugin add @telnyx/opencode`. See FRICTION.md.

---

## The board stopped posting while its serial capture was closed (2026-12-10, 21:56 MST)

The last lines of the capture (`thursday-soak.log`, which isn't committed) during benchmark run D (10 s, new
connection per POST):

```
I (2984553) uplink: POST done. seq=5008-5008 count=1 mode=0 hs=y rtt_ms=3380 status=200 tx_body=229 rx_body=102
I (2984554) uplink: Batch result. accepted=1 late=0 duplicate=0 rejected=0 kept=0 alert=y
I (2987918) telemnyx_pir: PIR motion. motion_count=1 immediate=y
I (2987971) telemnyx: Reading stored. seq=5009 trigger=motion ts_synced=true temp_c=33.45 rh_pct=14.5 pressure_hpa=838.7 motion_count=1 queue_depth=0
I (2988910) esp-x509-crt-bundle: Certificate validated
```

- The backend received seq 5009, then nothing more. At 22:07 the query API showed `highest_seq 5009, last_seen_s 668`.
- The board's LEDs were still running.
- The capture file was last written at 21:56, the same moment the readings stopped.
- **First guess, now ruled out:** with the console on the USB port, log writes might block when no host is reading, stalling every task that logs. The board was reset at about 22:10 before this could be tested with `idf.py monitor --no-reset`. But the capture of the restarted run D (`firmware/thursday-soak2.log`) stopped at 23:06, and the board kept posting without it: it applied cfg_ver 8 at about 23:08 and kept sending. So a closed capture doesn't stall the board. **The cause of the 21:56 stop is unknown.**
- Run D was restarted from scratch at 22:21. The partial run is kept in `bench/raw/D-aborted/`.
