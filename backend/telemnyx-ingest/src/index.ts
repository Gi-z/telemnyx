// telemnyx-ingest: POST /ingest (handoff 6.1) and GET /healthz. Owns the Device actor.
//
//   size cap -> device lookup (KV) -> HMAC -> parse -> per-reading schema check
//   -> one Device actor call -> response (+ cfg from KV) -> one log line per reading
//
// Every failure answers with a status the firmware understands (uplink.c): 401 keeps the
// readings and waits, 400 retries then drops the batch, 5xx keeps them and backs off.

import { verify_signature } from "../../shared/auth";
import {
    cfg_needed,
    DEVICE_ID,
    KEY_ID,
    MAX_BODY_BYTES,
    merge_results,
    parse_alert_config,
    parse_batch,
    parse_device_cfg,
    parse_device_record,
} from "../../shared/ingest";
import { Device } from "./device";

export { Device };

const BUILD_SHA = process.env.BUILD_SHA ?? "dev";

function log(fields: Record<string, unknown>) {
    console.log(JSON.stringify(fields));
}

// with a Content-Length: without one the response is chunked, and esp_http_client reads past
// the body looking for the last chunk (mbedtls -0x7100 errors on the board, twice per POST).
function json(status: number, body: unknown): Response {
    const bytes = new TextEncoder().encode(JSON.stringify(body));
    return new Response(bytes, {
        status,
        headers: { "content-type": "application/json", "content-length": String(bytes.length) },
    });
}

async function handle_ingest(req: Request, env: Env): Promise<Response> {
    const start_ms = Date.now();

    // 1. size. the header first (cheap), then the real length.
    const declared = Number(req.headers.get("content-length") ?? "0");
    if (declared > MAX_BODY_BYTES) {
        return json(413, { error: "body too large" });
    }
    const body = new Uint8Array(await req.arrayBuffer());
    if (body.length > MAX_BODY_BYTES) {
        return json(413, { error: "body too large" });
    }

    // 2. who claims to be sending.
    const device_id = req.headers.get("x-device-id") ?? "";
    const key_id = req.headers.get("x-key-id") ?? "";
    const signature = req.headers.get("x-signature") ?? "";
    if (!DEVICE_ID.test(device_id) || !KEY_ID.test(key_id)) {
        log({ evt: "auth_fail", why: "bad_headers" });
        return json(401, { error: "unauthorized" });
    }

    // the device record and both configs are independent reads: one round of KV.
    const [device_raw, alerts_raw, cfg_raw] = await Promise.all([
        env.IOT.get(`device/${device_id}`),
        env.IOT.get("config/alerts"),
        env.IOT.get(`config/device/${device_id}`),
    ]);

    const record = parse_device_record(device_raw);
    if (record === null) {
        log({ evt: "auth_fail", why: "unknown_device", device: device_id });
        return json(401, { error: "unauthorized" });
    }
    const key_hex = record.keys[key_id];
    if (key_hex === undefined) {
        log({ evt: "auth_fail", why: "unknown_kid", device: device_id, kid: key_id });
        return json(401, { error: "unauthorized" });
    }

    // 3. signature over the exact bytes received. constant-time compare (auth.ts).
    if (!(await verify_signature(key_hex, body, signature))) {
        log({ evt: "auth_fail", why: "bad_sig", device: device_id, kid: key_id });
        return json(401, { error: "unauthorized" });
    }

    // 4-5. parse; per-reading checks become "rejected" results.
    const parsed = parse_batch(new TextDecoder().decode(body), device_id);
    if (typeof parsed === "string") {
        log({ evt: "bad_request", device: device_id, why: parsed });
        return json(400, { error: parsed });
    }

    const alerts = parse_alert_config(alerts_raw);
    if (alerts.bad.length > 0) {
        log({ evt: "config_ignored", key: "config/alerts", fields: alerts.bad });
    }

    // 6. one actor call for the whole batch.
    const now_ms = Date.now();
    const device = env.DEVICE.idFromName(device_id);
    const reply = await device.ingest(parsed.valid, parsed.rejected, alerts.config, now_ms);

    const results = merge_results(parsed.slots, reply.results);
    const response: Record<string, unknown> = {
        results,
        alert: reply.alert,
        state: reply.alert ? "alert" : "ok",
        server_ts: now_ms,
    };
    const cfg = parse_device_cfg(cfg_raw);
    if (cfg !== null && cfg_needed(cfg, parsed.valid)) {
        response.cfg = cfg;
    }

    // 8. one line per reading, and one per alert change.
    const latency_ms = Date.now() - start_ms;
    const by_seq = new Map(parsed.valid.map((r) => [r.seq, r]));
    for (const result of results) {
        const r = by_seq.get(result.seq);
        log({
            evt: "ingest",
            device: device_id,
            seq: result.seq,
            boot_id: r ? r.boot_id : null,
            outcome: result.outcome,
            reason: result.reason ?? null,
            batch: results.length,
            latency_ms,
            lag_ms: r && r.ts_synced ? now_ms - r.ts : null,
            ts_synced: r ? r.ts_synced : null,
        });
    }
    if (reply.transition !== null) {
        log({ evt: "alert_transition", device: device_id, ...reply.transition });
    }

    return json(200, response);
}

export default {
    async fetch(req: Request, env: Env): Promise<Response> {
        const url = new URL(req.url);

        // platform probes, then our own health route.
        if (url.pathname.startsWith("/health/") || url.pathname === "/health") {
            return new Response("ok");
        }
        if (url.pathname === "/healthz" && req.method === "GET") {
            return json(200, { ok: true, build: BUILD_SHA });
        }

        if (url.pathname === "/ingest" && req.method === "POST") {
            try {
                return await handle_ingest(req, env);
            } catch (e) {
                // KV or actor failure: 5xx, so the device keeps the readings and retries.
                log({ evt: "ingest_error", error: String(e) });
                return json(500, { error: "internal error" });
            }
        }

        return json(404, { error: "not found" });
    },
};
