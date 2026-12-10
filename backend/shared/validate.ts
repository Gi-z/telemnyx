// Checks one reading against schema/telemetry.v1.schema.json, rule for rule, without a schema
// library. The tests run every file in schema/fixtures/valid and schema/fixtures/invalid through
// it, so it can't drift from the schema unnoticed.

import type { Reading } from "./logic";

const DEVICE_ID = /^[a-z0-9-]{1,32}$/;
const RESET_REASON = /^[a-z_]{1,15}$/;
const UINT32_MAX = 4294967295;

const REQUIRED = [
    "v",
    "device_id",
    "boot_id",
    "seq",
    "ts",
    "ts_synced",
    "uptime_ms",
    "temp_c",
    "rh_pct",
    "pressure_hpa",
    "motion_count",
    "wifi_rssi_dbm",
    "queue_depth",
];
const OPTIONAL = ["reset_reason", "dropped", "cfg_ver"];

function is_int(value: unknown, min: number, max: number = Number.MAX_SAFE_INTEGER): boolean {
    return typeof value === "number" && Number.isInteger(value) && value >= min && value <= max;
}

function is_number(value: unknown, min: number, max: number): boolean {
    return typeof value === "number" && Number.isFinite(value) && value >= min && value <= max;
}

// null if the reading is valid, else a short reason for the "rejected" result.
export function check_reading(value: unknown): string | null {
    if (typeof value !== "object" || value === null || Array.isArray(value)) {
        return "not an object";
    }
    const r = value as Record<string, unknown>;

    for (const key of REQUIRED) {
        if (!(key in r)) {
            return `missing ${key}`;
        }
    }
    for (const key of Object.keys(r)) {
        if (!REQUIRED.includes(key) && !OPTIONAL.includes(key)) {
            return `unknown field ${key}`;
        }
    }

    if (r.v !== 1) {
        return "v must be 1";
    }
    if (typeof r.device_id !== "string" || !DEVICE_ID.test(r.device_id)) {
        return "device_id invalid";
    }
    if (!is_int(r.boot_id, 0, UINT32_MAX)) {
        return "boot_id out of range";
    }
    if (!is_int(r.seq, 0, UINT32_MAX)) {
        return "seq out of range";
    }
    if (!is_int(r.ts, 0)) {
        return "ts out of range";
    }
    if (typeof r.ts_synced !== "boolean") {
        return "ts_synced must be a boolean";
    }
    if (!r.ts_synced && r.ts !== 0) {
        return "ts must be 0 when ts_synced is false";
    }
    if (!is_int(r.uptime_ms, 0)) {
        return "uptime_ms out of range";
    }
    if (!is_number(r.temp_c, -40, 85)) {
        return "temp_c out of range";
    }
    if (!is_number(r.rh_pct, 0, 100)) {
        return "rh_pct out of range";
    }
    if (!is_number(r.pressure_hpa, 300, 1100)) {
        return "pressure_hpa out of range";
    }
    if (!is_int(r.motion_count, 0)) {
        return "motion_count out of range";
    }
    if (!is_int(r.wifi_rssi_dbm, -127, 0)) {
        return "wifi_rssi_dbm out of range";
    }
    if (!is_int(r.queue_depth, 0)) {
        return "queue_depth out of range";
    }
    if ("reset_reason" in r) {
        if (typeof r.reset_reason !== "string" || !RESET_REASON.test(r.reset_reason)) {
            return "reset_reason invalid";
        }
    }
    if ("dropped" in r && !is_int(r.dropped, 1)) {
        return "dropped out of range";
    }
    if ("cfg_ver" in r && !is_int(r.cfg_ver, 1)) {
        return "cfg_ver out of range";
    }
    return null;
}

export function as_reading(value: unknown): Reading {
    return value as Reading;
}
