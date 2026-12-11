# ARCHITECTURE

How the backend is built on Telnyx Edge Compute, and why. The firmware side is in the README and
`docs/FIRMWARE-GATE.md`.

## Backend decisions (owner + agent, 2026-12-09)

| # | Question (handoff 6, agenda) | Decision | Why |
|---|---|---|---|
| 1 | Language | **TypeScript** for the Edge functions and the Device actor. **Python** for the simulator, benchmark harness and analysis, and tools. | Stateful Actors are written as TypeScript classes only, with no REST fallback ([Bindings: from other languages](https://developers.telnyx.com/docs/edge-compute/runtime/bindings.md)). The KV, actor and Telnyx API bindings are TypeScript-only too. Python reaches KV over REST, which is what the laptop-side tools need anyway. |
| 2 | Layout | **Two functions sharing the Device actor.** `ingest` owns the actor class and serves `POST /ingest`. `query` declares the same actor `type` under its own binding, ships no class, and serves `GET /devices/:id` and `GET /metrics`. Both serve `GET /healthz`. | Matches the brief: the actor is reached from the ingest path and the query path. Read and write paths deploy separately ([Shared Actors](https://developers.telnyx.com/docs/edge-compute/stateful-actors/shared-actors.md)). |
| 3 | Device secrets | KV, `device/{id}` → `{sim_card_id, keys: {k1, k2?}, active_kid}`. Rotation: add `k2`, switch the device's `key_id` (NVS), remove `k1`. | Ingest looks up a key per device on every request; Edge secrets are org-wide environment variables, not a per-device table. |
| 4 | Read access | `/devices/:id` and `/metrics` are **public**. Their output has no keys, no signatures and no Telnyx API data beyond SIM status and data used. | Simplest for the demo; anyone judging can `curl` them. |
| 5 | Wire contract | **No changes.** The firmware already sends handoff 5.4 readings and parses the 6.1 response (`results`, `alert`, `server_ts`, optional `cfg`). | Firmware gate built against it; fixtures in `schema/`. |
| 6 | `/metrics` | Fan out to the Device actors of known devices (from KV `device/*`). | Fine for one board plus simulated devices. The 10,000-device answer is below. |
| 7 | Remote config | `cfg` in the ingest response, from KV `config/device/{id}`. The benchmark harness switches runs by writing that key. | Firmware already applies and persists it (`runtime_cfg`); no reflash between runs. |

### API credentials

- **Functions:** the `[telnyx]` binding. One-time `telnyx-edge bindings create` provisions an org
  credential with platform-generated tokens. No key in code, config, repo or logs.
- **CLI:** `telnyx-edge auth login` (browser OAuth).
- **Laptop tools** (provisioning `device/{id}` in KV, the benchmark harness, the demo's SIM disable):
  `TELNYX_API_KEY` in `.env`, which is git-ignored. A key made for this project, revoked after the demo.

### Possible hardening (not planned for the demo)

- **Sign ingest responses** with the device key (an HMAC over the response body in a header), and have
  the firmware check it before applying `cfg` or `alert`. Today TLS with certificate checks is the
  only guard on the reply. This would change the wire contract (firmware and backend together).

## Components

```
ESP32-C6 ── Wi-Fi ── iPhone hotspot ── Telnyx eSIM (LTE) ── internet
                                                                │  HTTPS POST /ingest (HMAC-signed batch)
                                                                ▼
                                        ┌──────────── ingest function (owns Device) ─────────────┐
                                        │ size cap → device lookup (KV) → HMAC → parse → schema   │
                                        │ → one call to Device actor → response (+ cfg from KV)   │
                                        └───────────────────────┬─────────────────────────────────┘
                                                                │ idFromName(device_id)
                                                     ┌──────────▼──────────┐   alarm: silent device
                                                     │   Device actor      │──► SIM status (Telnyx API)
                                                     │ seq window, alerts, │
                                                     │ counters, lag       │
                                                     └──────────▲──────────┘
                                                                │ same actor type, own binding
                                        ┌───────────────────────┴─────────────────────────────────┐
                                        │ query function: GET /devices/:id, GET /metrics           │
                                        └─────────────────────────────────────────────────────────┘
KV (one namespace, both functions): device/{id}, config/alerts, config/device/{id}, sim/{sim_card_id}
```

## Why a Function, an Actor or KV

| Piece | Primitive | Why this one |
|---|---|---|
| `POST /ingest` | **Function** | Stateless per request: size cap, key lookup, HMAC check, schema check. It scales out with traffic and holds nothing between requests. Any instance can serve any device. |
| `GET /devices/:id`, `GET /metrics` | **Function** (a second one) | Deploys separately from the write path, so a query change can't break ingest. It reads the same actors through a shared-actor binding. |
| Per-device state: the seq window, alert state, counters, lag | **Stateful Actor**, one per device (`idFromName(device_id)`) | Deduplication and alerts are read-modify-write on one device's history. The actor runs one call at a time per device, so two batches for the same device can't race, and there are no locks or compare-and-swap loops. Its storage is strongly consistent, which KV isn't. |
| Silent-device watchdog | **Actor alarm** | Each batch pushes the device's own alarm back. If the alarm fires, the device really did go quiet. There's no cron job scanning every device. |
| Device registry (key, `sim_card_id`), alert thresholds, per-device remote config | **KV** | Read on every request and written rarely, by tools rather than by the device. It changes without a redeploy, and both functions share one namespace. Eventual consistency is fine for these (see key rotation below). |
| SIM status cache | **KV**, `sim/{id}`, 60 s | Keeps the Telnyx API off the ingest path, and lets the alarm and `/devices/:id` share one fetch. |

**What would be wrong:**
- **Counters or seq windows in KV:** two concurrent batches lose updates. And because KV is eventually consistent, a duplicate check could read stale data.
- **Device keys in the actor:** ingest would need an actor call before it could reject an unauthenticated request. KV lets bad requests fail before they touch per-device state.

## At 10,000 devices

At one reading a minute, that's about 170 requests/s on average, plus reconnect bursts after a carrier or region outage, when devices drain their queues in batches of up to 20.

| Part | Holds up? | What changes |
|---|---|---|
| Ingest function | **Yes.** It's stateless and scales out. | Each request does one round of three KV reads in parallel, about 500 KV reads/s. That's fine. `config/alerts` is the same for everyone and could be cached in function memory for a few seconds. |
| Device actors | **Yes.** One per device, each with about 20 KB of state (a seen-set of up to 1,024 seqs plus 60 readings). | Each device is only one request a minute, so serializing per device costs nothing. Actors are independent, so load spreads across them. |
| Watchdog alarms | **Per device, yes.** A correlated outage is the problem. | If a carrier or region drops, thousands of alarms fire within the same `silent_after_s`, and each one calls the SIM API. Add a fleet-level check: if more than N% of devices go silent within a minute, raise one "network or ingest" incident instead of thousands of device alerts. |
| SIM status | **No, as written.** One Telnyx API call per device per minute while a device is being looked at or is silent. | A scheduled job lists SIMs in bulk (`GET /v2/sim_cards`, paged, or by SIM group) into KV every few minutes. The alarm and the query path read only KV. Use the data-limit settings on SIM groups to cap runaway usage, rather than polling to catch it. |
| `/metrics` fan-out | **No.** One request means a KV list plus 10,000 KV reads and 10,000 actor calls. | Each actor writes a small summary (status, last seen, rates) to KV when its status changes. Then `/metrics` reads one aggregate kept by a fleet actor, or a few sharded ones. Or take fleet metrics from the logs: `telnyx-edge log-export` to a metrics backend. `/devices/:id` stays as it is: one actor call. |
| Logs | **Too many.** One line per reading is about 14 million lines/day. | One line per batch with outcome counts. Keep full per-reading lines only for anything not `accepted` (duplicate, late, rejected), and for auth failures. |
| KV registry and key rotation | **Yes.** | KV is eventually consistent, so a new key may not be visible everywhere at once. The rotation procedure already covers this: the device starts using `k2` only after both keys are in KV. Provisioning 10,000 devices needs a bulk import in place of `provision.py device` one at a time. |
| Cost | **Data dominates.** BENCHMARK.md §7, "Platform cost, burn rate, and 10,000 devices" | At 60 s: about $540 a month of Edge Compute (requests and KV reads; CPU not measurable, $30–$120 if 5–20 ms per request; actors have no published price), against $15,711 (account-wide tiers, upper bound) to $79,800 (per-SIM tiers) of cellular data. Whether Telnyx's volume tiers count per SIM or per account is the biggest single unknown. |
