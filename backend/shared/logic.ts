// Per-device reading logic (handoff 6.2): seq handling, alerts, counters. Plain functions over
// plain data, so they run in unit tests without the platform. The Device actor loads a
// DeviceState, calls apply_batch(), and saves the result.

export const SEEN_WINDOW = 1024; // seqs remembered below the highest one
export const WINDOW_SIZE = 60; // accepted readings kept for alerts and /devices/:id
export const LAG_SAMPLES = 200; // server_receive_ms - ts, synced readings only

export type Outcome = "accepted" | "late" | "duplicate" | "rejected";

// one reading as it arrives on the wire (schema/telemetry.v1.schema.json).
export interface Reading {
    v: number;
    device_id: string;
    boot_id: number;
    seq: number;
    ts: number;
    ts_synced: boolean;
    uptime_ms: number;
    temp_c: number;
    rh_pct: number;
    pressure_hpa: number;
    motion_count: number;
    wifi_rssi_dbm: number;
    queue_depth: number;
    reset_reason?: string;
    dropped?: number;
    cfg_ver?: number;
}

export interface Result {
    seq: number;
    outcome: Outcome;
    reason?: string;
}

export interface AlertConfig {
    temp_high_c: number;
    consecutive: number;
    hysteresis_c: number;
    silent_after_s: number;
}

export const DEFAULT_ALERT_CONFIG: AlertConfig = {
    temp_high_c: 8,
    consecutive: 3,
    hysteresis_c: 0.5,
    silent_after_s: 180,
};

export interface WindowEntry {
    seq: number;
    boot_id: number;
    ts: number;
    ts_synced: boolean;
    temp_c: number;
    rh_pct: number;
    pressure_hpa: number;
    motion_count: number;
    received_ms: number; // server time it arrived, for readings/min
}

export interface Alert {
    active: boolean;
    since: number; // server ms when it last changed, 0 if never
    reason: string;
}

export interface Counters {
    accepted: number;
    late: number;
    duplicate: number;
    rejected: number;
    gaps: number; // seqs skipped within one boot and not (yet) filled by a late reading
}

export interface DeviceState {
    highest_seq: number; // -1 before the first reading
    boot_id: number; // boot_id of the highest seq
    seen: number[]; // sorted seqs in [highest_seq - SEEN_WINDOW + 1, highest_seq]
    window: WindowEntry[]; // the last WINDOW_SIZE accepted readings, sorted by seq
    last_seen_ms: number; // server time of the last batch
    last_device_ts: number; // ts of the newest synced reading
    last_reading: Reading | null; // the highest-seq reading, for /devices/:id
    alert: Alert;
    counters: Counters;
    lag_samples: number[];
    status: "ok" | "silent";
    silent_class: string; // "device_silent" or "sim_problem" while status is "silent"
}

// what changed in one batch, for the logs and the response.
export interface AlertTransition {
    active: boolean;
    reason: string;
    seq: number;
}

export interface BatchOutcome {
    results: Result[];
    transition: AlertTransition | null;
}

export function new_device_state(): DeviceState {
    return {
        highest_seq: -1,
        boot_id: 0,
        seen: [],
        window: [],
        last_seen_ms: 0,
        last_device_ts: 0,
        last_reading: null,
        alert: { active: false, since: 0, reason: "" },
        counters: { accepted: 0, late: 0, duplicate: 0, rejected: 0, gaps: 0 },
        lag_samples: [],
        status: "ok",
        silent_class: "",
    };
}

function insert_sorted(list: number[], value: number) {
    let i = list.length;
    while (i > 0 && list[i - 1] > value) {
        i--;
    }
    list.splice(i, 0, value);
}

function has_seq(list: number[], value: number): boolean {
    // binary search: seen can hold up to SEEN_WINDOW seqs.
    let low = 0;
    let high = list.length - 1;
    while (low <= high) {
        const mid = (low + high) >> 1;
        if (list[mid] === value) {
            return true;
        }
        if (list[mid] < value) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    return false;
}

function trim_seen(state: DeviceState) {
    const lowest = state.highest_seq - SEEN_WINDOW + 1;
    let drop = 0;
    while (drop < state.seen.length && state.seen[drop] < lowest) {
        drop++;
    }
    if (drop > 0) {
        state.seen.splice(0, drop);
    }
}

function add_to_window(state: DeviceState, r: Reading, now_ms: number) {
    const entry: WindowEntry = {
        seq: r.seq,
        boot_id: r.boot_id,
        ts: r.ts,
        ts_synced: r.ts_synced,
        temp_c: r.temp_c,
        rh_pct: r.rh_pct,
        pressure_hpa: r.pressure_hpa,
        motion_count: r.motion_count,
        received_ms: now_ms,
    };

    let i = state.window.length;
    while (i > 0 && state.window[i - 1].seq > r.seq) {
        i--;
    }
    state.window.splice(i, 0, entry);

    if (state.window.length > WINDOW_SIZE) {
        state.window.splice(0, state.window.length - WINDOW_SIZE);
    }
}

// one reading against the state (handoff 6.2). doesn't evaluate alerts.
export function apply_reading(state: DeviceState, r: Reading, now_ms: number): Result {
    let outcome: Outcome;

    if (r.seq > state.highest_seq) {
        // a jump within one boot means readings are missing. a new boot starts at the saved
        // seq ceiling, so a jump across boots is expected and not counted.
        if (state.highest_seq >= 0 && r.boot_id === state.boot_id) {
            state.counters.gaps += r.seq - state.highest_seq - 1;
        }
        state.highest_seq = r.seq;
        state.boot_id = r.boot_id;
        state.last_reading = r;
        outcome = "accepted";
    } else if (has_seq(state.seen, r.seq)) {
        state.counters.duplicate++;
        return { seq: r.seq, outcome: "duplicate" };
    } else if (r.seq <= state.highest_seq - SEEN_WINDOW) {
        state.counters.rejected++;
        return { seq: r.seq, outcome: "rejected", reason: "too_old" };
    } else {
        // new, but below the highest: sent after a later one. kept, and flagged.
        if (r.boot_id === state.boot_id && state.counters.gaps > 0) {
            state.counters.gaps--; // it fills a hole counted when the jump arrived
        }
        outcome = "late";
    }

    insert_sorted(state.seen, r.seq);
    trim_seen(state);
    add_to_window(state, r, now_ms);

    if (outcome === "accepted") {
        state.counters.accepted++;
    } else {
        state.counters.late++;
    }

    if (r.ts_synced) {
        if (r.ts > state.last_device_ts) {
            state.last_device_ts = r.ts;
        }
        state.lag_samples.push(now_ms - r.ts);
        if (state.lag_samples.length > LAG_SAMPLES) {
            state.lag_samples.splice(0, state.lag_samples.length - LAG_SAMPLES);
        }
    }

    return { seq: r.seq, outcome };
}

// alert by seq order over the newest readings, with hysteresis so it doesn't flap.
// returns the transition, or null if nothing changed.
export function evaluate_alert(
    state: DeviceState,
    config: AlertConfig,
    now_ms: number
): AlertTransition | null {
    if (state.window.length < config.consecutive || config.consecutive < 1) {
        return null;
    }

    const newest = state.window.slice(state.window.length - config.consecutive);
    const last_seq = newest[newest.length - 1].seq;

    if (!state.alert.active) {
        if (newest.every((e) => e.temp_c > config.temp_high_c)) {
            state.alert = {
                active: true,
                since: now_ms,
                reason: `temp_c > ${config.temp_high_c} for ${config.consecutive} readings`,
            };
            return { active: true, reason: state.alert.reason, seq: last_seq };
        }
        return null;
    }

    const clear_below = config.temp_high_c - config.hysteresis_c;
    if (newest.every((e) => e.temp_c <= clear_below)) {
        state.alert = {
            active: false,
            since: now_ms,
            reason: `temp_c <= ${clear_below} for ${config.consecutive} readings`,
        };
        return { active: false, reason: state.alert.reason, seq: last_seq };
    }
    return null;
}

// the actor's one call per POST: valid readings in, one result each, in the order given.
// readings rejected before the actor (schema, device mismatch) are only counted here.
export function apply_batch(
    state: DeviceState,
    readings: Reading[],
    rejected_before: number,
    config: AlertConfig,
    now_ms: number
): BatchOutcome {
    const results: Result[] = [];
    for (const r of readings) {
        results.push(apply_reading(state, r, now_ms));
    }

    state.counters.rejected += rejected_before;
    state.last_seen_ms = now_ms;
    state.status = "ok";
    state.silent_class = "";

    const transition = evaluate_alert(state, config, now_ms);
    return { results, transition };
}

// p-th percentile (0-100) by nearest rank. null for no samples.
export function percentile(samples: number[], p: number): number | null {
    if (samples.length === 0) {
        return null;
    }
    const sorted = [...samples].sort((a, b) => a - b);
    const rank = Math.ceil((p / 100) * sorted.length);
    return sorted[Math.min(Math.max(rank, 1), sorted.length) - 1];
}
