# BENCHMARK

**Question:** how many bytes per day does one device use, and what does that cost per device per month, at a given reading interval and connection mode?

> Draft, 2026-12-09. Runs 0 and A–D haven't happened yet. Results go in §5.

## 1. Setup

| | |
|---|---|
| Device | ESP32-C6 + BME280 + PIR (README hardware list), firmware git SHA per run in `meta.json` |
| Path | ESP32 → iPhone Personal Hotspot (Wi-Fi) → Telnyx eSIM (LTE) → Telnyx Edge Compute |
| Body | One JSON reading is about 215 bytes; signed with HMAC-SHA256 in a header |
| Backend | `telemnyx-ingest`; the response is about 100 bytes |
| Location, iPhone, iOS, RAT | Recorded per run in `meta.json` (Field Test Mode: RSRP/RSRQ, band) |

## 2. What is measured

- **Ground truth:** the SIM's `current_billing_period_consumed_data` from the Telnyx Wireless API (`GET /v2/sim_cards/{id}`). It is sampled every 60 s during a run (`sim_samples.csv`) and continuously by `bench/sim_poll.py` (`bench/raw/cadence/`).
- **Cross-check (a): device side.** One `POST done.` line per request from the firmware: seq range, `hs` (TLS handshake), `rtt_ms`, `status`, `tx_body`, `rx_body`. These are **application-layer body bytes only**; HTTP headers, TLS records, TCP/IP and handshakes come on top.
- **Cross-check (b): iOS hotspot counter.** The owner reads it before and after each run; `run.py` asks for it.
- **Delivery:** readings accepted or late, from the backend's per-device counters (`/devices/{id}`) at the start and end of the run.

## 3. How a run works

```sh
python bench/run.py --config bench/configs/A.toml          # writes bench/raw/A/
python bench/analyze.py --run A --serial <serial log> --baseline 0 --price-per-mb <USD>
```

1. `run.py` writes the run's `interval_s` and `conn_mode` to KV (`config/device/{id}`) with a new `ver`. The board picks it up from its next POST response. There is no reflash.
2. The run starts when the board's readings carry the new `cfg_ver`, which confirms it applied the change.
3. For `duration_min`, `run.py` samples the SIM counter every 60 s and the device's backend state every 5 min.
4. `analyze.py` takes the run's `POST done.` lines from the owner's serial log by seq range and saves them as `device_posts.jsonl`, which is committed. It then computes:
   - delivery rate;
   - per-POST body bytes and RTT, p50/p95/p99;
   - the TLS handshake share;
   - the SIM delta minus the baseline, per reading delivered;
   - projected MB/month and $/month at 5, 10 and 60 s and at the run's own interval.

| Run | interval_s | conn_mode | Duration |
|---|---|---|---|
| 0 | none (board off, hotspot on, iPhone in Low Data Mode) | baseline | overnight |
| A | 60 | 0, fresh connection per POST | 2 h |
| B | 60 | 1, keep-alive | 2 h |
| C | 10 | 1, keep-alive | 1 h |
| D | 10 | 0, fresh | 1 h |

## 4. The SIM counter: cadence and resolution

The handoff asked for this to be measured first, since it decides whether 1–2 h runs can be resolved at all.

- **Resolution:** 6 decimal places of MB, so 1 byte if Telnyx's MB is 10^6 bytes. Telnyx doesn't say whether MB means 10^6 or 2^20 bytes; `analyze.py` assumes 10^6.
- **Cadence, 2026-12-10 01:10Z to 02:57Z (`bench/raw/cadence/sim_samples.csv`, sampled every 30 s):**
  - The counter changed **once**: 10.331943 → 10.332516 MB at 01:32:43Z, which is +573 bytes. Its previous `updated_at` was 00:44:35Z.
  - In that window the board posted about once a minute through the hotspot. Each POST was roughly 300 body bytes plus headers and TLS, so the real traffic was tens of KB, far more than the 573 bytes the counter moved.
  - **The counter lags real usage, probably by an hour or more, and updates in batches.** Runs are therefore read with `--sim-csv bench/raw/cadence/sim_samples.csv --settle-min N`. That takes the end value N minutes after the run, once the counter has caught up, with the board off or the next run's share accounted for.
  - To be extended with the overnight data.

## 5. Results

_To fill from `analyze.py` output after the runs._

## 6. Threats to validity

- **iPhone background traffic** shares the SIM. It is mitigated by Low Data Mode, Background App Refresh off and iCloud off for cellular, then subtracted with run 0's rate. Anything that varies between nights isn't removed.
- **Counter lag and batching** (§4): attribution to a run is approximate when runs are back to back.
- **What the app-layer bytes leave out:**
  - DNS, NTP, TCP keep-alives and TLS session setup;
  - the one-off public-IP lookup (`ipinfo.io`) at each boot.

  The SIM delta includes all of these.
- **Keep-alive at long intervals:** the server or the carrier network may close idle connections, so `conn_mode 1` at 60 s may act like fresh connections. The `hs` share per run measures this.
- **One device, one location, one RAT:** LTE through an iPhone hotspot, not LTE-M or NB-IoT. Short runs.
