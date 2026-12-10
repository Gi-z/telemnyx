// The Device actor: one instance per device_id, holding that device's seq window, alert state
// and counters (handoff 6.2). Calls to one instance run one at a time, and a call's storage
// writes commit together when it returns, so two batches from the same device can't interleave.
//
// telemnyx-ingest owns this class. telemnyx-query reaches the same instances through its own
// binding (shared actor) and only calls read_state().

import { StatefulActor, type AlarmInfo } from "@telnyx/edge-runtime";
import { parse_alert_config, parse_device_record } from "../../shared/ingest";
import {
    apply_batch,
    new_device_state,
    type AlertConfig,
    type AlertTransition,
    type DeviceState,
    type Reading,
    type Result,
} from "../../shared/logic";
import { classify_silence, get_sim_status } from "../../shared/sim";

const STATE_KEY = "state";

export interface IngestReply {
    results: Result[];
    alert: boolean;
    transition: AlertTransition | null;
}

export class Device extends StatefulActor<Env> {
    async _load(): Promise<DeviceState> {
        return (await this.ctx.storage.get<DeviceState>(STATE_KEY)) ?? new_device_state();
    }

    // one POST's valid readings, in one call. rejected_before: readings ingest already rejected
    // (schema, device mismatch), counted here so the counters cover the whole request.
    async ingest(
        readings: Reading[],
        rejected_before: number,
        config: AlertConfig,
        now_ms: number
    ): Promise<IngestReply> {
        const state = await this._load();
        const { results, transition } = apply_batch(
            state,
            readings,
            rejected_before,
            config,
            now_ms
        );
        await this.ctx.storage.put(STATE_KEY, state);

        // watchdog: fires only if no batch arrives for silent_after_s. each batch pushes it out.
        await this.ctx.storage.setAlarm(now_ms + config.silent_after_s * 1000);

        return { results, alert: state.alert.active, transition };
    }

    // for /devices/:id and /metrics. null if this device has never sent anything.
    async read_state(): Promise<DeviceState | null> {
        return (await this.ctx.storage.get<DeviceState>(STATE_KEY)) ?? null;
    }

    // no batch for silent_after_s: mark the device silent and say why (device or SIM).
    // at-least-once delivery, so it re-checks state first and never throws.
    async alarm(info: AlarmInfo): Promise<void> {
        const device_id = this.ctx.id;
        const now_ms = Date.now();

        try {
            const state = await this.ctx.storage.get<DeviceState>(STATE_KEY);
            if (!state || state.status === "silent") {
                return; // never seen, or already handled (a redelivery)
            }

            const { config } = parse_alert_config(await this.env.IOT.get("config/alerts"));
            const silent_ms = now_ms - state.last_seen_ms;
            if (silent_ms < config.silent_after_s * 1000) {
                // a batch arrived after this alarm was set (or the config changed). wait again.
                await this.ctx.storage.setAlarm(state.last_seen_ms + config.silent_after_s * 1000);
                return;
            }

            const record = parse_device_record(await this.env.IOT.get(`device/${device_id}`));
            let sim = null;
            if (record && record.sim_card_id) {
                sim = await get_sim_status(
                    this.env.IOT,
                    record.sim_card_id,
                    (id) => this.env.TELNYX.simCards.retrieve(id),
                    now_ms,
                    (id) => this.env.TELNYX.simCardGroups.retrieve(id)
                );
            }
            const silent_class = classify_silence(sim);

            state.status = "silent";
            state.silent_class = silent_class;
            await this.ctx.storage.put(STATE_KEY, state);

            console.log(
                JSON.stringify({
                    evt: "watchdog",
                    device: device_id,
                    class: silent_class,
                    silent_s: Math.round(silent_ms / 1000),
                    sim_status: sim ? sim.status : null,
                    sim_consumed_mb: sim ? sim.consumed_mb : null,
                    retry: info.isRetry,
                })
            );
        } catch (e) {
            // a throw would be retried 3 times a second apart, then the alarm is lost. log
            // instead; the next batch sets a new alarm anyway.
            console.log(
                JSON.stringify({ evt: "watchdog_failed", device: device_id, error: String(e) })
            );
        }
    }
}
