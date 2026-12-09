# EVIDENCE — real output captured during the build

Each section is pasted serial output or a screenshot, with what it proves. Nothing here is edited
except where marked.

---

## M0 — data path over Telnyx (2026-12-09 UTC)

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
- The "London" wording is inherited. The clock is set to `GMT0`, so the time shown is UTC.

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
