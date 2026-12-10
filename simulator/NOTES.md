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

(pasted in after each mode's `run --mode … --assert` passes)