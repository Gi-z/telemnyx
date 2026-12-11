# BENCHMARK

> **How to use this file.** It's a scaffold for you to rewrite in your own words.
> - Blocks like this one say **what the section needs**. Delete them once you've written it.
> - **Facts** are verified numbers you can quote. Each one points to its raw data.
> - `TODO(you)` marks things only you know, or that only exist after the runs.
> - The brief weights the benchmark at about a third of the grade. Judges look for:
>   - a clear question;
>   - a method someone else could repeat;
>   - raw data in the repo;
>   - percentiles, not averages;
>   - honest threats to validity, including results that don't flatter us.

## 1. Question

> **Write:** the question in one or two sentences, and why someone building on Telnyx cares.
> Suggested framing: "How many bytes per day does one device use, and what does it cost per device per month, to report every N seconds over a Telnyx SIM? How much does the TLS connection strategy change that?"
> Optionally, one line on the answer, written last.

## 2. Setup and environment

> **Write:** what was measured and where, so someone else could repeat it. A table works well.

**Facts:**
- **Device:** ESP32-C6, BME280 and PIR (README §2). ESP-IDF v5.4.2. The firmware git SHA for each run is in `bench/raw/<run>/meta.json`.
- **Path:** ESP32 → Wi-Fi → iPhone Personal Hotspot → Telnyx eSIM on LTE → Telnyx Edge Compute (`telemnyx-ingest`).
- **Radio** (`bench/raw/0/environment.json`): LTE band B66, 10 MHz, EARFCN 66986, PCI 324, RSRP −98 dBm, RSRQ −15 dB, SNR 12.4 dB. Each run's start reading is in its `meta.json` (run A: −96/−12/B66).
- **Network:** PLMN 310 410, which is AT&T. The Telnyx portal lists all usage under AT&T; iOS Field Test showed the carrier label "TIM".
- **One POST with one reading** (serial log): `tx_body=228 rx_body=100`, both body bytes only. A response that carries a config change is about 146 B.
- **Signing:** HMAC-SHA256 in the `X-Signature` header, so it adds header bytes, not body bytes.
- **Connection modes:**
  - `conn_mode 0`: a new TCP connection and full TLS handshake per POST.
  - `conn_mode 1`: keep-alive on one persistent connection, reconnecting when the server closes it.
- **Location and phone:** Denver, CO. iPhone 17 Pro, iOS 27.0.1.
- **Phone traffic kept to a minimum:**
  - a fresh setup with no apps installed;
  - cellular data turned off for every service that allows it;
  - Low Data Mode and Low Power Mode on.

## 3. What is measured, and how

> **Write:** the three byte sources and what each one does and doesn't include. Then say which one you trust for what. This changed after §4, so say that too.

**Facts:**
- **(a) SIM counter.** `current_billing_period_consumed_data` from the Telnyx Wireless API (`GET /v2/sim_cards/{id}`).
  - `run.py` samples it every 60 s during a run.
  - `bench/sim_poll.py` samples it every 30 s, continuously, into `bench/raw/cadence/sim_samples.csv`.
  - It counts **everything on the SIM**: the board, the iPhone's own background traffic, TLS, TCP/IP, DNS and NTP.
- **(b) Device-side bytes.** One `POST done.` line per request in the serial log: seq range, `hs` (y if a TLS handshake happened), `rtt_ms`, `status`, `tx_body`, `rx_body`.
  - These are **HTTP body bytes only**. HTTP headers, TLS records and handshakes, TCP/IP, DNS and NTP come on top.
  - **App-layer counting is a deliberate choice** that fits the iPhone-hotspot setup.
    - The board's link is Wi-Fi to the phone, so a counter on the board can only ever see the Wi-Fi side, never the cellular link that's billed.
    - The wire-level checks come from outside the board: (c) the hotspot counter, which counts IP-level bytes per run, and (a) the SIM total, which counts everything.
    - App-layer bytes are exact for every POST, which is what the per-POST percentiles need.
    - IP-level byte counters on the board, through lwIP's interface statistics, are the next step for per-POST wire bytes. They weren't tried: ESP-IDF doesn't expose them as a simple setting.
- **(c) iOS hotspot counter for "espressif".** Settings → Cellular → Personal Hotspot, read by hand at the start and end of each run. It counts only the board's traffic, at the IP level, with only about two significant figures (e.g. "1.49 MB").
- **Delivery:** from the backend's per-device counters (`/devices/{id}`) at the start and end of the run: delivered / (delivered + new gaps).
- **RTT:** device-measured, from the start of the POST to the parsed response. p50/p95/p99 per run.

## 4. Finding: the SIM counter lags by hours and updates in lumps

> **Write:** this is the most interesting methodology result, so tell it as a finding:
> 1. What you expected: a near-live counter.
> 2. What you saw (facts below).
> 3. What it means: back-to-back 1–2 h runs can't each be read from the SIM counter.
> 4. How you changed the method (§5).
>
> A small chart of the counter over time would help. Data: `bench/raw/cadence/sim_samples.csv`.

**Facts** (all times MST; poller every 30 s):
- **Resolution:** 6 decimal places of MB, so 1 byte if MB = 10⁶ B. Telnyx doesn't say whether MB means 10⁶ or 2²⁰ bytes; `analyze.py` assumes 10⁶.
- **The board posted through the hotspot on the evening of 12-09, but the counter barely moved that evening.** From 18:10 to 19:57 it moved once: +573 B at 18:32. The board's own body bytes in that window were tens of KB.
- **Board off overnight (run 0, 12-09 21:31 to 12-10 07:31):** small steps every 1–2 hours.

  | `updated_at` | Change |
  |---|---|
  | 12-09 18:32 | +573 B |
  | 12-09 20:33 | +573 B |
  | 12-09 22:33 / 22:34 / 22:35 | +509 / +656 / +573 B |
  | 12-10 00:37 | +573 B |
  | 12-10 02:39 | +573 B |
  | 12-10 04:41 | +573 B |
  | 12-10 06:43 | +2,245 B |
  | 12-10 08:45 | +573 B |
  | 12-10 10:47 | +573 B |
  | 12-10 12:49 | +573 B |
  | 12-10 14:50 | +573 B |

  - The +573 B step repeats almost exactly. `TODO(you)`: one plausible explanation is a periodic session or keep-alive event on the iPhone's data line, but we haven't verified it.
- **The lump:** at **05:44 on 12-10 the counter jumped +2,338,328 B (+2.34 MB) in one update**, while the board had been off since 21:31 the evening before. That is the previous evening's board traffic arriving roughly 10–12 hours late.
  - For comparison, the iPhone's hotspot counter for "espressif" showed 1.49 MB by then.
  - `TODO(you)`: what you make of 2.34 vs 1.49 MB. Candidates:
    - the iPhone's own traffic in the same period;
    - TLS/TCP overhead the hotspot counter doesn't count;
    - the hotspot counter's rounding or reset point.
- **The run 0 window contains the lump**, so run 0 can't serve as the idle baseline as-is. The usable baseline is the small steps: about 573 B every ~2 h, roughly 7 KB/day.
- **A second, much bigger lump that wasn't the board:** at **17:44:09 on 12-10, +50,230,752 B (+50.2 MB) in one update**, during run A.
  - The board's hotspot counter moved only 1.51 → 2.38 MB in the whole of run A.
  - The laptop wasn't on the hotspot.
  - Before and after, the counter only made its usual +573 B steps (16:52, 18:53).
- **The iPhone's own count** (Settings → Cellular, 20:29 MST on 12-10):
  - **144 MB** in the current period, all of it roaming, so all over the Telnyx eSIM.
  - **System Services 140 MB.** All apps together came to under 2 MB.
  - So iOS itself used almost all the SIM's data, despite a fresh phone, Low Data Mode and per-app cellular off.
  - **The System Services breakdown** (20:35 MST):

    | Service | Used |
    |---|---|
    | Messaging Services | 82.9 MB |
    | Security Services | 25.5 MB |
    | User Education | 8.05 MB |
    | DNS Services | 7.75 MB |
    | General | 3.16 MB |
    | Software Updates | 2.45 MB |
    | 8 others | each under 1.6 MB |

  - Messaging Services is the largest share. Its cause is **unknown**: the phone has no Apple ID and iMessage was never set up, so it isn't iCloud message sync. Which of these services made the 50 MB lump during run A also isn't known, because iOS gives totals per service, not timestamps.
  - `TODO(you)`: anything you switched off in Settings → Apps → Messages (iMessage, RCS, MMS), and whether usage kept growing afterwards.
- **Telnyx's counter showed 62.9 MB against the phone's 144 MB.** Either more of the phone's traffic is still on its way through the lag, or the two periods start on different days. `TODO(after the runs)`: the counter's value on Friday morning.
- **Consequence:** the SIM group's data limit was raised from 200 MB to 512 MB on 2026-12-10, so iOS downloads couldn't cut the SIM off before the demo.
- `TODO(after the runs)`: when tonight's A–D traffic shows up in the counter, and how big that lump is.

## 5. Method (as run)

> **Write:** the procedure in order, so it can be repeated. Mention that configs switch remotely with no reflash. Then say how per-run bytes are worked out, given §4:
> - each run's own bytes come from **(b) device-side** and **(c) hotspot**;
> - the **SIM total** for the whole A–D block gives the overhead ratio between real cellular bytes and app-layer bytes;
> - that ratio turns each run's device-side bytes into estimated real bytes.

**Facts:**
```sh
for r in A B C D; do python3 bench/run.py --config bench/configs/$r.toml || break; done
python3 bench/analyze.py --run A --serial thursday-soak.log --telnyx-tiers   # once per run; D: --serial firmware/thursday-soak2.log
```
- `run.py` writes `{ver, interval_s, conn_mode}` to KV `config/device/esp32c6-01`. The board gets it in its next POST response, applies it and saves it.
- The run only starts when a reading arrives carrying the new `cfg_ver`, so the change is confirmed before measuring starts.
- Output goes to `bench/raw/<run>/`: `meta.json`, `sim_samples.csv`, `device_snapshots.jsonl` and, from `analyze.py`, `device_posts.jsonl` and `results.json`. All raw data is committed.

| Run | Interval | Connection | Planned | Actual start → end (MST) |
|---|---|---|---|---|
| 0 | board off | baseline | 10 h | 12-09 21:31 → 12-10 07:31 (contains the lump, §4) |
| A | 60 s | 0 (fresh) | 90 min | 12-10 16:45 → 18:15 |
| B | 60 s | 1 (keep-alive) | 90 min | 12-10 18:32 → 20:02 |
| C | 10 s | 1 (keep-alive) | 45 min | 12-10 20:28 → 21:13 |
| D | 10 s | 0 (fresh) | 45 min | 12-10 22:21 → 23:06 (restarted; see below) |

- Runs were cut from the planned 2 h / 1 h to fit before the feature freeze.
- **Bytes per reading = the hotspot counter's change over the run ÷ readings sent** (`analyze.py`). Readings sent includes any the backend rejected, because they still went over the air. iOS rounds the counter to 0.01 MB, so each run's total is ±10 KB (±0.04–0.11 KB per reading). The SIM counter is only a cross-check (§4).
- **What happened during the runs** (all from the serial logs and the backend's counters):
  - **A: the backend rejected 47 of 94 readings**, seqs 4229–4278, 17:08–17:53 MST. The board got HTTP 200 for each and dropped them from its queue, so they're lost. Only interval readings were rejected; motion readings and a retried batch in the same window were accepted. The reason was in each response, but the board doesn't log it, and the backend's per-reading log lines had aged out of `telnyx-edge logs` (newest 250 lines only) by the time this was noticed. **Cause unknown.** No rejections in B, C or D (about 640 readings).
  - **A: 15 of 107 POSTs failed** (network errors) and were retried, so A made 1.14 POSTs per reading against D's 1.00. That explains most of A's higher bytes per reading than D's at the same connection mode: per POST they're about 8.1 and 7.8 KB.
  - **C: the board reset at about 21:06 MST** when the owner moved the laptop it was plugged into (USB power; possibly a grounding problem on the table). One interval reading was missed, and the new boot added one Wi-Fi join, NTP sync and TLS handshake, a few KB of C's 410 KB. Seq jumped 4666 → 4700, as every new boot does (it resumes at the saved seq ceiling), so C's seq range is wider than its 273 readings.
  - **D: the first attempt was abandoned** after the board stopped posting at 21:56 MST (EVIDENCE.md, "the 21:56 board stall"). Its partial data is in `bench/raw/D-aborted/` and isn't used. D was rerun from 22:21 MST.
- A third mode, TLS session resumption (`conn_mode 2`), was planned but **not built for lack of time**. Firmware time went to the soak crash (see FIRMWARE-GATE) and to remote config, which these runs depend on.
  - It's the next experiment: a new TCP connection per POST, but without most of the full handshake, and with no idle connection to keep alive.
  - It would run with the same harness: one more config file in `bench/configs/`, compared against A and D.

## 6. Results

> **Write:** the table first, then 3–5 sentences on what it shows. Questions to answer:
> - How much does keep-alive save at 60 s and at 10 s?
> - Did keep-alive really keep the connection open at 60 s? The handshake share (`hs=y`) shows whether the server or the network closed idle connections.
> - How do the device-side, hotspot and SIM numbers compare?
>
> Use p50/p95/p99, not averages.

**Facts** (from each `bench/raw/<run>/results.json`; rerun with the `analyze.py` command in §5):

| Run | Interval, mode | Readings sent / delivered | POSTs (failed) | Handshake share | Request body B, p50 / p95 / p99 | Response body B, p50 / p95 / p99 | RTT ms, p50 / p95 / p99 |
|---|---|---|---|---|---|---|---|
| A | 60 s, fresh | 94 / 47 (47 rejected, §5) | 107 (15) | 0.869 | 228 / 229 / 453 | 102 / 186 / 186 | 3,665 / 6,049 / 10,741 |
| B | 60 s, keep-alive | 95 / 95 | 102 (8) | 0.029 | 229 / 231 / 231 | 100 / 100 / 100 | 1,877 / 2,515 / 9,029 |
| C | 10 s, keep-alive | 273 / 273 | 271 (0) | 0.004 | 230 / 230 / 230 | 100 / 100 / 100 | 1,745 / 2,235 / 3,595 |
| D | 10 s, fresh | 274 / 274 | 275 (3) | 1.000 | 229 / 229 / 229 | 102 / 102 / 102 | 3,438 / 4,582 / 5,013 |

- Sent = interval readings + motion-triggered readings: A 89 + 5, B 90 + 5, C 269 + 4 (one missed in the reset, §5), D 270 + 4.
- RTT is for successful POSTs only. A's 186 B responses are the 47 rejections; its 453 B request is a two-reading retry.
- C has fewer POSTs than readings because a few POSTs carried two readings.

**Bytes on the air** (hotspot counter for "espressif", ±10 KB per run from iOS rounding):

| Run | Interval, mode | Hotspot total | Bytes per reading sent | Bytes per POST | Body bytes per reading | Hotspot ÷ body | POSTs per reading |
|---|---|---|---|---|---|---|---|
| A | 60 s, fresh | 1.51 → 2.38 MB = 870 KB | **9,255 ± 106** | 8,131 | 406 | 22.8 | 1.14 |
| B | 60 s, keep-alive | 2.38 → 2.61 MB = 230 KB | **2,421 ± 105** | 2,255 | 350 | 6.9 | 1.07 |
| C | 10 s, keep-alive | 2.61 → 3.02 MB = 410 KB | **1,502 ± 37** | 1,513 | 329 | 4.6 | 0.99 |
| D | 10 s, fresh | 4.80 → 6.94 MB = 2,140 KB | **7,810 ± 37** | 7,782 | 334 | 23.4 | 1.00 |

Derived (no interpretation added):
- **Keep-alive vs fresh, per reading:** at 60 s 2,421 vs 9,255 B (**−74%**); at 10 s 1,502 vs 7,810 B (**−81%**).
- **Fresh minus keep-alive, per POST:** at 60 s 8,131 − 2,255 = 5,876 B; at 10 s 7,782 − 1,513 = 6,269 B.
- **Keep-alive at 60 s vs 10 s, per reading:** 2,421 vs 1,502 B, +919 B per reading at the longer interval.
- **Fresh at 60 s vs 10 s, per POST:** 8,131 vs 7,782 B. A's higher per-reading figure mostly comes from its retries (1.14 POSTs per reading).
- **RTT p50:** fresh 3.4–3.7 s, keep-alive 1.7–1.9 s.

Calibration: hotspot total for A–D = 3.65 MB; body total = 253 KB (ratio 14.5). SIM counter for the same window = `TODO(Friday morning)`: it hadn't caught up at 23:12 MST on 12-10 (last update 22:54:22 MST). It's expected to show about 3.65 MB plus the phone's own traffic; run A's window already holds the phone's 50.2 MB lump (§4).

## 7. Cost per device per month

> **Write:**
> 1. The price you used, with the link and the date you looked it up.
> 2. The projection table.
> 3. One or two sentences on what interval and mode you'd recommend, and why.
>
> The 5 s vs 60 s comparison will likely come up in Q&A, so keep it here.

**Facts:**
- **Price** ([telnyx.com/pricing/iot-data-plans](https://telnyx.com/pricing/iot-data-plans), read 2026-12-10). Pay-as-you-go, United States (Zone 1), tiered by volume:

  | Tier | Volume | Price per MB |
  |---|---|---|
  | 1 | up to 100 MB | $0.0780 |
  | 2 | 100–500 MB | $0.0390 |
  | 3 | 500 MB–2 GB | $0.0195 |
  | 4 | 2–5 GB | $0.0150 |
  | 5 | 5 GB+ | `TODO(you)` |

- **Checked against the bill:** the Telnyx portal's Data usage view (Dec 3–9) shows 9.48 MB used and $0.71 spent. That works out to $0.075/MB, close to Tier 1's $0.078; the small gap is probably because the spend comes from usage reports that lag.
- `TODO(you)`: whether the tiers count per SIM or across the account. One device stays in Tier 1, but at 10,000 devices the whole fleet's volume falls in Tier 5 if tiers are account-wide.
- **Formula:** MB/month = bytes per reading × (86,400 / interval_s) × 30 / 10⁶. Then $/month = MB/month × price per MB.
- **Lower bound from body bytes only, before measurement:**
  - Keep-alive at 60 s: 228 + 100 = 328 B per reading → 1,440 readings/day → **472 KB/day, about 14 MB/month, about $1.10/month at Tier 1**.
  - At 5 s: 12 times that, **about 170 MB/month**, close to the 200 MB group limit we started with, before any overhead. With per-SIM tiers that's 100 MB × $0.078 + 70 MB × $0.039 ≈ **$10.50/month**.
  - Replace these with the measured real bytes per reading.
- `analyze.py` prints projections at 5, 10 and 60 s for each run.

Measured bytes per reading from §6, priced with the tiers above **assuming they apply per SIM per month** (unconfirmed, see above). `analyze.py --telnyx-tiers` prints the same numbers.

| Interval | Mode | Bytes per reading (from) | MB/day | MB/month | $/device/month | Days to the 512 MB group limit |
|---|---|---|---|---|---|---|
| 60 s | fresh | 9,255 (A) | 13.3 | 400 | $19.49 | 38 |
| 60 s | keep-alive | 2,421 (B) | 3.5 | 105 | **$7.98** | 147 |
| 10 s | fresh | 7,810 (D) | 67.5 | 2,024 | $53.02 | 7.6 |
| 10 s | keep-alive | 1,502 (C) | 13.0 | 389 | $19.08 | 39 |
| 5 s | keep-alive (projected from C) | 1,502 (C) | 26.0 | 779 | $28.83 | 20 |
| 5 s | fresh (projected from D) | 7,810 (D) | 135.0 | 4,049 | $83.38 | 3.8 |

- The 5 s rows reuse the 10 s bytes per reading; nothing was measured at 5 s. Fresh at 5 s is doubtful anyway: D's RTT p99 is 5.0 s.
- At a flat Tier 1 price ($0.078/MB) the 60 s keep-alive device would be $8.16/month; the tiers only start to matter above 100 MB/month.
- Demo config is 60 s keep-alive (`cfg_ver` 8).

### Platform cost, burn rate, and 10,000 devices

**Facts** (prices and measurements in EVIDENCE.md, "Telnyx Edge Compute pricing and our usage"; month = 30 days):

**What one device costs the backend:** one POST per reading, and each POST is one function request, 3 KV reads (device record, `config/alerts`, `config/device/{id}`) and one actor call. At 60 s that's 43,200 requests and 129,600 KV reads a month: about 1.2% of the free requests and 1.3% of the free KV reads.

**Our burn rate now (12-11):**
- **Compute: $0.** Everything is inside the free allowances (3.6 M requests and 36 M CPU-ms a month for functions; 10 M KV reads, 1 M lists):

  | Function | Who calls it | Requests per month | Share of the free 3.6 M |
  |---|---|---|---|
  | `telemnyx-ingest` | esp32c6-01 at 60 s; esp32c6-02 and `sim-canary` the same while running | 43,200 per device, up to 129,600 | up to 3.6% |
  | `telemnyx-query` | Almost all Grafana: the local cache refreshes 2 URLs every 5 s while the dashboard is open, and stops within 2 minutes of closing it | 34,560 a day; about 1.04 M if left open all month | about 29% at most |

  - **CPU time** isn't reported anywhere. Requests take 0.9–1.5 s of wall time, but most of that is waiting on KV and the actor. Even at a pessimistic 20 ms of CPU each, 1.2 M requests would use about 24 M ms, inside the free 36 M.
  - **KV:** each ingest POST does 3 reads; each Grafana `/metrics` refresh does a KV list plus a read per device. If the dashboard stayed open all month that's about 518,000 lists (half the free 1 M) and a few million reads (under the free 10 M).
  - **Actor storage:** about 20 KB per device, 5 actors, about 0.1 MB. No published price; even at KV's storage rate it would round to $0.
  - The account balance was unchanged at $46.62 on 12-11, so nothing had been charged for compute.
- **Data: the only real cost.**
  - The board at 60 s with keep-alive: 3.49 MB a day (run B), $0.27 a day at Tier 1.
  - The SIM counter shows 62.9 MB this period, most of it the iPhone's own traffic (§4): about $4.91 at Tier 1 if billed per SIM.
  - The portal showed $0.71 spent for Dec 3–9. The balance is $46.62; no new charges had posted by 00:30 MST on 12-11.

**10,000 devices at 60 s, keep-alive** (the brief's Q&A question):

| Item | Volume per month | Cost per month |
|---|---|---|
| Function requests | 432 M | $89.96 |
| KV reads (3 per POST) | 1,296 M | $450.10 |
| Function CPU time | unknown per request | $30–$120 if 5–20 ms of CPU per request (an assumption). Upper bound $5,582 if CPU were the whole 923 ms wall time (it isn't: most of that is waiting). |
| KV storage, writes | about 2 MB of device records; writes only from tools | $0 (free tier) |
| Stateful Actors | 10,000 actors, about 20 KB each | no published price |
| **Cellular data** | 104.6 MB × 10,000 = 1,045,900 MB (about 1.05 TB) | **$79,800** if tiers are per SIM ($7.98 each). **At most $15,711** if tiers are account-wide: $97.65 for the first 5 GB, then at most $0.015/MB (Tier 5's price wasn't captured, so this is an upper bound). |

- **Data is 96–99% of the bill at this scale.** Compute without CPU is about $540 a month, and KV reads are most of it.
- **The cheapest backend fix:** cache `config/alerts` and `config/device/{id}` in function memory for a few seconds. That cuts KV reads from 3 to about 1 per POST, saving about $300 a month (ARCHITECTURE.md, "At 10,000 devices").
- **Reconnect bursts** don't change the totals; they move the same requests closer together (batches of up to 20 readings per POST make them fewer, if anything).

**5 s instead of 60 s, 10,000 devices** (the other Q&A question; 5 s bytes per reading taken from run C at 10 s):

| Item | 60 s | 5 s | Change |
|---|---|---|---|
| Function requests | 432 M, $89.96 | 5,184 M, $1,087.88 | ×12 |
| KV reads | 1,296 M, $450.10 | 15,552 M, $5,439.70 | ×12 |
| CPU at 5–20 ms per request | $30–$120 | $362–$1,451 | ×12 |
| Data per device | 104.6 MB | 778.5 MB | ×7.4 (keep-alive costs less per reading at short intervals: 1,502 vs 2,421 B) |
| Data, per-SIM tiers | $79,800 | $288,300 | ×3.6 (more of it falls in cheaper tiers) |
| Data, account-wide tiers | ≤ $15,711 | ≤ $116,802 | ×7.4 |
| SIM group limit (512 MB) | lasts 147 days | lasts 20 days | |

- **Battery: not measured.** The boards are USB-powered and stay on Wi-Fi between readings, so there's no battery number to scale. What we can say: at 5 s the board sends 12 times as many POSTs, and each keep-alive POST keeps the link active for its round trip (p50 1.7 s, run C). That's about a third of the time at 5 s, against about 3% at 60 s.

## 8. Threats to validity

> **Write:** each item in a sentence or two. For each, say what you did about it, or why you couldn't. Being honest scores better than looking clean.

- **The SIM counter's delay and lumps** (§4): per-run attribution relies on device-side and hotspot numbers, calibrated with a ratio from a single total.
- **The iPhone's own traffic shares the SIM, and it was the biggest user by far.** We kept it down with a fresh phone, no apps, cellular data off per app, and Low Data Mode plus Low Power Mode. Even so, iOS System Services used about 140 MB, including one 50 MB lump during run A (§4). The SIM counter can't separate that from the device's traffic. **That's why each run's real bytes come from the hotspot's per-client counter for "espressif",** which counts only the board. A real deployment would use a modem, not a phone, and wouldn't have this problem.
- **Device-side bytes are body only.** Headers, TLS, TCP/IP, DNS, NTP and the boot-time `ipinfo.io` lookup aren't counted.
- **The hotspot counter's resolution** is about 2 significant figures, read by hand.
- **DNS may not count against the board.** The iPhone's hotspot handles DNS for the devices connected to it, so the board's lookups may be counted under the phone's "DNS Services" (7.75 MB in the period, §4), not under "espressif". Runs A and D open a new connection for every POST, so if anything, the hotspot counter slightly *undercounts* those runs. We can't split the 7.75 MB between the board and the phone.
- **Idle keep-alive connections** may be closed by the server or carrier NAT at 60 s intervals. That would make mode 1 behave like mode 0. Measured by the handshake share, not assumed.
- **One device, one location, one network type.** LTE via an iPhone hotspot, not LTE-M or NB-IoT, where overheads and pricing differ.
- **Short runs:** 45–90 min, back to back, on one evening.
- **The response size changed during development:** 146 → 100 B once config was only sent when needed. All A–D runs use the final backend (`ingest_build` in `meta.json`).

## 9. Reproducing this

> **Write:** a short checklist for someone with their own board and SIM: what to set up and which commands to run. Mention that all raw data is in `bench/raw/`, and that `analyze.py` reruns from it. This also answers the "your delivery numbers don't match mine" Q&A question: here's everything needed to compare.
