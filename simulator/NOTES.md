# simulator/NOTES.md

Backend problems found while building the simulator, plus the owner decisions from the spec
review (2026-12-09) and the live-run summaries (past in after each `run --assert`).

## Live state checked (2026-12-09, read-only)

- `config/alerts` = `{"temp_high_c": 33.0}` — the 33 °C assumption in the handoff holds
  (`consecutive`, `hysteresis_c`, `silent_after_s` fall back to the code defaults 3 / 0.5 / 180).
  The cold-room default temp (`~4 °C`) is far below it, so normal runs and the canary never tip
  an alert.
- No `device/sim-*` records in KV before the first provision. `device/esp32c6-01` has the same
  record shape the simulator writes (`sim_card_id`, `keys`, `active_kid`); ingest auth accepts
  any kid in the `keys` map, `active_kid` is not enforced on ingest.
- Empty `sim_card_id` makes the query function skip the Telnyx SIM lookup entirely
  (`sim_health: null`), so sim devices cost no SIM API calls.
- `GET /devices/{id}` is 404 while the KV record is absent; after re-provision the surviving
  actor state (old `highest_seq`, `boot_id`) is reported again (owner-confirmed, and matches the
  actor/KV split in the ingest code).
- `jsonschema` is not installed locally, so the schema-validation unit test skips locally;
  CI installs `jsonschema==4.23.0`.

## Notes

- `skew` with positive offsets stamps readings in the future (`ts > server now`), which puts
  *negative* values into that device's cumulative lag buffer; `/devices/{id}` lag percentiles can
  look negative until enough fresh samples push them out. Expected, not a bug.
- `remove` deletes the KV record and `keys.json` entry, but the actor state outlives both
  (handoff §3.4). Re-provisioning the same id resumes counters and highest seq — by design.
- Ruff pinned for this environment: 0.17.6 (`python3 -m ruff` after
  `python3 -m pip install --user ruff`).

## Live-run summaries

## Live-run summaries (2026-12-09 evening MST, against the live Telnyx backend)

All `run --mode … --assert` (handoff Done #2). Devices: sim-01 (modes) and sim-02 (burst,
kept never-run for a clean lag buffer).

| Mode | Check | Result |
|---|---|---|
| `normal` (10 @ batch 5, later 800 @ 20) | 5/5 | accepted +10 (and +800), others +0 |
| `dup` (repeat 3) | 5/5 | accepted +10, duplicate +3, others +0 |
| `reorder` (seed 1) | 4/4 | accepted+late +10 (split 3/7 by shuffle), duplicate/rejected/gaps +0 |
| `gap` (skip 3) | 6/6 | accepted +1, late +3, gaps mid-run 3, gaps back to 0 |
| `reboot` (2x10, boot 3 to 4) | 5/5 | accepted +20 (100-seq jump at seq 1232, `reset_reason` on first reading), gaps +0 |
| `skew` (+-300 s, 2 unsynced) | 5/5 | accepted +10, others +0 |
| `malformed` (5 requests) | 5/5 | statuses 400, 200, 200, 401, 401 as claimed; rejected +2; result entries matched exactly |
| `too_old` (seq = highest-1025) | 5/5 | rejected +1, reason `too_old`, others +0 |
| `burst` (5 min @ 60 s, never-run sim-02) | 5/5 | accepted +5; info: lag p95 = 300797 ms (~300 s + uplink RTT) |

Sample output (`run --device sim-01 --mode gap --assert`; the simulator prints UTC, so 02:40Z on 12-10 is 19:40 MST on 12-09):

    2026-12-10T02:40:05Z sim-01 mode=gap start_seq=51 boot=1 requests=2 assert=on
    2026-12-10T02:40:06Z sim-01 seq 54..54 200 rtt=926 ms accepted=1 late=0 duplicate=0 rejected=0
    2026-12-10T02:40:08Z sim-01 seq 51..53 200 rtt=902 ms accepted=0 late=3 duplicate=0 rejected=0
    2026-12-10T02:40:09Z sim-01 sent 4 reading(s) in 2 POST(s)
    PASS  accepted +1
    PASS  late +3
    PASS  duplicate +0
    PASS  rejected +0
    PASS  gaps mid 3
    PASS  gaps back to 0
    gap: 6/6 checks passed

### Canary (Done #3)

15-minute run of `canary --device sim-canary --interval 60`: 15/15 POSTs 200/accepted, exactly
one reading per 60 s, no errors. Afterwards `GET /devices/sim-canary`:

    status: ok | r/min: 1 | last_seen_s: 1 | highest_seq: 16 | accepted: 16 | boot: 1

Error survival was also demonstrated: 14 s against an unreachable ingest host logged one error
per tick, kept retrying, and consumed no seqs (the first real reading was still seq 1).

### Cleanup (Done #5)

`remove --device sim-01` and `remove --device sim-02` run before handoff; both drop from
`/metrics`. `sim-canary` left provisioned.