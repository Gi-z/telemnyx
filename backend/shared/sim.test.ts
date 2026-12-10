import { expect, test } from "vitest";
import {
    classify_silence,
    get_sim_status,
    parse_sim,
    SIM_MAX_AGE_MS,
    type SimStatus,
} from "./sim";

const NOW = 1765242000000;

// the shape GET /sim_cards/{id} returns, trimmed to the fields we read.
const API_SIM = {
    id: "182e4ae0-6bba-4237-a01b-294b9809b6ea",
    status: { value: "enabled" },
    current_billing_period_consumed_data: { amount: "10.331943", unit: "MB" },
    data_limit: { amount: "1", unit: "GB" },
    sim_card_group_id: "dde14850-0000-0000-0000-000000000000",
};

function memory_kv() {
    const store = new Map<string, string>();
    return {
        store,
        get: async (key: string) => store.get(key) ?? null,
        put: async (key: string, value: string) => {
            store.set(key, value);
        },
    };
}

test("parse_sim reads status, usage and limit (GB as MB)", () => {
    expect(parse_sim(API_SIM, NOW)).toEqual({
        status: "enabled",
        consumed_mb: 10.331943,
        data_limit_mb: 1024,
        limit_source: "sim",
        group_id: "dde14850-0000-0000-0000-000000000000",
        fetched_at: NOW,
    });
    expect(parse_sim(undefined, NOW).status).toBe("unknown");
});

test("classify_silence", () => {
    const sim = (fields: Partial<SimStatus>): SimStatus => ({
        status: "enabled",
        consumed_mb: 10,
        data_limit_mb: 200,
        limit_source: "group",
        group_id: null,
        fetched_at: NOW,
        ...fields,
    });
    expect(classify_silence(sim({}))).toBe("device_silent");
    expect(classify_silence(sim({ status: "disabled" }))).toBe("sim_problem");
    expect(classify_silence(sim({ status: "data_limit_exceeded" }))).toBe("sim_problem");
    expect(classify_silence(sim({ consumed_mb: 200 }))).toBe("sim_problem");
    expect(classify_silence(sim({ data_limit_mb: null }))).toBe("device_silent");
    expect(classify_silence(null)).toBe("unknown");
});

test("get_sim_status caches for SIM_MAX_AGE_MS", async () => {
    const kv = memory_kv();
    let calls = 0;
    const fetch_sim = async () => {
        calls++;
        return { data: API_SIM };
    };
    await get_sim_status(kv, API_SIM.id, fetch_sim, NOW);
    await get_sim_status(kv, API_SIM.id, fetch_sim, NOW + SIM_MAX_AGE_MS - 1);
    expect(calls).toBe(1);
    await get_sim_status(kv, API_SIM.id, fetch_sim, NOW + SIM_MAX_AGE_MS);
    expect(calls).toBe(2);
});

test("get_sim_status falls back to the stale cache when the API fails", async () => {
    const kv = memory_kv();
    await get_sim_status(kv, API_SIM.id, async () => ({ data: API_SIM }), NOW);
    const failing = async () => {
        throw new Error("503");
    };
    const status = await get_sim_status(kv, API_SIM.id, failing, NOW + 10 * SIM_MAX_AGE_MS);
    expect(status?.status).toBe("enabled");
    expect(await get_sim_status(memory_kv(), API_SIM.id, failing, NOW)).toBeNull();
});

test("get_sim_status uses the group's limit when the SIM has none", async () => {
    const no_limit = { ...API_SIM, data_limit: null };
    const fetch_sim = async () => ({ data: no_limit });
    const fetch_group = async () => ({ data: { data_limit: { amount: "200", unit: "MB" } } });
    const status = await get_sim_status(memory_kv(), API_SIM.id, fetch_sim, NOW, fetch_group);
    expect(status?.data_limit_mb).toBe(200);
    expect(status?.limit_source).toBe("group");

    // a failed group read leaves the limit unknown; the status itself still comes back.
    const failing = async () => {
        throw new Error("503");
    };
    const partial = await get_sim_status(memory_kv(), API_SIM.id, fetch_sim, NOW, failing);
    expect(partial?.status).toBe("enabled");
    expect(partial?.data_limit_mb).toBeNull();
});
