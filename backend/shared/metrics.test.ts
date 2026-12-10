import { describe, expect, test } from "vitest";
import { apply_batch, DEFAULT_ALERT_CONFIG, new_device_state, type Reading } from "./logic";
import { device_health, fleet_summary, RATE_WINDOW_MS, sim_health } from "./metrics";

const NOW = 1765242000000;

function reading(seq: number, fields: Partial<Reading> = {}): Reading {
    return {
        v: 1,
        device_id: "esp32c6-01",
        boot_id: 1,
        seq,
        ts: NOW - 1000,
        ts_synced: true,
        uptime_ms: 1000,
        temp_c: 4.0,
        rh_pct: 50,
        pressure_hpa: 850,
        motion_count: 0,
        wifi_rssi_dbm: -50,
        queue_depth: 0,
        ...fields,
    };
}

function send(state = new_device_state(), seqs: number[], now_ms = NOW) {
    apply_batch(state, seqs.map((seq) => reading(seq)), 0, DEFAULT_ALERT_CONFIG, now_ms);
    return state;
}

describe("device_health", () => {
    test("never seen", () => {
        const h = device_health(null, DEFAULT_ALERT_CONFIG, NOW);
        expect(h.status).toBe("never_seen");
        expect(h.readings_per_min).toBe(0);
        expect(h.lag_ms.p50).toBeNull();
    });

    test("rates, lag and readings/min over the last 5 min", () => {
        const state = send(new_device_state(), [1, 2], NOW - RATE_WINDOW_MS - 1000); // too old
        send(state, [3, 4, 5, 6, 7]);
        send(state, [7]); // duplicate
        const h = device_health(state, DEFAULT_ALERT_CONFIG, NOW);
        expect(h.status).toBe("ok");
        expect(h.readings_per_min).toBe(1); // 5 readings in 5 min
        expect(h.duplicate_rate).toBe(0.125); // 1 of 8
        expect(h.late_rate).toBe(0);
        expect(h.lag_ms.samples).toBe(7);
        expect(h.highest_seq).toBe(7);
    });

    test("overdue before the watchdog runs, silent after", () => {
        const state = send(new_device_state(), [1]);
        const later = NOW + DEFAULT_ALERT_CONFIG.silent_after_s * 1000;
        expect(device_health(state, DEFAULT_ALERT_CONFIG, later).status).toBe("overdue");
        state.status = "silent";
        state.silent_class = "sim_problem";
        const h = device_health(state, DEFAULT_ALERT_CONFIG, later);
        expect(h.status).toBe("silent");
        expect(h.silent_class).toBe("sim_problem");
    });
});

describe("sim_health", () => {
    test("unknown without a status; used_pct needs a limit", () => {
        expect(sim_health(null, NOW).status).toBe("unknown");
        const sim = {
            status: "enabled",
            consumed_mb: 10,
            data_limit_mb: 200,
            limit_source: "group" as const,
            group_id: null,
            fetched_at: NOW - 5000,
        };
        expect(sim_health(sim, NOW)).toEqual({
            status: "enabled",
            consumed_mb: 10,
            data_limit_mb: 200,
            limit_source: "group",
            used_pct: 5,
            age_s: 5,
        });
        expect(sim_health({ ...sim, data_limit_mb: null }, NOW).used_pct).toBeNull();
    });
});

describe("fleet_summary", () => {
    test("counts by status and pools the rates", () => {
        const a = send(new_device_state(), [1, 2, 3]);
        const b = send(new_device_state(), [1]);
        send(b, [1]); // duplicate
        const states = [a, b, null];
        const healths = states.map((s) => device_health(s, DEFAULT_ALERT_CONFIG, NOW));
        const fleet = fleet_summary(states, healths, NOW);
        expect(fleet.devices).toBe(3);
        expect(fleet.ok).toBe(2);
        expect(fleet.never_seen).toBe(1);
        expect(fleet.readings_per_min).toBe(0.8); // 4 readings in 5 min
        expect(fleet.duplicate_rate).toBe(0.2); // 1 of 5
        expect(fleet.lag_ms.samples).toBe(4);
    });
});
