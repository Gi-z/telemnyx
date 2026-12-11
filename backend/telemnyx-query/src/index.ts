// telemnyx-query: GET /devices/:id, GET /metrics and GET /healthz (handoff 6.3). Public reads:
// the output has no keys and no SIM card id.
//
// The Device actor is shared: telemnyx-ingest ships the class and this function reaches the
// same instances through its own DEVICE binding. Nothing here imports the class, so the bundle
// stays class-free (Shared Actors doc).
//
// /metrics fans out: one actor call and one SIM status per device in KV. Fine for a handful of
// devices; ARCHITECTURE.md has the 10k-device answer.

import type { ActorNamespace, ActorStub, IdFromNameOptions } from "@telnyx/edge-runtime";
import { DEVICE_ID, parse_alert_config, parse_device_record } from "../../shared/ingest";
import type { AlertConfig, DeviceState } from "../../shared/logic";
import {
    device_health,
    fleet_summary,
    sim_health,
    type DeviceHealth,
    type SimHealth,
} from "../../shared/metrics";
import { get_sim_status } from "../../shared/sim";

const BUILD_SHA = process.env.BUILD_SHA ?? "dev";
const DEVICE_PREFIX = "device/";

// the read surface of the Device class in telemnyx-ingest/src/device.ts.
type DeviceStub = ActorStub & {
    read_state(): Promise<DeviceState | null>;
};
interface DeviceNamespace extends ActorNamespace {
    idFromName(name: string, options?: IdFromNameOptions): DeviceStub;
}

interface DeviceView {
    device_id: string;
    device_health: DeviceHealth;
    sim_health: SimHealth;
}

function log(fields: Record<string, unknown>) {
    console.log(JSON.stringify(fields));
}

// Any origin may read: the data is already public, and this lets tools/dashboard/index.html be
// opened as a file. GET with no custom headers needs no preflight, so no OPTIONS handler.
function json(status: number, body: unknown): Response {
    return Response.json(body, { status, headers: { "Access-Control-Allow-Origin": "*" } });
}

// one device: actor state and SIM status, read in parallel. record: the KV device/{id} value.
async function read_device(
    env: Env,
    device_id: string,
    record_raw: string | null,
    config: AlertConfig,
    now_ms: number
): Promise<{ view: DeviceView; state: DeviceState | null }> {
    const devices = env.DEVICE as DeviceNamespace;
    const record = parse_device_record(record_raw);

    const [state, sim] = await Promise.all([
        devices.idFromName(device_id).read_state(),
        record && record.sim_card_id
            ? get_sim_status(
                  env.IOT,
                  record.sim_card_id,
                  (id) => env.TELNYX.simCards.retrieve(id),
                  now_ms,
                  (id) => env.TELNYX.simCardGroups.retrieve(id)
              )
            : Promise.resolve(null),
    ]);

    return {
        view: {
            device_id,
            device_health: device_health(state, config, now_ms),
            sim_health: sim_health(sim, now_ms),
        },
        state,
    };
}

async function alert_config(env: Env): Promise<AlertConfig> {
    return parse_alert_config(await env.IOT.get("config/alerts")).config;
}

async function handle_device(env: Env, device_id: string): Promise<Response> {
    if (!DEVICE_ID.test(device_id)) {
        return json(404, { error: "not found" });
    }
    const [record_raw, config] = await Promise.all([
        env.IOT.get(`${DEVICE_PREFIX}${device_id}`),
        alert_config(env),
    ]);
    if (record_raw === null) {
        return json(404, { error: "not found" });
    }

    const now_ms = Date.now();
    const { view, state } = await read_device(env, device_id, record_raw, config, now_ms);
    return json(200, {
        ...view,
        server_ts: now_ms,
        // the last readings (up to 60), for a quick look at the trend.
        window: state ? state.window : [],
    });
}

// every device id in KV, all pages.
async function list_devices(env: Env): Promise<string[]> {
    const ids: string[] = [];
    let cursor: string | undefined = undefined;
    do {
        const page = await env.IOT.list({ prefix: DEVICE_PREFIX, cursor });
        for (const key of page.keys) {
            const id = key.name.slice(DEVICE_PREFIX.length);
            if (DEVICE_ID.test(id)) {
                ids.push(id);
            }
        }
        cursor = page.list_complete ? undefined : page.cursor;
    } while (cursor);
    return ids.sort();
}

async function handle_metrics(env: Env): Promise<Response> {
    const start_ms = Date.now();
    const [ids, config] = await Promise.all([list_devices(env), alert_config(env)]);
    const now_ms = Date.now();

    // one failing device shouldn't hide the rest: it shows as never_seen with an error.
    const results = await Promise.all(
        ids.map(async (id) => {
            try {
                const raw = await env.IOT.get(`${DEVICE_PREFIX}${id}`);
                return { ...(await read_device(env, id, raw, config, now_ms)), error: null };
            } catch (e) {
                log({ evt: "metrics_device_failed", device: id, error: String(e) });
                return {
                    view: {
                        device_id: id,
                        device_health: device_health(null, config, now_ms),
                        sim_health: sim_health(null, now_ms),
                    },
                    state: null,
                    error: "read failed",
                };
            }
        })
    );

    const fleet = fleet_summary(
        results.map((r) => r.state),
        results.map((r) => r.view.device_health),
        now_ms
    );
    const devices: Record<string, unknown> = {};
    for (const r of results) {
        devices[r.view.device_id] = {
            device_health: r.view.device_health,
            sim_health: r.view.sim_health,
            ...(r.error ? { error: r.error } : {}),
        };
    }

    log({ evt: "metrics", devices: ids.length, took_ms: Date.now() - start_ms });
    return json(200, {
        server_ts: now_ms,
        window_s: 300,
        silent_after_s: config.silent_after_s,
        fleet,
        devices,
    });
}

export default {
    async fetch(req: Request, env: Env): Promise<Response> {
        const url = new URL(req.url);
        if (url.pathname.startsWith("/health/")) {
            return new Response("ok");
        }
        if (req.method !== "GET") {
            return json(405, { error: "method not allowed" });
        }

        try {
            if (url.pathname === "/healthz") {
                return json(200, { ok: true, build: BUILD_SHA });
            }
            if (url.pathname === "/metrics") {
                return await handle_metrics(env);
            }
            const m = url.pathname.match(/^\/devices\/([^/]+)$/);
            if (m) {
                return await handle_device(env, decodeURIComponent(m[1]));
            }
            return json(404, { error: "not found" });
        } catch (e) {
            log({ evt: "query_error", path: url.pathname, error: String(e) });
            return json(500, { error: "internal" });
        }
    },
};
