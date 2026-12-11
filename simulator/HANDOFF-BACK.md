# HANDOFF: the simulator — build result (for Claude Code)

**Audience:** Claude Code, taking over the simulator after OpenCode built it.
**Written:** 2026-12-10, by OpenCode (Qwen3.8-27B, Telnyx-hosted).
**Owner:** giz. Demo: Friday 11:00 America/Denver; feature freeze Thursday 22:00.

Read this whole file, then:
- `simulator/HANDOFF.md` — the spec (with §7 owner decisions and §8 real-output command examples);
- `simulator/NOTES.md` — live-state checks, the per-mode `--assert` results, notes;
- `simulator/RUNBOOK.md` — the Friday demo sequence (canonical);
- `simulator/sim.py` + `simulator/test_sim.py` — the implementation;
- `docs/STYLE.md` §9 (Python).

## 1. What exists now

```
simulator/
  HANDOFF.md            spec + §7 owner decisions + §8 commands with real output
  HANDOFF-BACK.md       this file
  sim.py                the CLI (stdlib at runtime; imports Kv/read_env/kv_namespace_id from backend/tools/provision.py)
  test_sim.py           34 unittest tests, no network
  requirements-dev.txt  ruff==0.17.6 (the only non-stdlib dependency)
  ruff.toml             line-length 99, py312
  keys.json             git-ignored, 0600; currently holds sim-canary only
  NOTES.md              live results + notes; no backend problems found
  RUNBOOK.md            Friday demo + recovery paths
```

CLI: `provision`, `remove`, `run --mode <9 modes> --assert`, `canary`. All of the spec's
*Done means* §1–6 are green, twice-over: unit tests, ruff, and every mode `--assert` against
the live backend (summarized in NOTES.md).

Git: 5 commits, all ending with "(OpenCode, Qwen3.8-27B)". **Not pushed.**

## 2. State of the world at handoff time (2026-12-09 ~20:00 MST)

Backend KV: `device/sim-canary` provisioned; `device/sim-01` and `device/sim-02` removed.
Actor state (outlives the KV records — this was verified live, not assumed):

| device | KV record | actor: highest_seq / boot / accepted | notes |
|---|---|---|---|
| sim-canary | yes | 16 / 1 / 16 | keeper process stopped; owner starts it Friday (RUNBOOK §2) |
| sim-01 | no | 1251 / 4 / 930 | re-provisioning Friday resumes at seq 1252, boot stays 4 for normal modes |
| sim-02 | no | 5 / 1 / 5 | fine for anything; its lag buffer is no longer "never-run" (one burst ran through it) |

`config/alerts` is `{"temp_high_c": 33.0}` — the sim default temp (~4 °C) and the canary never
tip alerts. The real board `esp32c6-01` was `ok` at ~1.2/min at handoff time.

## 3. What was verified against the live backend (facts you can rely on)

- Ingest pipeline order: size (413) → header shape (401) → device record (401) → kid in keys
  map (401) → signature (401) → parse (400) → actor. `active_kid` is **not** enforced on
  ingest; any kid in the `keys` map works.
- Per-reading rejects with a usable `seq` **do** get a result entry (`device_mismatch`,
  `temp_c out of range`, …); only rejects without a usable seq are counted silently.
- `parse_batch` also accepts a bare object (non-array) as a 1-reading batch — the simulator
  always sends arrays, so this never mattered.
- Telnyx KV REST: `GET`/`PUT`/`DELETE` on `/v2/storage/kvs/{id}/keys/{key}` all work with
  Bearer auth (DELETE is how `remove` drops a device from `/metrics`; 404 → already gone).
- Query: `GET /devices/{id}` is 404 while the KV record is absent; after re-provision the
  surviving actor state is reported again (this is why the simulator always queries first and
  starts at `highest_seq + 1`).
- Cold serverless starts cost ~1 s RTT on the first request after idle; not an issue for the
  canary, and it does not affect `--assert` (timeouts are 20 s).
- Lag percentiles are per-device and cumulative (last 200 synced samples); `burst`'s
  p95 info line is meant for a never-run device — that's by design (owner decision §7.3).
- `skew` with positive offsets puts negative values into that device's lag buffer until
  flushed. Expected (NOTES.md).

## 4. Decisions made with the owner (they're in HANDOFF.md §7)

1. No local state file after `remove` — the surviving actor state is the source of truth.
2. `reboot` assert `accepted +2×count, gaps +0`; first post-boot reading carries
   `reset_reason` (default `"software"` = the firmware's `ESP_RST_SW` name).
3. `burst` asserts `accepted +n` only; lag p95 is an info line.
4. `gap` queries mid-run; `--count` not used; the gaps invariant is commented in `sim.py`.
5. `malformed`'s schema violation is `temp_c` out of range with a valid seq.
6. Runbook in `simulator/RUNBOOK.md`; owner keeps canary/laptop alive.

Plus: `burst` n = `offline-min × 60 / interval-s` readings stamped `n×interval … 1×interval`
in the past; `reorder --seed` defaults to 1.

## 5. Left for Claude Code (the original out-of-scope list, now with pointers)

1. **CI job for the simulator.** Suggested shape (no python job exists yet; the backend CI
   job landed as 23ceb8c): Python 3.12, install `jsonschema==4.23.0` (CI already does this for
   `schema/validate.py`; it un-skips one cross-check test) and the pinned ruff, then
   `python -m unittest simulator/test_sim.py`, `ruff check simulator`,
   `ruff format --check simulator`. No network in tests, no secrets needed.
2. **README.** HANDOFF.md §8 has the "notes for the README" block and one real output per
   command — lift from there.
3. **Backend changes: none requested.** NOTES.md has no backend-problem entries. The
   deviations logged in §3 above are observations, not bug reports; the only arguably-wrong
   thing (bare-object batch accepted) is harmless as-is.

## 6. Gotchas if you extend the simulator

- The per-mode assert wiring lives in `cmd_run` + `expected_diff`; modes that move `gaps` or
  take a sum (gap, reorder) get custom check blocks. Keep the "check every counter explicitly"
  shape — a mode that silently checks nothing prints `0/0 checks passed` and exits 0.
- `build_requests` is pure (fixed `now_ms` in) and unit-tested; keep wire-building out of the
  send loop so tests can stay network-free.
- The canary flushes all-or-nothing per tick; after a failed tick the next resend is counted
  by the backend as duplicates — same story as the firmware's retry queue, intentional.
- `remove`/`canary` refuse any id not matching `^sim-[a-z0-9-]{1,28}$`; don't loosen that.
- Don't print secrets: use `provision.redact` for device records; `keys.json` stays 0600.
- ruff here: 0.17.6, `simulator/ruff.toml` (99 cols). `jsonschema` is deliberately **not** in
  `requirements-dev.txt` (ask the owner before adding runtime/test deps).

## 7. Before Friday (already the owner's job, per RUNBOOK.md)

- Keep laptop awake, Wi-Fi on; start the keeper canary (seq resumes at 17);
- `provision --device sim-01 --device sim-02` in the morning (resumes seq 1252 / 6);
- check `/devices/sim-canary` shows `ok` at ~1/min **with margin**, not last-minute;
- demo step 5 needs the real board to actually be silent then (owner's call, not the simulator's).