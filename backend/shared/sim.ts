// SIM status for the watchdog, /devices/:id and /metrics (handoff 6.4). Fetched through the
// Telnyx API binding, cached in KV for SIM_MAX_AGE_MS. Never called on the ingest path.
//
// The platform calls are passed in (fetch_sim, kv), so the parsing and the classification run
// in unit tests without the platform.

export const SIM_MAX_AGE_MS = 60000;

export interface SimStatus {
    status: string; // "enabled", "disabled", "data_limit_exceeded", ... or "unknown"
    consumed_mb: number | null; // this billing period
    data_limit_mb: number | null; // the SIM's own limit, else its group's; null if neither
    limit_source: "sim" | "group" | null;
    group_id: string | null;
    fetched_at: number; // server ms
}

export interface KvStore {
    get(key: string): Promise<string | null>;
    put(key: string, value: string): Promise<void>;
}

function to_mb(amount: unknown): number | null {
    if (typeof amount !== "object" || amount === null) {
        return null;
    }
    const a = amount as { amount?: unknown; unit?: unknown };
    const value = typeof a.amount === "string" ? parseFloat(a.amount) : NaN;
    if (!Number.isFinite(value)) {
        return null;
    }
    return a.unit === "GB" ? value * 1024 : value;
}

// the fields we use from a GET /sim_cards/{id} "data" object.
export function parse_sim(data: unknown, now_ms: number): SimStatus {
    const sim = (typeof data === "object" && data !== null ? data : {}) as Record<string, unknown>;
    const status = sim.status as { value?: unknown } | undefined;
    return {
        status: typeof status?.value === "string" ? status.value : "unknown",
        consumed_mb: to_mb(sim.current_billing_period_consumed_data),
        data_limit_mb: to_mb(sim.data_limit),
        limit_source: to_mb(sim.data_limit) !== null ? "sim" : null,
        group_id: typeof sim.sim_card_group_id === "string" ? sim.sim_card_group_id : null,
        fetched_at: now_ms,
    };
}

// why a device went quiet: the SIM can't carry data, or the SIM is fine and the device (or its
// hotspot) is the problem. "unknown" when the SIM status couldn't be read.
export type SilenceClass = "device_silent" | "sim_problem" | "unknown";

export function classify_silence(sim: SimStatus | null): SilenceClass {
    if (sim === null || sim.status === "unknown") {
        return "unknown";
    }
    if (sim.status !== "enabled") {
        return "sim_problem"; // disabled, standby, data_limit_exceeded, ...
    }
    const limit = sim.data_limit_mb;
    if (limit !== null && sim.consumed_mb !== null && sim.consumed_mb >= limit) {
        return "sim_problem";
    }
    return "device_silent";
}

// a SIM without its own limit uses its group's (ours: 200 MB on the Default group). a failed
// group read leaves the limit unknown rather than failing the status.
async function add_group_limit(sim: SimStatus, fetch_group: (id: string) => Promise<unknown>) {
    try {
        const response = (await fetch_group(sim.group_id as string)) as { data?: unknown };
        const group = (response?.data ?? {}) as { data_limit?: unknown };
        const limit = to_mb(group.data_limit);
        if (limit !== null) {
            sim.data_limit_mb = limit;
            sim.limit_source = "group";
        }
    } catch (e) {
        console.log(JSON.stringify({ evt: "sim_group_fetch_failed", error: String(e) }));
    }
}

// the cached status if fresh enough, else a new one from the API (and cached). null if the API
// fails and there's no cache: the caller shows "unknown" rather than failing.
export async function get_sim_status(
    kv: KvStore,
    sim_card_id: string,
    fetch_sim: (id: string) => Promise<unknown>,
    now_ms: number,
    fetch_group?: (id: string) => Promise<unknown>
): Promise<SimStatus | null> {
    const key = `sim/${sim_card_id}`;
    let cached: SimStatus | null = null;
    const raw = await kv.get(key);
    if (raw !== null) {
        try {
            cached = JSON.parse(raw) as SimStatus;
        } catch {
            cached = null;
        }
    }
    if (cached !== null && now_ms - cached.fetched_at < SIM_MAX_AGE_MS) {
        return cached;
    }

    try {
        const response = (await fetch_sim(sim_card_id)) as { data?: unknown };
        const fresh = parse_sim(response?.data, now_ms);
        if (fresh.data_limit_mb === null && fresh.group_id !== null && fetch_group) {
            await add_group_limit(fresh, fetch_group);
        }
        await kv.put(key, JSON.stringify(fresh));
        return fresh;
    } catch (e) {
        console.log(JSON.stringify({ evt: "sim_fetch_failed", sim_card_id, error: String(e) }));
        return cached;
    }
}
