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

## At 10,000 devices

_To be written with the backend: actors scale per device; the `/metrics` fan-out doesn't (move to
counters pushed to KV or log-based metrics); the KV device registry is fine; SIM API rate limits mean
caching SIM status._
