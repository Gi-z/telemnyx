#include "telemetry.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "mbedtls/md.h"

// -- seq numbering --

void seq_boot(seq_state_t *s, uint32_t saved_ceil) {
    s->seq = saved_ceil;
    s->seq_ceil = saved_ceil + TELEMETRY_SEQ_BLOCK;
}

uint32_t seq_take(seq_state_t *s, bool *save_ceil) {
    *save_ceil = false;

    // out of reserved numbers: reserve the next block before handing this one out.
    if (s->seq >= s->seq_ceil) {
        s->seq_ceil = s->seq + TELEMETRY_SEQ_BLOCK;
        *save_ceil = true;
    }

    uint32_t seq = s->seq;
    s->seq++;
    return seq;
}

// -- JSON --

bool is_valid_device_id(const char *device_id) {
    // ^[a-z0-9-]{1,32}$, so it never needs escaping in JSON.
    size_t len = strlen(device_id);
    if (len < 1 || len > TELEMETRY_DEVICE_ID_MAX) {
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        char c = device_id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }

    return true;
}

bool is_valid_key_id(const char *key_id) {
    size_t len = strlen(key_id);
    if (len < 1 || len > TELEMETRY_KEY_ID_MAX) {
        return false;
    }

    // same characters as device_id, shorter.
    return is_valid_device_id(key_id);
}

static bool is_valid_reset_reason(const char *reason) {
    // our own names from esp_reset_reason(), e.g. "power_on", "panic". [a-z_]{1,15}.
    size_t len = strlen(reason);
    if (len < 1 || len > TELEMETRY_RESET_REASON_MAX) {
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        char c = reason[i];
        if (!((c >= 'a' && c <= 'z') || c == '_')) {
            return false;
        }
    }

    return true;
}

// true when snprintf wrote n bytes and they fit in the space that was left.
static bool fits(int n, size_t space) {
    return n >= 0 && (size_t) n < space;
}

int build_reading_json(const reading_t *r, const char *device_id, char *out, size_t out_len) {
    if (!is_valid_device_id(device_id)) {
        return -1;
    }
    // NaN or inf would make invalid JSON.
    if (!isfinite(r->temp_c) || !isfinite(r->rh_pct) || !isfinite(r->pressure_hpa)) {
        return -1;
    }

    // never send a made-up timestamp.
    int64_t ts = r->ts_synced ? r->ts_ms : 0;

    int len = snprintf(
        out,
        out_len,
        "{\"v\":%d,\"device_id\":\"%s\",\"boot_id\":%" PRIu32 ",\"seq\":%" PRIu32
        ",\"ts\":%" PRId64 ",\"ts_synced\":%s,\"uptime_ms\":%" PRId64
        ",\"temp_c\":%.2f,\"rh_pct\":%.1f,\"pressure_hpa\":%.1f"
        ",\"motion_count\":%" PRIu32 ",\"wifi_rssi_dbm\":%" PRId32 ",\"queue_depth\":%" PRIu32,
        TELEMETRY_SCHEMA_VERSION,
        device_id,
        r->boot_id,
        r->seq,
        ts,
        r->ts_synced ? "true" : "false",
        r->uptime_ms,
        r->temp_c,
        r->rh_pct,
        r->pressure_hpa,
        r->motion_count,
        r->wifi_rssi_dbm,
        r->queue_depth
    );
    if (!fits(len, out_len)) {
        return -1;
    }

    int n = 0;
    if (r->reset_reason[0] != 0) {
        if (!is_valid_reset_reason(r->reset_reason)) {
            return -1;
        }
        n = snprintf(out + len, out_len - len, ",\"reset_reason\":\"%s\"", r->reset_reason);
        if (!fits(n, out_len - len)) {
            return -1;
        }
        len += n;
    }
    if (r->dropped > 0) {
        n = snprintf(out + len, out_len - len, ",\"dropped\":%" PRIu32, r->dropped);
        if (!fits(n, out_len - len)) {
            return -1;
        }
        len += n;
    }
    if (r->cfg_ver > 0) {
        n = snprintf(out + len, out_len - len, ",\"cfg_ver\":%" PRIu32, r->cfg_ver);
        if (!fits(n, out_len - len)) {
            return -1;
        }
        len += n;
    }

    n = snprintf(out + len, out_len - len, "}");
    if (!fits(n, out_len - len)) {
        return -1;
    }

    return len + n;
}

int build_batch_json(
    const reading_t *readings, int count, const char *device_id, char *out, size_t out_len
) {
    if (count < 1 || count > TELEMETRY_MAX_BATCH || out_len < 3) {
        return -1;
    }

    // room is kept for the closing "]" and NUL throughout.
    int len = 0;
    out[len++] = '[';

    for (int i = 0; i < count; i++) {
        if (i > 0) {
            if ((size_t) len + 2 >= out_len) {
                return -1;
            }
            out[len++] = ',';
        }

        int written = build_reading_json(&readings[i], device_id, out + len, out_len - len - 1);
        if (written < 0) {
            return -1;
        }
        len += written;
    }

    out[len++] = ']';
    out[len] = 0;

    return len;
}

// -- signing --

int sign_body(const uint8_t *key, size_t key_len, const char *body, size_t body_len, char *out) {
    uint8_t mac[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md == NULL) {
        return -1;
    }

    if (mbedtls_md_hmac(md, key, key_len, (const uint8_t *) body, body_len, mac) != 0) {
        return -1;
    }

    const char *hex = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[mac[i] >> 4];
        out[i * 2 + 1] = hex[mac[i] & 0x0f];
    }
    out[TELEMETRY_HMAC_HEX_LEN] = 0;

    return 0;
}

// -- ingest response --

const char *outcome_name(outcome_t outcome) {
    switch (outcome) {
    case OUTCOME_ACCEPTED:
        return "accepted";
    case OUTCOME_LATE:
        return "late";
    case OUTCOME_DUPLICATE:
        return "duplicate";
    case OUTCOME_REJECTED:
        return "rejected";
    default:
        return "unknown";
    }
}

bool outcome_removes_reading(outcome_t outcome) {
    return outcome == OUTCOME_ACCEPTED || outcome == OUTCOME_LATE || outcome == OUTCOME_DUPLICATE
        || outcome == OUTCOME_REJECTED;
}

static outcome_t outcome_from_name(const char *name) {
    if (strcmp(name, "accepted") == 0) {
        return OUTCOME_ACCEPTED;
    } else if (strcmp(name, "late") == 0) {
        return OUTCOME_LATE;
    } else if (strcmp(name, "duplicate") == 0) {
        return OUTCOME_DUPLICATE;
    } else if (strcmp(name, "rejected") == 0) {
        return OUTCOME_REJECTED;
    }

    return OUTCOME_UNKNOWN;
}

// a JSON number that is a whole number in 0..UINT32_MAX.
static bool get_u32(const cJSON *item, uint32_t *value) {
    if (!cJSON_IsNumber(item)) {
        return false;
    }

    double d = item->valuedouble;
    if (d < 0 || d > (double) UINT32_MAX || d != floor(d)) {
        return false;
    }

    *value = (uint32_t) d;
    return true;
}

static void parse_cfg(const cJSON *cfg, ingest_response_t *out) {
    uint32_t ver = 0;
    uint32_t interval_s = 0;
    uint32_t conn_mode = 0;

    if (!cJSON_IsObject(cfg) || !get_u32(cJSON_GetObjectItemCaseSensitive(cfg, "ver"), &ver)
        || !get_u32(cJSON_GetObjectItemCaseSensitive(cfg, "interval_s"), &interval_s)
        || !get_u32(cJSON_GetObjectItemCaseSensitive(cfg, "conn_mode"), &conn_mode)) {
        out->cfg_rejected = true;
        return;
    }

    if (ver == 0 || interval_s < CFG_INTERVAL_MIN || interval_s > CFG_INTERVAL_MAX
        || conn_mode > CFG_CONN_MODE_MAX) {
        out->cfg_rejected = true;
        return;
    }

    out->has_cfg = true;
    out->cfg_ver = ver;
    out->cfg_interval_s = interval_s;
    out->cfg_conn_mode = conn_mode;
}

// reads everything out of an already-parsed response. returns 0, or -1 if the shape is wrong.
static int read_ingest_response(const cJSON *root, ingest_response_t *out) {
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(root, "results");
    const cJSON *alert = cJSON_GetObjectItemCaseSensitive(root, "alert");
    if (!cJSON_IsArray(results) || !cJSON_IsBool(alert)) {
        return -1;
    }

    int count = cJSON_GetArraySize(results);
    if (count > TELEMETRY_MAX_BATCH) {
        return -1;
    }

    for (int i = 0; i < count; i++) {
        const cJSON *item = cJSON_GetArrayItem(results, i);
        const cJSON *outcome = cJSON_GetObjectItemCaseSensitive(item, "outcome");

        if (!get_u32(cJSON_GetObjectItemCaseSensitive(item, "seq"), &out->results[i].seq)) {
            return -1;
        }

        // an unknown outcome isn't an error: that reading stays queued and is retried.
        out->results[i].outcome = OUTCOME_UNKNOWN;
        if (cJSON_IsString(outcome)) {
            out->results[i].outcome = outcome_from_name(outcome->valuestring);
        }
    }
    out->result_count = count;
    out->alert = cJSON_IsTrue(alert);

    const cJSON *server_ts = cJSON_GetObjectItemCaseSensitive(root, "server_ts");
    if (cJSON_IsNumber(server_ts)) {
        out->server_ts = (int64_t) server_ts->valuedouble;
    }

    const cJSON *cfg = cJSON_GetObjectItemCaseSensitive(root, "cfg");
    if (cfg != NULL) {
        parse_cfg(cfg, out);
    }

    return 0;
}

int parse_ingest_response(const char *body, size_t body_len, ingest_response_t *out) {
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_ParseWithLength(body, body_len);
    if (root == NULL) {
        return -1;
    }

    int result = read_ingest_response(root, out);
    cJSON_Delete(root);

    if (result != 0) {
        // don't leave half-filled results behind.
        memset(out, 0, sizeof(*out));
    }

    return result;
}
