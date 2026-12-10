// What GET /devices/:id and GET /metrics show (handoff 6.3): device_health from the actor state
// and sim_health from the SIM status, side by side, plus a fleet summary. Pure functions, so
// they run in unit tests; telemnyx-query does the reads.
//
// The output is public: no keys, no SIM card id.

import { percentile, type Alert, type AlertConfig, type DeviceState, type Reading } from "./logic";
import type { SimStatus } from "./sim";

export const RATE_WINDOW_MS = 5 * 60 * 1000; // readings/min is over the last 5 min

export interface Lag {
    p50: number | null;
    p95: number | null;
    p99: number | null;
    samples: number;
}

export interface DeviceHealth {
    // ok: a batch within silent_after_s. overdue: past it, the watchdog hasn't run yet.
    // silent: the watchdog ran (see silent_class). never_seen: no batch yet.
    status: "ok" | "overdue" | "silent" | "never_seen";
    silent_class: string | null;
    last_seen_s: number | null; // seconds since the last batch
    readings_per_min: number; // accepted + late readings received in the last 5 min, per min
    counters: DeviceState["counters"] | null;
    duplicate_rate: number | null; // of all readings received since the first batch
    late_rate: number | null;
    rejected_rate: number | null;
    lag_ms: Lag; // server receive time - device ts, synced readings only, last 200
    alert: Alert | null;
    highest_seq: number | null;
    boot_id: number | null;
    last_reading: Reading | null;
}

export interface SimHealth {
    status: string; // from the Telnyx API, or "unknown" when there's no SIM or no answer
    consumed_mb: number | null;
    data_limit_mb: number | null; // the SIM's limit, else its group's
    limit_source: "sim" | "group" | null;
    used_pct: number | null;
    age_s: number | null; // age of the cached status
}

export interface Fleet {
    devices: number;
    ok: number;
    overdue: number;
    silent: number;
    never_seen: number;
    alerting: number;
    readings_per_min: number;
    duplicate_rate: number | null;
    late_rate: number | null;
    rejected_rate: number | null;
    lag_ms: Lag;
}

function lag_of(samples: number[]): Lag {
    return {
        p50: percentile(samples, 50),
        p95: percentile(samples, 95),
        p99: percentile(samples, 99),
        samples: samples.length,
    };
}

function rate(part: number, total: number): number | null {
    return total > 0 ? Math.round((part / total) * 10000) / 10000 : null;
}

function total_received(c: DeviceState["counters"]): number {
    return c.accepted + c.late + c.duplicate + c.rejected;
}

function per_min(count: number): number {
    return Math.round((count / (RATE_WINDOW_MS / 60000)) * 100) / 100;
}

function recent_count(state: DeviceState, now_ms: number): number {
    // entries from before received_ms existed have none, and are not counted.
    return state.window.filter((e) => now_ms - e.received_ms <= RATE_WINDOW_MS).length;
}

export function device_health(
    state: DeviceState | null,
    config: AlertConfig,
    now_ms: number
): DeviceHealth {
    if (state === null || state.highest_seq < 0) {
        return {
            status: "never_seen",
            silent_class: null,
            last_seen_s: null,
            readings_per_min: 0,
            counters: null,
            duplicate_rate: null,
            late_rate: null,
            rejected_rate: null,
            lag_ms: lag_of([]),
            alert: null,
            highest_seq: null,
            boot_id: null,
            last_reading: null,
        };
    }

    const silent_ms = now_ms - state.last_seen_ms;
    let status: DeviceHealth["status"] = "ok";
    if (state.status === "silent") {
        status = "silent";
    } else if (silent_ms >= config.silent_after_s * 1000) {
        status = "overdue";
    }

    const total = total_received(state.counters);
    return {
        status,
        silent_class: state.status === "silent" ? state.silent_class : null,
        last_seen_s: Math.round(silent_ms / 1000),
        readings_per_min: per_min(recent_count(state, now_ms)),
        counters: state.counters,
        duplicate_rate: rate(state.counters.duplicate, total),
        late_rate: rate(state.counters.late, total),
        rejected_rate: rate(state.counters.rejected, total),
        lag_ms: lag_of(state.lag_samples),
        alert: state.alert,
        highest_seq: state.highest_seq,
        boot_id: state.boot_id,
        last_reading: state.last_reading,
    };
}

export function sim_health(sim: SimStatus | null, now_ms: number): SimHealth {
    if (sim === null) {
        return {
            status: "unknown",
            consumed_mb: null,
            data_limit_mb: null,
            limit_source: null,
            used_pct: null,
            age_s: null,
        };
    }
    let used_pct: number | null = null;
    if (sim.consumed_mb !== null && sim.data_limit_mb !== null && sim.data_limit_mb > 0) {
        used_pct = Math.round((sim.consumed_mb / sim.data_limit_mb) * 10000) / 100;
    }
    return {
        status: sim.status,
        consumed_mb: sim.consumed_mb,
        data_limit_mb: sim.data_limit_mb,
        limit_source: sim.limit_source ?? null,
        used_pct,
        age_s: Math.round((now_ms - sim.fetched_at) / 1000),
    };
}

// states: the actor state of each device that answered (null = never seen).
export function fleet_summary(
    states: (DeviceState | null)[],
    healths: DeviceHealth[],
    now_ms: number
): Fleet {
    const fleet: Fleet = {
        devices: healths.length,
        ok: 0,
        overdue: 0,
        silent: 0,
        never_seen: 0,
        alerting: 0,
        readings_per_min: 0,
        duplicate_rate: null,
        late_rate: null,
        rejected_rate: null,
        lag_ms: lag_of([]),
    };
    for (const h of healths) {
        fleet[h.status]++;
        if (h.alert !== null && h.alert.active) {
            fleet.alerting++;
        }
    }

    let recent = 0;
    let duplicate = 0;
    let late = 0;
    let rejected = 0;
    let total = 0;
    const lags: number[] = [];
    for (const s of states) {
        if (s === null) {
            continue;
        }
        recent += recent_count(s, now_ms);
        duplicate += s.counters.duplicate;
        late += s.counters.late;
        rejected += s.counters.rejected;
        total += total_received(s.counters);
        lags.push(...s.lag_samples);
    }
    fleet.readings_per_min = per_min(recent);
    fleet.duplicate_rate = rate(duplicate, total);
    fleet.late_rate = rate(late, total);
    fleet.rejected_rate = rate(rejected, total);
    fleet.lag_ms = lag_of(lags);
    return fleet;
}
