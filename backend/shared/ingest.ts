// The parts of POST /ingest (handoff 6.1) that don't touch the platform: the batch body, the KV
// records, and putting the response together. backend/telemnyx-ingest/src/index.ts does the I/O.

import { DEFAULT_ALERT_CONFIG, type AlertConfig, type Reading, type Result } from "./logic";
import { check_reading } from "./validate";

export const MAX_BODY_BYTES = 65536;
export const MAX_BATCH = 20;
export const DEVICE_ID = /^[a-z0-9-]{1,32}$/;
export const KEY_ID = /^[a-z0-9-]{1,16}$/;

// the same limits the firmware checks (telemetry.h), so a cfg we send is one it will apply.
const CFG_INTERVAL_MIN = 5;
const CFG_INTERVAL_MAX = 3600;
const CFG_CONN_MODE_MAX = 2;

export interface DeviceRecord {
    sim_card_id: string;
    keys: Record<string, string>; // key_id -> 64 hex chars
    active_kid: string;
}

export interface DeviceCfg {
    ver: number;
    interval_s: number;
    conn_mode: number;
}

// a slot per reading in the request, in order. null: filled in by the actor's result.
export interface ParsedBatch {
    slots: (Result | null)[];
    valid: Reading[];
    rejected: number; // includes readings that can't be reported (no usable seq)
}

function is_uint(value: unknown, max: number = 4294967295): value is number {
    return typeof value === "number" && Number.isInteger(value) && value >= 0 && value <= max;
}

// a single reading or an array of 1..MAX_BATCH. a string error means the whole body is unusable
// (400); per-reading problems become "rejected" results instead.
export function parse_batch(text: string, device_id: string): ParsedBatch | string {
    let body: unknown;
    try {
        body = JSON.parse(text);
    } catch {
        return "body is not JSON";
    }

    const items = Array.isArray(body) ? body : [body];
    if (items.length === 0 || items.length > MAX_BATCH) {
        return `batch must have 1 to ${MAX_BATCH} readings`;
    }

    const parsed: ParsedBatch = { slots: [], valid: [], rejected: 0 };
    for (const item of items) {
        let reason = check_reading(item);
        if (reason === null && (item as Reading).device_id !== device_id) {
            reason = "device_mismatch";
        }
        if (reason === null) {
            parsed.valid.push(item as Reading);
            parsed.slots.push(null);
            continue;
        }

        parsed.rejected++;
        const seq = (item as { seq?: unknown } | null)?.seq;
        if (is_uint(seq)) {
            parsed.slots.push({ seq, outcome: "rejected", reason });
        }
        // no usable seq: the device couldn't match a result to it anyway. counted only.
    }
    return parsed;
}

// the response's results, in request order.
export function merge_results(slots: (Result | null)[], actor_results: Result[]): Result[] {
    const merged: Result[] = [];
    let next = 0;
    for (const slot of slots) {
        if (slot === null) {
            merged.push(actor_results[next]);
            next++;
        } else {
            merged.push(slot);
        }
    }
    return merged;
}

export function parse_device_record(raw: string | null): DeviceRecord | null {
    if (raw === null) {
        return null;
    }
    try {
        const d = JSON.parse(raw) as Partial<DeviceRecord>;
        if (typeof d.keys !== "object" || d.keys === null) {
            return null;
        }
        return {
            sim_card_id: typeof d.sim_card_id === "string" ? d.sim_card_id : "",
            keys: d.keys,
            active_kid: typeof d.active_kid === "string" ? d.active_kid : "",
        };
    } catch {
        return null;
    }
}

// config/alerts from KV over the defaults. a bad value keeps its default (and is logged by the
// caller), so a typo in KV can't switch alerts off.
export function parse_alert_config(raw: string | null): { config: AlertConfig; bad: string[] } {
    const config: AlertConfig = { ...DEFAULT_ALERT_CONFIG };
    const bad: string[] = [];
    if (raw === null) {
        return { config, bad };
    }

    let given: Record<string, unknown>;
    try {
        given = JSON.parse(raw);
    } catch {
        return { config, bad: ["config/alerts is not JSON"] };
    }

    for (const key of Object.keys(DEFAULT_ALERT_CONFIG) as (keyof AlertConfig)[]) {
        if (!(key in given)) {
            continue;
        }
        const value = given[key];
        const ok =
            typeof value === "number" &&
            Number.isFinite(value) &&
            (key === "temp_high_c" || value >= 0) &&
            (key !== "consecutive" || (Number.isInteger(value) && value >= 1)) &&
            (key !== "silent_after_s" || value >= 10);
        if (ok) {
            config[key] = value as number;
        } else {
            bad.push(key);
        }
    }
    return { config, bad };
}

// config/device/{id} from KV, or null when absent or out of the firmware's range.
export function parse_device_cfg(raw: string | null): DeviceCfg | null {
    if (raw === null) {
        return null;
    }
    try {
        const c = JSON.parse(raw) as Record<string, unknown>;
        if (
            is_uint(c.ver) &&
            c.ver >= 1 &&
            is_uint(c.interval_s) &&
            c.interval_s >= CFG_INTERVAL_MIN &&
            c.interval_s <= CFG_INTERVAL_MAX &&
            is_uint(c.conn_mode, CFG_CONN_MODE_MAX)
        ) {
            return { ver: c.ver, interval_s: c.interval_s, conn_mode: c.conn_mode };
        }
        return null;
    } catch {
        return null;
    }
}

// cfg goes in the response only while the device hasn't taken it: the newest reading in the
// batch reports the cfg_ver it runs (omitted = 0). saves ~44 bytes on every other response.
export function cfg_needed(cfg: DeviceCfg, readings: Reading[]): boolean {
    if (readings.length === 0) {
        return true;
    }
    let newest = readings[0];
    for (const r of readings) {
        if (r.seq > newest.seq) {
            newest = r;
        }
    }
    return (newest.cfg_ver ?? 0) !== cfg.ver;
}
