# HANDOFF: the simulator (for OpenCode)

**Audience:** the OpenCode agent building `simulator/`.
**Written:** 2026-12-09, by Claude Code, with the backend live.
**Owner:** giz. The demo is Friday 11:00 America/Denver.
**Feature freeze:** Thursday 22:00.

Read this whole file before writing code. Then read:
- `docs/STYLE.md` §9 (Python);
- `schema/telemetry.v1.schema.json`;
- `schema/fixtures/`;
- `backend/tools/provision.py`.

## 1. What it is for

The simulator is a fake device that speaks the same wire protocol as the ESP32 board: the same schema and HMAC signing. It has three jobs:

1. **Canary.** One reading every 60 s, forever, from the laptop's own internet connection. If the canary is healthy while the board is silent, ingest works and the problem is the device or its SIM. That's demo step 5.
2. **Edge cases on demand.** Duplicates, reordering, bursts, malformed input, clock skew and reboots, which are hard to produce with the real board.
3. **End-to-end tests.** `--assert` runs a scenario against the live backend and checks the device's counters afterwards.

## 2. Hard rules

- **Secrets:**
  - Never print, log or commit a device secret or the Telnyx API key.
  - Simulator keys live in `simulator/keys.json`, which is git-ignored. Check it's ignored before writing it.
  - Print keys redacted, as `provision.py` does.
- **Don't touch the real board or the shared config:**
  - Never write, delete or reuse `device/esp32c6-01`.
  - Never write `config/alerts` or `config/device/esp32c6-01`.
  - The simulator only creates and deletes `device/sim-*` records.
- **Stay inside `simulator/`:**
  - Don't change anything in `backend/`, `firmware/`, `_components/` or `schema/`.
  - If the backend looks wrong, write it in `simulator/NOTES.md` with the request and response, and keep going. Claude Code or the owner will fix it.
- **Style (STYLE.md §9):**
  - Python 3.12, double quotes, f-strings, type hints.
  - `argparse` in `main()`, with a help string on every argument and defaults spelled out in the help.
  - Short comments that say why. Little abstraction.
- **Dependencies:**
  - Use the standard library at runtime (`urllib.request`, `hmac`, `hashlib`, `json`, `unittest`), as `provision.py` does.
  - The only new dependency is `ruff`, pinned in `simulator/requirements-dev.txt`.
  - Ask the owner before adding anything else.
- **Git:** commit small and often, with clear messages, and say in each commit that OpenCode wrote it. Say which model too: the README must name the Telnyx-hosted models used. Don't push unless the owner says so.

## 3. The live backend

| What | Value |
|---|---|
| Ingest | `POST https://telemnyx-ingest-a868f254-6.telnyxcompute.com/ingest` |
| Query | `GET https://telemnyx-query-e4dfa6fb-8.telnyxcompute.com/devices/{id}` and `/metrics` |
| Health | `GET .../healthz` on either function: `{"ok":true,"build":"<git sha>"}` |
| KV | REST, through `Kv` in `backend/tools/provision.py`. Key characters allowed: `a-z A-Z 0-9 - _ / = .` (no colon). |

Make both URLs constants with `--ingest-url` and `--query-url` overrides.

### 3.1 Request

- **Headers:**
  - `Content-Type: application/json`
  - `X-Device-Id`: matches `^[a-z0-9-]{1,32}$`
  - `X-Key-Id`: matches `^[a-z0-9-]{1,16}$`
  - `X-Signature`: lowercase hex HMAC-SHA256 of the **exact body bytes sent**, keyed with the 32-byte secret decoded from 64 hex characters.
- **Body:**
  - A JSON array of 1–20 readings, at most 64 KB.
  - Send compact JSON (`separators=(",", ":")`) and sign the same bytes you send.
  - `schema/fixtures/hmac/vector-1.json` holds a key, body and signature. The unit tests must reproduce it.
- **Reading fields:** all required, `additionalProperties: false`. The schema is the authority.
  ```
  v=1, device_id, boot_id, seq, ts (ms, 0 when ts_synced is false), ts_synced, uptime_ms,
  temp_c, rh_pct, pressure_hpa, motion_count, wifi_rssi_dbm, queue_depth
  ```
  - `device_id` must equal `X-Device-Id`; otherwise that reading is rejected with `device_mismatch`.
  - Use a cold-room temperature by default, around 4 °C. The live alert threshold is 33 °C, so normal runs don't trip alerts.

### 3.2 Response

| Status | When | Counters |
|---|---|---|
| 200 | Body parsed | Every reading counted |
| 400 | Not JSON, or not 1–20 readings | No change |
| 401 | Unknown device or key id, bad headers, bad signature | No change |
| 413 | Over 64 KB | No change |

A 200 response looks like `schema/fixtures/response/mixed.json`:
```json
{"results":[{"seq":100,"outcome":"accepted"},{"seq":98,"outcome":"late"},
 {"seq":97,"outcome":"duplicate"},{"seq":101,"outcome":"rejected","reason":"temp_c out of range"}],
 "alert":false,"state":"ok","server_ts":1765242001456}
```
- `results` follow request order. A rejected reading that has no usable `seq` is counted but gets no result entry.
- `cfg` appears only when `config/device/{id}` exists. Ignore it.

### 3.3 Seq rules (per device, `backend/shared/logic.ts`)

- **seq > highest:** `accepted`. A jump within the same `boot_id` adds to `gaps`; a jump on a new `boot_id` doesn't.
- **seq already seen** (last 1024): `duplicate`.
- **seq ≤ highest − 1024:** `rejected`, reason `too_old`.
- **Otherwise:** `late`. Within the same boot it also takes 1 off `gaps`.
- **Schema failure:** `rejected` with the reason.

### 3.4 Query

`GET /devices/{id}` returns 404 if the device isn't in KV. Otherwise:
```
{"device_id", "device_health": {"status", "last_seen_s", "readings_per_min",
  "counters": {"accepted","late","duplicate","rejected","gaps"} | null, "duplicate_rate",
  "late_rate", "rejected_rate", "lag_ms": {"p50","p95","p99","samples"}, "alert", "highest_seq",
  "boot_id", "last_reading"}, "sim_health": {...}, "server_ts", "window"}
```
- The actor's state outlives the KV record. A re-provisioned `sim-01` keeps its old counters and highest seq.
- So **`--assert` compares counters before and after a run (deltas)**, never absolute values.
- A sim device should start its seq above the `highest_seq` it reports before the run (or at 1 if it reports `null`).
- The watchdog marks a device `silent` after 180 s without a batch. Expect that for sim devices after a run.

## 4. What to build

```
simulator/
  HANDOFF.md            this file
  sim.py                the CLI
  test_sim.py           unittest, no network
  requirements-dev.txt  ruff==<pinned>
  keys.json             git-ignored: {"sim-01": {"kid": "k1", "secret": "<64 hex>"}, ...}
  NOTES.md              backend problems found, if any
```

`sim.py` subcommands:

| Command | Does |
|---|---|
| `provision --device sim-01 [--device sim-02 ...]` | Generates a key (`secrets.token_hex(32)`), saves it to `keys.json` and writes `device/{id}` = `{"sim_card_id": "", "keys": {"k1": secret}, "active_kid": "k1"}`. Reuses an existing key. Use `Kv`, `read_env` and `kv_namespace_id` from `backend/tools/provision.py`: add `backend/tools` to `sys.path` and import them, don't copy them. |
| `remove --device sim-01` | Deletes `device/{id}` from KV (it drops off `/metrics`) and from `keys.json`. Refuses any id that doesn't start with `sim-`. |
| `run --device sim-01 --mode <mode> [options] [--assert]` | Runs one mode, prints one line per POST and a summary. |
| `canary [--device sim-canary] [--interval 60]` | `normal` forever, one reading per interval. Survives errors: logs them and keeps going. |

Modes for `run`. Defaults: `--count 10`, `--batch 5`.

| Mode | Sends | `--assert` checks (deltas) |
|---|---|---|
| `normal` | `count` readings in order, in batches | accepted +count, others +0 |
| `dup` | `normal`, then resends the last `--repeat 3` | accepted +count, duplicate +repeat |
| `reorder` | Shuffled within and across batches (fixed `--seed`) | accepted + late = count, duplicate +0, gaps back to its starting value |
| `burst` | `--offline-min 5` of readings at `--interval-s 60`, stamped as if they were taken offline (old `ts`), then sent in batches of 20 | accepted +n, lag p95 at least about offline-min × 60 s |
| `gap` | Skips `--skip 3` seqs, then sends them | gaps rises by skip and then returns; late +skip |
| `reboot` | `normal`, then a new `boot_id` with seq jumped by 100, as the firmware does | accepted +count, gaps +0 |
| `skew` | `ts` off by `--skew-s ±300`, plus some readings with `ts_synced=false, ts=0` | accepted +count |
| `malformed` | Five separate requests: not JSON (400); one reading breaking the schema (200, rejected); `device_id` ≠ header (200, rejected `device_mismatch`); wrong signature (401); unknown key id (401) | rejected +2, others +0, each status as listed |
| `too_old` | One reading with seq ≥ 1025 below the highest | rejected +1 with reason `too_old` |

Also:
- On each POST, check `results`: one entry per reading that has a seq, in the same order. A mismatch is a failure in `--assert`.
- `--assert` prints PASS or FAIL per check and exits 1 on any failure. That makes it an end-to-end test.
- Print timestamps in UTC. One line per POST: `seq range`, `status`, `rtt_ms`, the outcome counts.

## 5. Tests and checks (no network)

`python -m unittest simulator/test_sim.py`:
- signing reproduces `schema/fixtures/hmac/vector-1.json`;
- built readings validate against the schema (use `jsonschema` only if it's installed; CI installs `jsonschema==4.23.0` for `schema/validate.py`);
- `malformed` builds what it claims to;
- the seq planning for each mode produces the expected sequence.

`ruff check simulator` and `ruff format --check simulator` must pass, with a 99-column line length. Put the ruff config in `simulator/ruff.toml`.

## 6. Done means

1. `provision --device sim-01 --device sim-02 --device sim-canary` works, and `keys.json` is ignored by git.
2. `run --mode <each mode> --assert` passes against the live backend. Paste the summaries into `simulator/NOTES.md`.
3. The canary runs for 10 minutes, and `/metrics` shows `sim-canary` `ok` at about 1 reading/min.
4. Unit tests and ruff pass.
5. `remove` cleans up `sim-01` and `sim-02`. Leave `sim-canary` provisioned.
6. Short sections in this file for the owner and the README: the commands, with one real output each.

Out of scope: CI wiring (Claude Code adds the simulator job), README, backend changes.

## 7. Owner decisions (2026-12-09, reviewing the spec with OpenCode)

These override the spec above where they conflict:

1. **No local state file after `remove`.** The actor state survives the KV deletion, and a
   re-provisioned device reports its old `highest_seq` from `/devices/{id}`. Always query before
   a run; no bookkeeping file. sim-01 and sim-02 are re-provisioned before the demo.
2. **`reboot` assert:** `accepted +2×count, gaps +0` (both phases are `count` readings). The
   first reading of the new boot includes `reset_reason` (default `"software"`, the firmware's
   `ESP_RST_SW` name).
3. **`burst` assert:** `accepted +n` only. Lag p95 is printed as an info line, not asserted
   (the lag buffer is cumulative per device, so the assert would be fragile).
4. **`gap`:** `--assert` queries mid-run (before, after the jump, after the backfill).
   `--count` is not used by this mode. The gaps invariant is noted in a code comment.
5. **`malformed` schema violation:** `temp_c` out of range with a valid `seq` (expected reason
   exactly `"temp_c out of range"`).
6. **Runbook:** demo/canary runbook goes in `simulator/RUNBOOK.md`. The owner keeps canary and
   laptop alive for the demo.

Also fixed during review: `burst` sends `n = offline-min × 60 / interval-s` readings (5 at the
defaults), stamped `n×interval-s … 1×interval-s` in the past (chronological order); `reorder`
`--seed` defaults to 1.

## 8. Building was done (OpenCode, Qwen3.8-27B, 2026-12-09/10)

All of Done #1–#6 checked; details in `NOTES.md`, the demo sequence in `RUNBOOK.md`.

### Commands (one real output each)

Provision:

    $ python3 simulator/sim.py provision --device sim-01 --device sim-02 --device sim-canary
    Wrote device/sim-01: {"sim_card_id": "", "keys": {"k1": "<64 hex chars>"}, "active_kid": "k1"}
    Wrote device/sim-02: {"sim_card_id": "", "keys": {"k1": "<64 hex chars>"}, "active_kid": "k1"}
    Wrote device/sim-canary: {"sim_card_id": "", "keys": {"k1": "<64 hex chars>"}, "active_kid": "k1"}
    keys.json holds 3 sim device key(s).

Run a mode with the end-to-end check (the simulator prints UTC: 02:39Z–02:43Z on 12-10 below is 19:39–19:43 MST on 12-09):

    $ python3 simulator/sim.py run --device sim-01 --mode dup --assert
    2026-12-10T02:39:30Z sim-01 mode=dup start_seq=11 boot=1 requests=3 assert=on
    2026-12-10T02:39:31Z sim-01 seq 11..15 200 rtt=921 ms accepted=5 late=0 duplicate=0 rejected=0
    2026-12-10T02:39:32Z sim-01 seq 16..20 200 rtt=1005 ms accepted=5 late=0 duplicate=0 rejected=0
    2026-12-10T02:39:33Z sim-01 seq 18..20 200 rtt=942 ms accepted=0 late=0 duplicate=3 rejected=0
    2026-12-10T02:39:34Z sim-01 sent 13 reading(s) in 3 POST(s)
    PASS  accepted +10
    PASS  late +0
    PASS  duplicate +3
    PASS  rejected +0
    PASS  gaps +0
    dup: 5/5 checks passed

Burst (never-run device — the lag line is what makes it a burst):

    $ python3 simulator/sim.py run --device sim-02 --mode burst --assert
    2026-12-10T02:41:01Z sim-02 mode=burst start_seq=1 boot=1 requests=1 assert=on
    2026-12-10T02:41:02Z sim-02 seq 1..5 200 rtt=889 ms accepted=5 late=0 duplicate=0 rejected=0
    2026-12-10T02:41:03Z sim-02 info: lag p95 = 300797 ms (~300000 ms on a never-run device; ...)
    2026-12-10T02:41:03Z sim-02 sent 5 reading(s) in 1 POST(s)
    burst: 5/5 checks passed

Canary (run in a terminal you keep alive):

    $ cd simulator && python3 -u sim.py canary --device sim-canary --interval 60
    2026-12-10T02:42:46Z sim-canary canary start: boot=1 first_seq=1 interval=60 s; Ctrl-C to stop.
    2026-12-10T02:42:47Z sim-canary seq 1..1 200 rtt=1052 ms accepted=1 late=0 duplicate=0 rejected=0
    2026-12-10T02:43:48Z sim-canary seq 2..2 200 rtt=1051 ms accepted=1 late=0 duplicate=0 rejected=0

Cleanup:

    $ python3 simulator/sim.py remove --device sim-01
    Deleted device/sim-01: {"sim_card_id": "", "keys": {"k1": "<64 hex chars>"}, "active_kid": "k1"}
    keys.json: dropped sim-01.
    note: the backend actor state (counters, highest seq) outlives the KV record.

Notes for the README:

- `provision`/`remove` touch only `device/sim-*` in the backend KV and `simulator/keys.json`
  (git-ignored, 0600). Secrets are never printed.
- `run --mode M --assert` is a self-checking end-to-end test: it queries the device before and
  after, per-POST result order is verified against what was sent, and any FAIL exits 1.
- Sim devices start seq one above the `highest_seq` the query API reports, so counters stay
  clean across runs — including after a remove/re-provision cycle, because the actor state
  outlives the KV record.
- The canary must run from a terminal that stays awake (`python3 -u` for live logs). It
  survives network errors and resumes from the backend, never from local state.
