# BENCHMARK

<!-- Claims marked "check" are interpretations drafted for the owner to confirm or rewrite. -->

## 1. Question

Cellular data is the main running cost of a connected sensor, yet the bytes a device actually uses on the air are rarely measured. A reading in this project is a 228B JSON body, but every request also carries HTTP headers, TLS records, TCP/IP headers and, depending on how the connection is managed, a full TLS handshake. For anyone building on Telnyx, where data is billed per MB, the difference between the payload and the bytes on the air decides the bill.

This benchmark asks: **how many bytes does one device use per reading, and what does that cost per device per month, when reporting every N seconds over a Telnyx SIM? How much does the TLS connection strategy change this?**

In short, a reading every 60s cost 9,255B on the air when each POST opened a fresh TLS connection, and 2,421B when one connection was kept alive: a reduction of 74%. At 10s the reduction was 81%. With keep-alive at 60s, one device uses around 105MB a month, approximately $7.98 at Telnyx's US pricing if its volume tiers apply per SIM (§7).

## 2. Setup and environment

All measurements were taken with a single device in one location, using a consumer phone as the modem. The ESP32-C6 has no cellular radio, so it reaches the network over Wi-Fi through an iPhone Personal Hotspot, with the iPhone's Telnyx eSIM providing the LTE link. Table 1 details the configuration.

Table 1: Device, network and phone configuration.

| Item | Configuration |
|---|---|
| Device | ESP32-C6 with BME280 and PIR (README §2), ESP-IDF v5.4.2. Firmware git SHA per run in `bench/raw/<run>/meta.json` |
| Path | ESP32 → Wi-Fi → iPhone Personal Hotspot → Telnyx eSIM on LTE → Telnyx Edge Compute (`telemnyx-ingest`) |
| Radio (`bench/raw/0/environment.json`) | LTE band B66, 10MHz, EARFCN 66986, PCI 324, RSRP −98dBm, RSRQ −15dB, SNR 12.4dB. Each run's start reading is in its `meta.json` (run A: −96/−12/B66) |
| Network | PLMN 310 410 (AT&T). The Telnyx portal lists all usage under AT&T; iOS Field Test showed the carrier label "TIM" |
| Location and phone | Denver, CO. iPhone 17 Pro, iOS 27.0.1 |
| One POST with one reading (serial log) | `tx_body=228 rx_body=100`, body bytes only. A response carrying a config change is around 146B |
| Signing | HMAC-SHA256 in the `X-Signature` header, so it adds header bytes, not body bytes |

Two connection strategies were compared. With `conn_mode 0` (fresh), the device opens a new TCP connection and performs a full TLS handshake for every POST. With `conn_mode 1` (keep-alive), it holds one persistent connection and reuses it for every POST, reconnecting only when the server or the network closes it. Both are set remotely, with no reflash (§5).

The phone was prepared to keep its own traffic to a minimum: a fresh setup with no apps installed, cellular data turned off for every service that allows it, and both Low Data Mode and Low Power Mode on. Despite this, the phone's own traffic proved to be the largest user of the SIM by far (§4).

## 3. What is measured, and how

The key metric in this benchmark is the number of bytes on the air per reading sent, measured in bytes (B). In a theoretically perfect implementation, this would equal the request and response bodies, around 330B per reading. In practice every reading also carries headers, TLS records and TCP/IP overhead, and with a fresh connection a TCP and TLS handshake as well. Three sources of byte counts were available, each with different coverage:

- **(a) SIM counter:** `current_billing_period_consumed_data` from the Telnyx Wireless API (`GET /v2/sim_cards/{id}`). `run.py` samples it every 60s during a run, and `bench/sim_poll.py` samples it every 30s, continuously, into `bench/raw/cadence/sim_samples.csv`. It counts **everything on the SIM**: the board, the iPhone's own background traffic, TLS, TCP/IP, DNS and NTP.
- **(b) Device-side bytes:** one `POST done.` line per request in the serial log, recording the seq range, `hs` (y if a TLS handshake took place), `rtt_ms`, `status`, `tx_body` and `rx_body`. These are **HTTP body bytes only**, and they are exact for every POST, which the per-POST percentiles require.
- **(c) iOS hotspot counter for "espressif":** Settings → Cellular → Personal Hotspot, read by hand at the start and end of each run. It counts only the board's traffic, at the IP level, to around two significant figures (e.g. "1.49 MB").

Counting at the application layer on the device was a deliberate choice for this setup. The board's link is Wi-Fi to the phone, so a counter on the board can only ever observe the Wi-Fi side, never the cellular link that is billed. The wire-level measurements therefore come from outside the board: the hotspot counter for each run, and the SIM total for everything. IP-level byte counters on the board, through lwIP's interface statistics, would be the next step for per-POST wire bytes; they were not attempted, as ESP-IDF does not expose them as a simple setting.

We initially intended the SIM counter to be the primary measure. Its behaviour (§4) made that impossible for individual runs, so **the hotspot counter became the primary measure per run**, with device-side bytes used for per-POST distributions and the SIM total intended as a cross-check across all runs. It had not caught up with the runs by the time of writing, so that cross-check was not made.

Two further metrics were recorded. **Delivery** is taken from the backend's per-device counters (`/devices/{id}`) at the start and end of each run, as delivered / (delivered + new gaps). **Round-trip time (RTT)** is measured on the device, from the start of a POST to the parsed response, and reported as p50/p95/p99 per run.

## 4. Finding: the SIM counter lags by hours and updates in lumps

We expected the SIM counter to be close to live, so that each run's bytes could be read from its start and end values. This was not the case. The counter lags the traffic by many hours and updates in occasional lumps, which means that back-to-back runs of one to two hours cannot each be read from it. All times below are MST, from the poller sampling every 30s.

The counter reports MB to 6 decimal places, a resolution of 1B if MB means 10⁶B. Telnyx does not state whether MB means 10⁶ or 2²⁰ bytes; `analyze.py` assumes 10⁶.

On the evening of 12-09 the board posted through the hotspot, yet the counter barely moved. Between 18:10 and 19:57 it moved once, by 573B at 18:32, while the board's own body bytes in that window came to tens of KB. With the board then switched off overnight (run 0, 12-09 21:31 to 12-10 07:31), the counter continued to make small steps every one to two hours, as shown in Table 2.

Table 2: SIM counter updates with the board off.

| `updated_at` | Change |
|---|---|
| 12-09 18:32 | +573B |
| 12-09 20:33 | +573B |
| 12-09 22:33 / 22:34 / 22:35 | +509 / +656 / +573B |
| 12-10 00:37 | +573B |
| 12-10 02:39 | +573B |
| 12-10 04:41 | +573B |
| 12-10 06:43 | +2,245B |
| 12-10 08:45 | +573B |
| 12-10 10:47 | +573B |
| 12-10 12:49 | +573B |
| 12-10 14:50 | +573B |

The 573B step repeats almost exactly every two hours. This is likely a periodic session or keep-alive event on the iPhone's data connection, though we have not verified it.

At **05:44 on 12-10 the counter jumped by 2,338,328B (2.34MB) in a single update**, while the board had been off since 21:31 the previous evening. This is consistent with the previous evening's board traffic arriving around 10–12 hours late. For comparison, the iPhone's hotspot counter for "espressif" showed 1.49MB by then. The difference of around 0.85MB likely includes the iPhone's own traffic over the same period, and may also reflect overhead the hotspot counter does not count, or differences in when each counter was reset. As run 0's window contains this lump, run 0 cannot serve as the idle baseline as intended. The usable baseline is instead the small steps: around 573B every two hours, or approximately 7KB a day.

A second, much larger lump was not the board. At **17:44:09 on 12-10, during run A, the counter jumped by 50,230,752B (50.2MB)**. The board's hotspot counter moved only from 1.51 to 2.38MB over the whole of run A, and the laptop was not on the hotspot. Before and after, the counter made only its usual 573B steps (16:52 and 18:53).

The iPhone's own count (Settings → Cellular, 20:29 MST on 12-10) explains where most of the SIM's data went. The phone recorded **144MB** in the current period, all of it roaming and so all over the Telnyx eSIM. Of this, **System Services accounted for 140MB**, while all apps together used under 2MB. Despite a fresh phone, Low Data Mode and per-app cellular disabled, iOS itself used almost all of the SIM's data. Table 3 shows the System Services breakdown at 20:35 MST.

Table 3: iOS System Services data use.

| Service | Used |
|---|---|
| Messaging Services | 82.9MB |
| Security Services | 25.5MB |
| User Education | 8.05MB |
| DNS Services | 7.75MB |
| General | 3.16MB |
| Software Updates | 2.45MB |
| 8 others | each under 1.6MB |

Messaging Services is the largest share, and its cause is unknown. The phone has no Apple ID and iMessage was never set up, so it is not iCloud message sync. Which service produced the 50MB lump during run A is also unknown, as iOS reports totals per service rather than timestamps.

Telnyx's counter showed 62.9MB against the phone's 144MB. Either more of the phone's traffic was still in transit through the lag, or the two periods begin on different days. The counter had still not reflected the A–D runs by 02:47 MST on 12-11, around 3.5h after run D ended: its last change was a 573B step at 00:55 MST (`bench/raw/cadence/sim_samples.csv`). We therefore stopped waiting for it, and the results below rest on the hotspot and device-side counts. As a precaution, the SIM group's data limit was raised from 200MB to 512MB on 2026-12-10, so that iOS downloads could not cut the SIM off before the demo.

The consequence for the method is that each run's bytes must come from a source that sees only the board, in real time. Section 5 describes how the runs were measured as a result.

## 5. Method (as run)

Each run follows the same procedure, driven by `bench/run.py` with one config file per run:

1. `run.py` writes `{ver, interval_s, conn_mode}` to the KV key `config/device/esp32c6-01`. The board receives it in its next POST response, applies it and saves it, so no reflash is needed between configurations.
2. The run only starts when a reading arrives carrying the new `cfg_ver`, which confirms the change took effect before measurement begins.
3. `run.py` prompts for the hotspot counter and the iOS Field Test values at the start, samples the SIM counter every 60s and the device's backend counters throughout, and prompts for the hotspot counter again at the end.
4. `analyze.py` then parses the serial log for the run's window and computes the results.

```sh
for r in A B C D; do python3 bench/run.py --config bench/configs/$r.toml || break; done
python3 bench/analyze.py --run A --serial thursday-soak.log --telnyx-tiers   # once per run; D: --serial firmware/thursday-soak2.log
```

Output goes to `bench/raw/<run>/`: `meta.json`, `sim_samples.csv` and `device_snapshots.jsonl` from `run.py`, and `device_posts.jsonl` and `results.json` from `analyze.py`. All raw data is committed. Table 4 lists the runs.

Table 4: Benchmark runs.

| Run | Interval | Connection | Planned | Actual start → end (MST) |
|---|---|---|---|---|
| 0 | board off | baseline | 10 hours | 12-09 21:31 → 12-10 07:31 (contains the lump, §4) |
| A | 60s | 0 (fresh) | 90 minutes | 12-10 16:45 → 18:15 |
| B | 60s | 1 (keep-alive) | 90 minutes | 12-10 18:32 → 20:02 |
| C | 10s | 1 (keep-alive) | 45 minutes | 12-10 20:28 → 21:13 |
| D | 10s | 0 (fresh) | 45 minutes | 12-10 22:21 → 23:06 (restarted; see below) |

Runs were shortened from the planned 2 hours and 1 hour to fit before the feature freeze.

**Bytes per reading** are calculated as the change in the hotspot counter over the run, divided by the number of readings sent. Readings sent includes any the backend rejected, as they still crossed the air. iOS rounds the counter to 0.01MB, so each run's total carries an uncertainty of ±10KB, or ±0.04–0.11KB per reading. We had planned to convert device-side bytes into real bytes using a ratio calibrated against the SIM total; as the hotspot counter isolates the board, it was used directly, and the SIM counter is retained only as a cross-check (§6).

Several events during the runs affect the results, all recorded in the serial logs and the backend's counters:

- **Run A: the backend rejected 47 of 94 readings**, seqs 4229–4278, between 17:08 and 17:53 MST. The board received HTTP 200 for each and removed them from its queue, so they were lost. Only interval readings were rejected; motion readings and a retried batch in the same window were accepted. The reason was included in each response, but the board does not log it, and the backend's per-reading log lines had aged out of `telnyx-edge logs` (newest 250 lines only) by the time this was noticed. **The cause is unknown.** No readings were rejected in runs B, C or D (around 640 readings).
- **Run A: 15 of 107 POSTs failed** with network errors and were retried, so run A made 1.14 POSTs per reading against 1.00 for run D. This accounts for most of run A's higher bytes per reading compared with run D at the same connection mode; per POST, the two are around 8.1KB and 7.8KB.
- **Run C: the board reset at around 21:06 MST** when the laptop it was powered from was moved (USB power; possibly a grounding problem on the table). One interval reading was missed, and the new boot added one Wi-Fi join, NTP sync and TLS handshake, a few KB of run C's 410KB. Seq jumped from 4666 to 4700, as it does on every boot (the device resumes at its saved seq ceiling), so run C's seq range is wider than its 273 readings.
- **Run D: the first attempt was abandoned** after the board stopped posting at 21:56 MST (EVIDENCE.md, "the 21:56 board stall"). Its partial data is kept in `bench/raw/D-aborted/` and not used. Run D was repeated from 22:21 MST.

A third mode, TLS session resumption (`conn_mode 2`), was planned but **not built for lack of time**; firmware time went to the soak crash (FIRMWARE-GATE) and to remote configuration, which these runs depend on. In future work we aim to add it as a further configuration in `bench/configs/` and compare it against runs A and D. It opens a new TCP connection per POST, but avoids most of the full handshake and keeps no idle connection open.

## 6. Results

Table 5 shows delivery and latency for each run, and Table 6 the bytes observed on the air. Both are taken from each run's `bench/raw/<run>/results.json`, and can be regenerated with the `analyze.py` command in §5.

Table 5: Delivery, body sizes and round-trip time per run.

| Run | Interval, mode | Readings sent / delivered | POSTs (failed) | Handshake share | Request body B, p50 / p95 / p99 | Response body B, p50 / p95 / p99 | RTT ms, p50 / p95 / p99 |
|---|---|---|---|---|---|---|---|
| A | 60s, fresh | 94 / 47 (47 rejected, §5) | 107 (15) | 0.869 | 228 / 229 / 453 | 102 / 186 / 186 | 3,665 / 6,049 / 10,741 |
| B | 60s, keep-alive | 95 / 95 | 102 (8) | 0.029 | 229 / 231 / 231 | 100 / 100 / 100 | 1,877 / 2,515 / 9,029 |
| C | 10s, keep-alive | 273 / 273 | 271 (0) | 0.004 | 230 / 230 / 230 | 100 / 100 / 100 | 1,745 / 2,235 / 3,595 |
| D | 10s, fresh | 274 / 274 | 275 (3) | 1.000 | 229 / 229 / 229 | 102 / 102 / 102 | 3,438 / 4,582 / 5,013 |

Readings sent are interval readings plus motion-triggered readings: A 89 + 5, B 90 + 5, C 269 + 4 (one missed in the reset, §5), D 270 + 4. RTT covers successful POSTs only. Run A's 186B responses are the 47 rejections, and its 453B request is a two-reading retry. Run C has fewer POSTs than readings as a few POSTs carried two readings.

Table 6: Bytes on the air, from the hotspot counter for "espressif" (±10KB per run from iOS rounding).

| Run | Interval, mode | Hotspot total | Bytes per reading sent | Bytes per POST | Body bytes per reading | Hotspot ÷ body | POSTs per reading |
|---|---|---|---|---|---|---|---|
| A | 60s, fresh | 1.51 → 2.38MB = 870KB | **9,255 ± 106** | 8,131 | 406 | 22.8 | 1.14 |
| B | 60s, keep-alive | 2.38 → 2.61MB = 230KB | **2,421 ± 105** | 2,255 | 350 | 6.9 | 1.07 |
| C | 10s, keep-alive | 2.61 → 3.02MB = 410KB | **1,502 ± 37** | 1,513 | 329 | 4.6 | 0.99 |
| D | 10s, fresh | 4.80 → 6.94MB = 2,140KB | **7,810 ± 37** | 7,782 | 334 | 23.4 | 1.00 |

### Discussion

Keep-alive significantly reduced the cost of each reading at both intervals. At 60s, a reading cost 2,421B with keep-alive against 9,255B with a fresh connection, a reduction of 74%. At 10s the reduction was 81%, from 7,810B to 1,502B. The difference per POST was largely consistent across intervals, at 5,876B and 6,269B respectively, which is in line with the cost of a TCP connection and full TLS handshake on every request. As the request and response bodies came to around 330B per reading in every run, the body accounts for under 5% of the bytes sent with a fresh connection, and 15–22% with keep-alive.

Keep-alive held the connection open at 60s. The handshake share for run B was 0.029, so only 3 in every 100 POSTs required a new handshake, indicating that idle connections were rarely closed by the server or the carrier's NAT over a 60s gap. Latency also favoured keep-alive, with a median round trip of 1.7–1.9s against 3.4–3.7s for a fresh connection. The tail is less clear-cut: run B's p99 of 9.0s is close to run A's 10.7s, which is likely to reflect the occasional reconnection after a failed POST rather than the steady state.

Keep-alive at 60s cost 919B more per reading than at 10s (2,421B against 1,502B). This is likely traffic that flows while the connection is idle, such as TCP keep-alives and the occasional reconnection, spread across fewer readings at the longer interval. We were unable to capture packets to confirm this due to limitations of the eSIM/iPhone setup. Run A's figure is inflated by retries: 15 of 107 POSTs failed and were retried, giving 1.14 POSTs per reading. Per POST, runs A and D are comparable at 8.1KB and 7.8KB, so the interval itself has little effect on the cost of a fresh connection.

The three byte sources differ by large factors. Across runs A–D the hotspot counter recorded 3.65MB against 253KB of body bytes, a ratio of 14.5, ranging from 4.6 with keep-alive at 10s to 23.4 with a fresh connection at 10s. Body bytes are therefore a poor estimate of cost on their own, and the gap widens with every handshake. The SIM counter could not be compared for the same window, as it had not reflected the runs by the time of writing (§4). It would in any case include the phone's own traffic, such as the 50.2MB lump in run A's window.

### Key observations

- Keep-alive reduced bytes per reading by 74% at 60s and 81% at 10s.
- A fresh TLS connection costs around 6KB per POST, regardless of interval.
- The connection survived 60s idle gaps: 3% of POSTs needed a new handshake.
- The JSON body is 4–22% of what is actually sent; the transport dominates.
- The SIM counter cannot attribute bytes to short runs; the hotspot counter can.

### Time through the pipeline

After cost, the next question a developer asks is how long a reading takes to be seen. We broke the median time from a reading being taken to it appearing on the dashboard into its stages, at a 60s interval. Figure 1 and Table 7 show the result. The round-trip times are the board's own, from runs A and B (Table 5). The ingest function's time is from the platform's invocation records for the boards' POSTs on 12-11 (n=154). The delay from storing a reading to sending it is from the board's serial log (n=282), and the dashboard's fetch time is from 20 timed refreshes with the demo's 5 devices (`bench/dashboard_timing.py`). The data is in `bench/raw/pipeline/`, and `python3 bench/pipeline_figure.py` regenerates the figure and the table.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/figures/pipeline-latency-dark.svg">
  <img alt="Median time per stage from a reading being taken to it showing on the dashboard: keep-alive 9.6s in total, fresh connection 11.4s" src="docs/figures/pipeline-latency-light.svg">
</picture>

Figure 1: Median time per stage, from a reading being taken to it showing on the dashboard, at 60s.

Table 7: Median time per stage, at 60s.

| Stage | Keep-alive | Fresh connection |
|---|---|---|
| Board: reading stored to POST started | 0.01s | 0.01s |
| Board to Edge: Wi-Fi, LTE, internet | 0.47s | 2.26s |
| Ingest function: KV, HMAC, actor | 0.94s | 0.94s |
| Dashboard: wait for its next refresh (average) | 5.00s | 5.00s |
| Dashboard: fetch from the query API | 3.17s | 3.17s |
| **Total, to the dashboard** | **9.6s** | **11.4s** |

A reading is stored in its device's actor, and so can be read through the query API, around 1.4s after it is taken with keep-alive, and 3.2s with a fresh connection. The handshake accounts for the whole difference, as the ingest function takes the same time in both modes. Most of the 9.6s to the dashboard is spent in the dashboard itself: half of its 10s refresh interval on average, and 3.17s to fetch, which is dominated by the query API's KV and actor reads (FRICTION). This stage grows with the fleet: with the demo's 7 devices, an hour later, the first draw took a median of 10.0s, and 7 of 20 refreshes waited more than 15s for `/metrics` (`bench/raw/dashboard/`). The dashboard now waits up to 30s rather than 15s; ARCHITECTURE's 10,000-device section describes the fix, with each actor pushing a summary instead of `/metrics` reading every actor.

The board measures only the full round trip, so the split into two network legs assumes they are equal; with a fresh connection, the reply leg is taken to be the same as with keep-alive, and the rest is the connection, the handshake and the request. The ingest lag provides a cross-check. Its median for esp32c6-01 is −4.18s, against an ingest clock that runs 4.66–6.03s slow on the SIM's route (EVIDENCE), so the true time from a reading to the ingest function is between 0.5s and 1.9s. This is consistent with 0.47s on the network plus part of the function's 0.94s. The round-trip times (12-10) and the function times (12-11) come from different days, and the function times are from one region, us-east-2, which serves all of the SIM's traffic.

## 7. Cost per device per month

Prices were taken from [telnyx.com/pricing/iot-data-plans](https://telnyx.com/pricing/iot-data-plans) on 2026-12-10. Data is pay-as-you-go for the United States (Zone 1), tiered by volume as shown in Table 8.

Table 8: Telnyx US IoT data pricing.

| Tier | Volume | Price per MB |
|---|---|---|
| 1 | up to 100MB | $0.0780 |
| 2 | 100–500MB | $0.0390 |
| 3 | 500MB–2GB | $0.0195 |
| 4 | 2–5GB | $0.0150 |
| 5 | 5GB+ | not captured |

The Tier 1 price agrees with the bill. The Telnyx portal's Data usage view for Dec 3–9 shows 9.48MB used and $0.71 spent, or $0.075/MB; the small difference is probably due to usage reports that lag. Telnyx does not state whether the tiers count per SIM or across the account. One device stays within Tier 1 either way, but at 10,000 devices the fleet's combined volume falls in Tier 5 if tiers are account-wide.

Monthly volume is calculated as MB/month = bytes per reading × (86,400 / interval) × 30 / 10⁶, and cost as MB/month × price per MB. Before measurement, the body bytes alone (228 + 100 = 328B per reading) suggested around 14MB a month at 60s, or approximately $1.10 at Tier 1. The measured figure for keep-alive at 60s is 7.4 times that. Table 9 prices the measured bytes per reading from §6, **assuming the tiers apply per SIM per month** (unconfirmed); `analyze.py --telnyx-tiers` prints the same figures.

Table 9: Projected data use and cost per device.

| Interval | Mode | Bytes per reading (from) | MB/day | MB/month | $/device/month | Days to the 512MB group limit |
|---|---|---|---|---|---|---|
| 60s | fresh | 9,255 (A) | 13.3 | 400 | $19.49 | 38 |
| 60s | keep-alive | 2,421 (B) | 3.5 | 105 | **$7.98** | 147 |
| 10s | fresh | 7,810 (D) | 67.5 | 2,024 | $53.02 | 7.6 |
| 10s | keep-alive | 1,502 (C) | 13.0 | 389 | $19.08 | 39 |
| 5s | keep-alive (projected from C) | 1,502 (C) | 26.0 | 779 | $28.83 | 20 |
| 5s | fresh (projected from D) | 7,810 (D) | 135.0 | 4,049 | $83.38 | 3.8 |

The 5s rows reuse the 10s bytes per reading, as nothing was measured at 5s. Fresh connections at 5s are doubtful in any case, as run D's RTT p99 is 5.0s. At a flat Tier 1 price ($0.078/MB) the 60s keep-alive device would cost $8.16 a month; the tiers only begin to matter above 100MB a month.

Keep-alive should be used at every interval: it costs nothing to enable and removes three quarters of the data. The interval is then a decision for the application. At 60s with keep-alive, one device costs around $8 a month in data and lasts 147 days on the 512MB group limit, which is why the demo runs that configuration (`cfg_ver` 8).

### Platform cost, burn rate, and 10,000 devices

Data is not the only cost: every POST also uses Edge Compute. Prices and measurements are recorded in EVIDENCE.md ("Telnyx Edge Compute pricing and our usage"); a month is taken as 30 days.

Each POST is one function request, 3 KV reads (the device record, `config/alerts` and `config/device/{id}`) and one actor call. At 60s that amounts to 43,200 requests and 129,600 KV reads a month for one device, around 1.2% of the free requests and 1.3% of the free KV reads.

Our current compute cost is **$0**. Everything falls within the free allowances: 3.6M requests and 36M CPU-ms a month for functions, and 10M KV reads and 1M lists. Table 10 shows the request volume per function.

Table 10: Function requests per month (12-11).

| Function | Who calls it | Requests per month | Share of the free 3.6M |
|---|---|---|---|
| `telemnyx-ingest` | esp32c6-01 at 60s; esp32c6-02 and `sim-canary` the same while running | 43,200 per device, up to 129,600 | up to 3.6% |
| `telemnyx-query` | Almost all from the dashboard: `/metrics` plus one request per device every 10s while it is open (4 with 3 devices, 8 with the demo's 7; fewer when a refresh takes longer than 10s) | at most 34,560 a day with 3 devices, around 1.04M a month if left open; 69,120 and 2.07M with 7 | at most around 29% with 3 devices, 58% with 7, per open dashboard |

CPU time is not reported anywhere. Requests take 0.9–1.5s of wall time, but most of this is spent waiting on KV and the actor; even at a pessimistic 20ms of CPU each, 1.2M requests would use around 24M ms, within the free 36M. Each ingest POST makes 3 KV reads, and each `/metrics` refresh makes a KV list plus one read per device; with a dashboard open all month that comes to around 259,000 lists (a quarter of the free 1M) and a few million reads (under the free 10M). Actor storage is around 20KB per device, or approximately 0.1MB for 5 actors. It has no published price, and even at KV's storage rate it would round to $0. The account balance was unchanged at $46.62 on 12-11, confirming nothing had been charged for compute.

**Data is the only real cost.** The board at 60s with keep-alive uses 3.49MB a day (run B), $0.27 a day at Tier 1. The SIM counter shows 62.9MB this period, most of it the iPhone's own traffic (§4), around $4.91 at Tier 1 if billed per SIM. The portal showed $0.71 spent for Dec 3–9, and no new charges had posted by 00:30 MST on 12-11.

Table 11 scales the 60s keep-alive configuration to 10,000 devices, as asked in the brief's Q&A.

Table 11: 10,000 devices at 60s with keep-alive.

| Item | Volume per month | Cost per month |
|---|---|---|
| Function requests | 432M | $89.96 |
| KV reads (3 per POST) | 1,296M | $450.10 |
| Function CPU time | unknown per request | $30–$120 if 5–20ms of CPU per request (an assumption). Upper bound $5,582 if CPU were the whole 923ms wall time (it is not: most of that is waiting) |
| KV storage, writes | around 2MB of device records; writes only from tools | $0 (free tier) |
| Stateful Actors | 10,000 actors, around 20KB each | no published price |
| **Cellular data** | 104.6MB × 10,000 = 1,045,900MB (around 1.05TB) | **$79,800** if tiers are per SIM ($7.98 each). **At most $15,711** if tiers are account-wide: $97.65 for the first 5GB, then at most $0.015/MB (Tier 5's price was not captured, so this is an upper bound) |

At this scale **data is 96–99% of the bill**. Compute without CPU comes to around $540 a month, and KV reads are most of it. The cheapest backend saving is to cache `config/alerts` and `config/device/{id}` in function memory for a few seconds, reducing KV reads from 3 to around 1 per POST and saving approximately $300 a month (ARCHITECTURE.md, "At 10,000 devices"). Reconnection bursts do not change these totals; they move the same requests closer together, and batches of up to 20 readings per POST make them fewer, if anything.

Table 12 compares reporting every 5s with every 60s, the brief's other Q&A question. The 5s bytes per reading are taken from run C at 10s.

Table 12: 5s against 60s reporting, 10,000 devices.

| Item | 60s | 5s | Change |
|---|---|---|---|
| Function requests | 432M, $89.96 | 5,184M, $1,087.88 | ×12 |
| KV reads | 1,296M, $450.10 | 15,552M, $5,439.70 | ×12 |
| CPU at 5–20ms per request | $30–$120 | $362–$1,451 | ×12 |
| Data per device | 104.6MB | 778.5MB | ×7.4 (keep-alive costs less per reading at short intervals: 1,502 against 2,421B) |
| Data, per-SIM tiers | $79,800 | $288,300 | ×3.6 (more of it falls in cheaper tiers) |
| Data, account-wide tiers | ≤ $15,711 | ≤ $116,802 | ×7.4 |
| SIM group limit (512MB) | lasts 147 days | lasts 20 days | |

Compute scales with the number of requests, ×12, while data scales by only ×7.4, as keep-alive spreads its idle overhead over more readings at shorter intervals. Battery life was **not measured**: the boards are USB-powered and stay on Wi-Fi between readings, so there is no battery figure to scale. At 5s the board sends 12 times as many POSTs, and each keep-alive POST keeps the link active for its round trip (p50 1.7s, run C). That is around a third of the time at 5s, against around 3% at 60s.

The processing cost of each connection strategy was measured instead, by sampling the CPU's program counter over the ESP32-C6's built-in USB-JTAG on a second board running the same firmware (`tools/pc_profile.py`, raw samples in `bench/raw/profile/`). At a 10s interval and the same reading rate, the CPU was busy 10.7% of the time with a fresh connection against 2.7% with keep-alive, around four times the processing per reading. With a fresh connection, 69% of the busy time was spent in the TLS handshake's big-number arithmetic (`mbedtls_mpi_core_mla` and the hardware MPI accelerator); with keep-alive, TLS accounted for 0.03% of all samples. CPU time is not battery life, as the radio is likely to dominate the power draw, but it indicates that keep-alive saves processing as well as data.

## 8. Threats to validity

- **The SIM counter's delay and lumps** (§4). The counter cannot attribute bytes to individual runs. We therefore measured each run with the hotspot counter. The SIM total was meant as a cross-check for the whole A–D block, but it had not reflected the runs 3.5h after they ended, so the hotspot counter is unchecked against Telnyx's own count.
- **The iPhone's own traffic shares the SIM, and it was the largest user by far.** We minimised it with a fresh phone, no apps, cellular data disabled per app, and Low Data Mode plus Low Power Mode. Even so, iOS System Services used around 140MB, including one 50MB lump during run A (§4), and the SIM counter cannot separate this from the device's traffic. This is why each run's bytes come from the hotspot's per-client counter for "espressif", which counts only the board. A real deployment would use a modem rather than a phone, and would not face this problem.
- **Device-side bytes are body only.** Headers, TLS, TCP/IP, DNS, NTP and the boot-time `ipinfo.io` lookup are not counted, so device-side bytes are used only for per-POST distributions, never for cost.
- **The hotspot counter's resolution** is around two significant figures, read by hand. We report the resulting ±10KB per run alongside every bytes-per-reading figure.
- **DNS may not be counted against the board.** The iPhone's hotspot resolves DNS for its clients, so the board's lookups may be counted under the phone's "DNS Services" (7.75MB in the period, §4) rather than under "espressif". Runs A and D open a new connection for every POST, so if anything the hotspot counter slightly undercounts those runs. We cannot split the 7.75MB between the board and the phone.
- **Idle keep-alive connections** could have been closed by the server or the carrier's NAT at 60s intervals, which would make mode 1 behave like mode 0. Rather than assume this, we measured it with the handshake share: 0.029 for run B (§6).
- **Run A lost 47 readings to backend rejections of unknown cause** (§5). Its bytes per reading are calculated over readings sent, not delivered, so the rejections do not inflate the figure, but the retries do (1.14 POSTs per reading).
- **One device, one location, one network type.** The link is LTE through an iPhone hotspot, not LTE-M or NB-IoT, where both the overheads and the pricing differ.
- **Short runs:** 45–90 minutes each, back to back, on one evening. Variation between days or cell conditions is not captured.
- **The response size changed during development**, from 146B to 100B once configuration was only sent when needed. All of runs A–D use the final backend (`ingest_build` in `meta.json`).

## 9. Reproducing this

All raw data is in `bench/raw/`, and `analyze.py` regenerates every table above from it. To repeat the runs with your own board and SIM:

1. Set up the backend, provision a device and flash it (README §3.1–3.3). Any phone hotspot or modem on a Telnyx SIM will do; note it in your results, as overheads may differ.
2. Record the environment at the start: the hotspot counter for the board, and the serving cell (iOS Field Test or the modem's equivalent).
3. Run each configuration with `python3 bench/run.py --config bench/configs/<run>.toml`. It sets the interval and connection mode remotely, waits for the board to confirm the new `cfg_ver`, and prompts for the hotspot counter at the start and end.
4. Capture the board's serial log for the run's window, then run `python3 bench/analyze.py --run <run> --serial <log> --telnyx-tiers`.
5. Optionally, run `python3 bench/sim_poll.py --sim <sim_card_id> --every 30 --out <csv>` in the background to observe the SIM counter's lag yourself.
6. Compare your `results.json` against ours, together with the environment: RAT, signal, interval, connection mode and modem. This is also our answer to "your delivery numbers don't match mine": everything needed to compare is in the repo.
