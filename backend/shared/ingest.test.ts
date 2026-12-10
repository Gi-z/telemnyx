import { readFileSync } from "node:fs";
import { join } from "node:path";
import { describe, expect, test } from "vitest";
import {
    cfg_needed,
    merge_results,
    parse_alert_config,
    parse_batch,
    parse_device_cfg,
    parse_device_record,
    type ParsedBatch,
} from "./ingest";
import { DEFAULT_ALERT_CONFIG, type Reading } from "./logic";

const VALID = JSON.parse(
    readFileSync(join(__dirname, "..", "..", "schema", "fixtures", "valid", "basic.json"), "utf8")
);
const DEVICE = VALID.device_id;

describe("parse_batch", () => {
    test("single object or array", () => {
        expect((parse_batch(JSON.stringify(VALID), DEVICE) as ParsedBatch).valid.length).toBe(1);
        const two = [VALID, { ...VALID, seq: VALID.seq + 1 }];
        expect((parse_batch(JSON.stringify(two), DEVICE) as ParsedBatch).valid.length).toBe(2);
    });

    test("whole-body errors", () => {
        expect(parse_batch("{not json", DEVICE)).toBe("body is not JSON");
        expect(parse_batch("[]", DEVICE)).toMatch(/1 to 20/);
        const too_many = Array.from({ length: 21 }, (_, i) => ({ ...VALID, seq: i }));
        expect(parse_batch(JSON.stringify(too_many), DEVICE)).toMatch(/1 to 20/);
    });

    test("bad readings are rejected one by one; the rest go on", () => {
        const batch = [
            VALID,
            { ...VALID, seq: 7, temp_c: 200 },
            { ...VALID, seq: 8, device_id: "someone-else" },
            { ...VALID, seq: "nine" },
        ];
        const parsed = parse_batch(JSON.stringify(batch), DEVICE) as ParsedBatch;
        expect(parsed.valid.length).toBe(1);
        expect(parsed.rejected).toBe(3);
        expect(parsed.slots).toEqual([
            null,
            { seq: 7, outcome: "rejected", reason: "temp_c out of range" },
            { seq: 8, outcome: "rejected", reason: "device_mismatch" },
        ]);
    });
});

test("merge_results keeps request order", () => {
    const slots = [null, { seq: 7, outcome: "rejected" as const, reason: "x" }, null];
    const actor = [
        { seq: 5, outcome: "accepted" as const },
        { seq: 6, outcome: "late" as const },
    ];
    expect(merge_results(slots, actor).map((r) => r.seq)).toEqual([5, 7, 6]);
});

test("parse_device_record", () => {
    const record = { sim_card_id: "abc", keys: { k1: "00".repeat(32) }, active_kid: "k1" };
    expect(parse_device_record(JSON.stringify(record))).toEqual(record);
    expect(parse_device_record(null)).toBeNull();
    expect(parse_device_record("{}")).toBeNull();
    expect(parse_device_record("nope")).toBeNull();
});

test("parse_alert_config: defaults, overrides, bad values keep defaults", () => {
    expect(parse_alert_config(null).config).toEqual(DEFAULT_ALERT_CONFIG);
    const { config, bad } = parse_alert_config(
        JSON.stringify({ temp_high_c: -15, consecutive: 0, hysteresis_c: 1 })
    );
    expect(config.temp_high_c).toBe(-15);
    expect(config.hysteresis_c).toBe(1);
    expect(config.consecutive).toBe(DEFAULT_ALERT_CONFIG.consecutive);
    expect(bad).toEqual(["consecutive"]);
    expect(parse_alert_config("nope").bad.length).toBe(1);
});

test("parse_device_cfg checks the firmware's ranges", () => {
    expect(parse_device_cfg(JSON.stringify({ ver: 3, interval_s: 30, conn_mode: 1 }))).toEqual({
        ver: 3,
        interval_s: 30,
        conn_mode: 1,
    });
    expect(parse_device_cfg(JSON.stringify({ ver: 0, interval_s: 30, conn_mode: 1 }))).toBeNull();
    expect(parse_device_cfg(JSON.stringify({ ver: 1, interval_s: 4, conn_mode: 1 }))).toBeNull();
    expect(parse_device_cfg(JSON.stringify({ ver: 1, interval_s: 60, conn_mode: 3 }))).toBeNull();
    expect(parse_device_cfg(null)).toBeNull();
});

test("cfg_needed: only until the newest reading reports the cfg's ver", () => {
    const cfg = { ver: 2, interval_s: 60, conn_mode: 1 };
    const r = (seq: number, cfg_ver?: number) => ({ seq, cfg_ver }) as Reading;
    expect(cfg_needed(cfg, [])).toBe(true);
    expect(cfg_needed(cfg, [r(5)])).toBe(true); // cfg_ver omitted = 0
    expect(cfg_needed(cfg, [r(5, 1)])).toBe(true);
    expect(cfg_needed(cfg, [r(5, 2)])).toBe(false);
    expect(cfg_needed(cfg, [r(6, 2), r(5, 1)])).toBe(false); // a late old reading doesn't count
    expect(cfg_needed(cfg, [r(6, 1), r(5, 2)])).toBe(true);
});
