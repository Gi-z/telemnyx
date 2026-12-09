#pragma once

// telemetry: readings, seq numbering, JSON, signing and the ingest response.
// Pure C (libc, cJSON, mbedTLS). No ESP-IDF headers, so it builds and is tested on the host.
// Wire format: schema/telemetry.v1.schema.json. Response contract: handoff 6.1.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TELEMETRY_SCHEMA_VERSION 1
#define TELEMETRY_MAX_BATCH 20         // readings per POST
#define TELEMETRY_DEVICE_ID_MAX 32     // chars, without NUL
#define TELEMETRY_RESET_REASON_MAX 15  // chars, without NUL
#define TELEMETRY_READING_JSON_MAX 384 // bytes, one reading with every optional field
#define TELEMETRY_SEQ_BLOCK 100        // seq numbers reserved per NVS write
#define TELEMETRY_HMAC_HEX_LEN 64      // SHA-256 as lowercase hex, without NUL
#define TELEMETRY_KEY_ID_MAX 16        // chars, without NUL
#define TELEMETRY_SECRET_LEN 32        // bytes, HMAC key
#define TELEMETRY_INGEST_URL_MAX 128   // chars, without NUL

#define CFG_INTERVAL_MIN 5    // s
#define CFG_INTERVAL_MAX 3600 // s
#define CFG_CONN_MODE_MAX 2   // 0 fresh, 1 keepalive, 2 resume

typedef struct {
    uint32_t boot_id;
    uint32_t seq;
    int64_t ts_ms; // ms since epoch, 0 when !ts_synced
    bool ts_synced;
    int64_t uptime_ms;
    float temp_c;
    float rh_pct;
    float pressure_hpa;
    uint32_t motion_count;
    int32_t wifi_rssi_dbm;
    uint32_t queue_depth;
    // optional. sent only when set.
    // "" = not sent. set on the first reading after boot only.
    char reset_reason[TELEMETRY_RESET_REASON_MAX + 1];
    uint32_t dropped; // 0 = not sent
    uint32_t cfg_ver; // 0 = not sent
} reading_t;

// what nvs.bin provisions (firmware/tools/gen_nvs.py). the secret is never logged.
typedef struct {
    char device_id[TELEMETRY_DEVICE_ID_MAX + 1];
    char key_id[TELEMETRY_KEY_ID_MAX + 1];
    uint8_t secret[TELEMETRY_SECRET_LEN];
    char ingest_url[TELEMETRY_INGEST_URL_MAX + 1];
} device_identity_t;

// -- seq numbering (handoff 5.3) --
// every seq handed out is below a ceiling that is already saved in NVS, so seq never repeats
// after a crash or power loss. a reboot skips to the saved ceiling; boot_id explains the gap.
typedef struct {
    uint32_t seq;      // next seq to hand out
    uint32_t seq_ceil; // must be saved in NVS before any seq >= the old value is used
} seq_state_t;

// boot: start at the saved ceiling and reserve a new block. the caller must save s->seq_ceil.
void seq_boot(seq_state_t *s, uint32_t saved_ceil);

// hands out the next seq. sets *save_ceil when the ceiling moved: the caller must save
// s->seq_ceil (before the reading is stored, so a crash can't reuse it).
uint32_t seq_take(seq_state_t *s, bool *save_ceil);

// -- JSON --
bool is_valid_device_id(const char *device_id);
// ^[a-z0-9-]{1,16}$. sent as the X-Key-Id header.
bool is_valid_key_id(const char *key_id);

// one reading as a JSON object. returns the length written (without NUL), or -1 if the
// reading is invalid (bad device_id, non-finite float) or doesn't fit.
int build_reading_json(const reading_t *r, const char *device_id, char *out, size_t out_len);

// count readings as a JSON array "[...]". 1 <= count <= TELEMETRY_MAX_BATCH.
// returns the length written (without NUL), or -1.
int build_batch_json(
    const reading_t *readings, int count, const char *device_id, char *out, size_t out_len
);

// -- signing --
// lowercase hex HMAC-SHA256(key, body). out must hold TELEMETRY_HMAC_HEX_LEN + 1. returns 0 or -1.
int sign_body(const uint8_t *key, size_t key_len, const char *body, size_t body_len, char *out);

// -- ingest response (handoff 6.1) --
typedef enum {
    OUTCOME_UNKNOWN = 0, // missing or not one of the below: keep the reading and retry
    OUTCOME_ACCEPTED,
    OUTCOME_LATE,
    OUTCOME_DUPLICATE,
    OUTCOME_REJECTED
} outcome_t;

typedef struct {
    uint32_t seq;
    outcome_t outcome;
} result_t;

typedef struct {
    result_t results[TELEMETRY_MAX_BATCH];
    int result_count;
    bool alert;
    int64_t server_ts;
    bool has_cfg;      // true only when cfg was present and every value was in range
    bool cfg_rejected; // cfg was present but out of range or malformed (log it, ignore it)
    uint32_t cfg_ver;
    uint32_t cfg_interval_s;
    uint32_t cfg_conn_mode;
} ingest_response_t;

// parses the body of a 200 response. returns 0, or -1 if it isn't the expected shape.
int parse_ingest_response(const char *body, size_t body_len, ingest_response_t *out);

// true when the reading can leave the queue: accepted, late, duplicate or rejected.
bool outcome_removes_reading(outcome_t outcome);
const char *outcome_name(outcome_t outcome);
