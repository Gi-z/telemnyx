import { describe, expect, test } from "vitest";
import {
    apply_batch,
    DEFAULT_ALERT_CONFIG,
    new_device_state,
    percentile,
    SEEN_WINDOW,
    WINDOW_SIZE,
    type Reading,
} from "./logic";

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

function outcomes(state = new_device_state(), seqs: number[], fields: Partial<Reading> = {}) {
    const batch = seqs.map((seq) => reading(seq, fields));
    return apply_batch(state, batch, 0, DEFAULT_ALERT_CONFIG, NOW).results.map((r) => r.outcome);
}

describe("seq handling", () => {
    test("in order: all accepted, no gaps", () => {
        const state = new_device_state();
        expect(outcomes(state, [100, 101, 102])).toEqual(["accepted", "accepted", "accepted"]);
        expect(state.highest_seq).toBe(102);
        expect(state.counters).toMatchObject({ accepted: 3, gaps: 0 });
    });

    test("duplicate in a later batch and within one batch", () => {
        const state = new_device_state();
        outcomes(state, [100, 101]);
        expect(outcomes(state, [101, 102, 102])).toEqual(["duplicate", "accepted", "duplicate"]);
        expect(state.counters.duplicate).toBe(2);
    });

    test("late-but-new is kept, not dropped as a duplicate (the brief's sample bug)", () => {
        const state = new_device_state();
        expect(outcomes(state, [100, 102])).toEqual(["accepted", "accepted"]);
        expect(state.counters.gaps).toBe(1);
        expect(outcomes(state, [101])).toEqual(["late"]);
        expect(state.counters).toMatchObject({ late: 1, gaps: 0 });
        expect(state.window.map((e) => e.seq)).toEqual([100, 101, 102]);
    });

    test("reordered batch after an outage", () => {
        const state = new_device_state();
        outcomes(state, [100]);
        expect(outcomes(state, [103, 101, 102])).toEqual(["accepted", "late", "late"]);
        expect(state.counters.gaps).toBe(0);
    });

    test("too old: more than SEEN_WINDOW below the highest", () => {
        const state = new_device_state();
        outcomes(state, [5000]);
        const batch = [reading(5000 - SEEN_WINDOW), reading(5000 - SEEN_WINDOW + 1)];
        const { results } = apply_batch(state, batch, 0, DEFAULT_ALERT_CONFIG, NOW);
        expect(results[0]).toEqual({
            seq: 5000 - SEEN_WINDOW,
            outcome: "rejected",
            reason: "too_old",
        });
        expect(results[1].outcome).toBe("late");
    });

    test("a reboot's seq jump is not a gap; a jump within a boot is", () => {
        const state = new_device_state();
        outcomes(state, [3004, 3005], { boot_id: 30 });
        outcomes(state, [3100, 3101], { boot_id: 31 });
        expect(state.counters.gaps).toBe(0);
        expect(state.boot_id).toBe(31);
        outcomes(state, [3105], { boot_id: 31 });
        expect(state.counters.gaps).toBe(3);
    });

    // gate check 4: readings queued before a reboot, sent with the new boot's readings.
    test("queued readings from two boots in one batch", () => {
        const state = new_device_state();
        outcomes(state, [3001], { boot_id: 30 });
        const batch = [
            reading(3002, { boot_id: 30 }),
            reading(3003, { boot_id: 30 }),
            reading(3100, { boot_id: 31 }),
            reading(3101, { boot_id: 31 }),
        ];
        const { results } = apply_batch(state, batch, 0, DEFAULT_ALERT_CONFIG, NOW);
        expect(results.every((r) => r.outcome === "accepted")).toBe(true);
        expect(state.counters.gaps).toBe(0);
    });

    test("seen keeps only the last SEEN_WINDOW seqs", () => {
        const state = new_device_state();
        const seqs = Array.from({ length: SEEN_WINDOW + 50 }, (_, i) => i);
        outcomes(state, seqs);
        expect(state.seen.length).toBe(SEEN_WINDOW);
        expect(state.seen[0]).toBe(50);
    });

    test("window is sorted by seq and capped", () => {
        const state = new_device_state();
        outcomes(state, Array.from({ length: WINDOW_SIZE + 5 }, (_, i) => i + 1));
        expect(state.window.length).toBe(WINDOW_SIZE);
        expect(state.window[0].seq).toBe(6);
    });

    test("rejected before the actor are counted", () => {
        const state = new_device_state();
        apply_batch(state, [reading(1)], 2, DEFAULT_ALERT_CONFIG, NOW);
        expect(state.counters.rejected).toBe(2);
    });

    test("lag only from synced readings", () => {
        const state = new_device_state();
        outcomes(state, [1, 2]);
        outcomes(state, [3], { ts: 0, ts_synced: false });
        expect(state.lag_samples).toEqual([1000, 1000]);
    });
});

describe("alerts", () => {
    function temps(state: ReturnType<typeof new_device_state>, start: number, values: number[]) {
        const batch = values.map((t, i) => reading(start + i, { temp_c: t }));
        return apply_batch(state, batch, 0, DEFAULT_ALERT_CONFIG, NOW).transition;
    }

    test("on after 3 readings above the threshold, not before", () => {
        const state = new_device_state();
        expect(temps(state, 1, [9, 9])).toBeNull();
        const t = temps(state, 3, [9]);
        expect(t).toMatchObject({ active: true, seq: 3 });
        expect(state.alert.active).toBe(true);
    });

    test("hysteresis: stays on just under the threshold, off at threshold - 0.5", () => {
        const state = new_device_state();
        temps(state, 1, [9, 9, 9]);
        expect(temps(state, 4, [7.8, 7.8, 7.8])).toBeNull();
        expect(state.alert.active).toBe(true);
        expect(temps(state, 7, [7.5, 7.5, 7.5])).toMatchObject({ active: false });
    });

    test("one cold reading among warm ones doesn't flap it", () => {
        const state = new_device_state();
        temps(state, 1, [9, 9, 9]);
        expect(temps(state, 4, [2, 9, 9])).toBeNull();
        expect(state.alert.active).toBe(true);
    });

    test("judged in seq order: a late warm reading doesn't count as the newest", () => {
        const state = new_device_state();
        temps(state, 10, [4, 4, 4]);
        expect(temps(state, 5, [20])).toBeNull(); // seq 5 is late, below 10-12
        expect(state.alert.active).toBe(false);
    });
});

test("percentile by nearest rank", () => {
    expect(percentile([], 50)).toBeNull();
    expect(percentile([5, 1, 3, 2, 4], 50)).toBe(3);
    expect(percentile([1, 2, 3, 4, 5, 6, 7, 8, 9, 10], 95)).toBe(10);
    expect(percentile([7], 99)).toBe(7);
});
