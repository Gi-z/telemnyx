#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "telemetry.h"
#include "unity.h"

#define FIXTURE_MAX 4096

static char fixture[FIXTURE_MAX];

void setUp(void) {}
void tearDown(void) {}

// reads schema/fixtures/<name> into fixture[], without the trailing newline.
static size_t read_fixture(const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", FIXTURES_DIR, name);

    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t len = fread(fixture, 1, sizeof(fixture) - 1, f);
    fclose(f);

    while (len > 0 && (fixture[len - 1] == '\n' || fixture[len - 1] == '\r')) {
        len--;
    }
    fixture[len] = 0;
    return len;
}

// the reading in schema/fixtures/valid/basic.json
static reading_t basic_reading() {
    reading_t r = {0};
    r.boot_id = 12;
    r.seq = 48211;
    r.ts_ms = 1765242000123LL;
    r.ts_synced = true;
    r.uptime_ms = 360012;
    r.temp_c = 4.62f;
    r.rh_pct = 71.3f;
    r.pressure_hpa = 849.2f;
    r.motion_count = 2;
    r.wifi_rssi_dbm = -48;
    r.queue_depth = 0;
    return r;
}

// -- seq numbering --

static void test_seq_first_boot_reserves_a_block(void) {
    seq_state_t s;
    bool save = false;

    seq_boot(&s, 0);
    TEST_ASSERT_EQUAL_UINT32(0, s.seq);
    TEST_ASSERT_EQUAL_UINT32(TELEMETRY_SEQ_BLOCK, s.seq_ceil);

    for (uint32_t i = 0; i < TELEMETRY_SEQ_BLOCK; i++) {
        TEST_ASSERT_EQUAL_UINT32(i, seq_take(&s, &save));
        TEST_ASSERT_FALSE(save);
    }

    // the 101st seq needs a new block first.
    TEST_ASSERT_EQUAL_UINT32(TELEMETRY_SEQ_BLOCK, seq_take(&s, &save));
    TEST_ASSERT_TRUE(save);
    TEST_ASSERT_EQUAL_UINT32(2 * TELEMETRY_SEQ_BLOCK, s.seq_ceil);
}

static void test_seq_never_repeats_across_crashes(void) {
    // simulate crashes at every point in a block: after a reboot, the next seq is always
    // above every seq used before the crash.
    for (uint32_t crash_after = 0; crash_after < 3 * TELEMETRY_SEQ_BLOCK; crash_after++) {
        seq_state_t s;
        bool save = false;
        uint32_t saved_ceil = 0;
        uint32_t highest_used = 0;

        seq_boot(&s, saved_ceil);
        saved_ceil = s.seq_ceil; // boot saves the new ceiling

        for (uint32_t i = 0; i <= crash_after; i++) {
            uint32_t seq = seq_take(&s, &save);
            if (save) {
                saved_ceil = s.seq_ceil;
            }
            TEST_ASSERT_TRUE(seq < saved_ceil); // only numbers below the saved ceiling
            highest_used = seq;
        }

        // crash, reboot from what was saved.
        seq_boot(&s, saved_ceil);
        TEST_ASSERT_TRUE(seq_take(&s, &save) > highest_used);
    }
}

// -- JSON --

static void test_device_id_rules(void) {
    TEST_ASSERT_TRUE(is_valid_device_id("esp32c6-01"));
    TEST_ASSERT_TRUE(is_valid_device_id("a"));
    TEST_ASSERT_TRUE(is_valid_device_id("abcdefghijklmnopqrstuvwxyz012345")); // 32
    TEST_ASSERT_FALSE(is_valid_device_id(""));
    TEST_ASSERT_FALSE(is_valid_device_id("abcdefghijklmnopqrstuvwxyz0123456")); // 33
    TEST_ASSERT_FALSE(is_valid_device_id("ESP32C6"));
    TEST_ASSERT_FALSE(is_valid_device_id("esp32_c6"));
    TEST_ASSERT_FALSE(is_valid_device_id("a\"b"));
}

static void test_key_id_rules(void) {
    TEST_ASSERT_TRUE(is_valid_key_id("k1"));
    TEST_ASSERT_TRUE(is_valid_key_id("abcdefghijklmnop")); // 16
    TEST_ASSERT_FALSE(is_valid_key_id(""));
    TEST_ASSERT_FALSE(is_valid_key_id("abcdefghijklmnopq")); // 17
    TEST_ASSERT_FALSE(is_valid_key_id("K1"));
    TEST_ASSERT_FALSE(is_valid_key_id("k 1"));
}

static void test_reading_json_matches_fixture(void) {
    char out[TELEMETRY_READING_JSON_MAX];
    reading_t r = basic_reading();

    int len = build_reading_json(&r, "esp32c6-01", out, sizeof(out));
    size_t expected_len = read_fixture("valid/basic.json");

    TEST_ASSERT_EQUAL_INT((int) expected_len, len);
    TEST_ASSERT_EQUAL_STRING(fixture, out);
}

static void test_reading_json_optional_fields_match_fixture(void) {
    char out[TELEMETRY_READING_JSON_MAX];
    reading_t r = {0};
    r.boot_id = 13;
    r.seq = 48300;
    r.ts_ms = 999; // not synced, so this must come out as 0
    r.ts_synced = false;
    r.uptime_ms = 2150;
    r.temp_c = -18.25f;
    r.rh_pct = 40.0f;
    r.pressure_hpa = 1012.4f;
    r.motion_count = 0;
    r.wifi_rssi_dbm = -61;
    r.queue_depth = 37;
    strcpy(r.reset_reason, "power_on");
    r.dropped = 4;
    r.cfg_ver = 3;

    int len = build_reading_json(&r, "esp32c6-01", out, sizeof(out));
    size_t expected_len = read_fixture("valid/first-after-boot.json");

    TEST_ASSERT_EQUAL_INT((int) expected_len, len);
    TEST_ASSERT_EQUAL_STRING(fixture, out);
}

static void test_reading_json_rejects_bad_input(void) {
    char out[TELEMETRY_READING_JSON_MAX];
    reading_t r = basic_reading();

    TEST_ASSERT_EQUAL_INT(-1, build_reading_json(&r, "Bad_Id", out, sizeof(out)));

    r.temp_c = NAN;
    TEST_ASSERT_EQUAL_INT(-1, build_reading_json(&r, "esp32c6-01", out, sizeof(out)));

    r = basic_reading();
    r.rh_pct = INFINITY;
    TEST_ASSERT_EQUAL_INT(-1, build_reading_json(&r, "esp32c6-01", out, sizeof(out)));

    r = basic_reading();
    strcpy(r.reset_reason, "Power-On");
    TEST_ASSERT_EQUAL_INT(-1, build_reading_json(&r, "esp32c6-01", out, sizeof(out)));
}

static void test_reading_json_never_overflows(void) {
    char out[TELEMETRY_READING_JSON_MAX];
    reading_t r = basic_reading();

    int full = build_reading_json(&r, "esp32c6-01", out, sizeof(out));
    TEST_ASSERT_TRUE(full > 0);

    // every buffer too small fails cleanly and never writes past its end.
    for (int size = 0; size <= full; size++) {
        char small[TELEMETRY_READING_JSON_MAX + 1];
        memset(small, 'X', sizeof(small));
        TEST_ASSERT_EQUAL_INT(-1, build_reading_json(&r, "esp32c6-01", small, size));
        TEST_ASSERT_EQUAL_CHAR('X', small[size]);
    }

    // exactly big enough (length + NUL) works.
    TEST_ASSERT_EQUAL_INT(full, build_reading_json(&r, "esp32c6-01", out, full + 1));
}

static void test_reading_json_worst_case_fits(void) {
    char out[TELEMETRY_READING_JSON_MAX];
    reading_t r = {0};
    r.boot_id = UINT32_MAX;
    r.seq = UINT32_MAX;
    r.ts_ms = INT64_MAX;
    r.ts_synced = true;
    r.uptime_ms = INT64_MAX;
    r.temp_c = -40.0f;
    r.rh_pct = 100.0f;
    r.pressure_hpa = 1100.0f;
    r.motion_count = UINT32_MAX;
    r.wifi_rssi_dbm = -127;
    r.queue_depth = UINT32_MAX;
    strcpy(r.reset_reason, "deep_sleep_xxxx"); // 15 chars
    r.dropped = UINT32_MAX;
    r.cfg_ver = UINT32_MAX;

    int len = build_reading_json(&r, "abcdefghijklmnopqrstuvwxyz012345", out, sizeof(out));
    TEST_ASSERT_TRUE(len > 0);
}

static void test_batch_json(void) {
    char out[2 * TELEMETRY_READING_JSON_MAX];
    reading_t readings[2] = {basic_reading(), basic_reading()};
    readings[1].seq = 48212;

    int len = build_batch_json(readings, 2, "esp32c6-01", out, sizeof(out));
    TEST_ASSERT_TRUE(len > 0);
    TEST_ASSERT_EQUAL_INT((int) strlen(out), len);
    TEST_ASSERT_EQUAL_CHAR('[', out[0]);
    TEST_ASSERT_EQUAL_CHAR(']', out[len - 1]);

    // it parses as an array of two readings in order.
    cJSON *root = cJSON_Parse(out);
    TEST_ASSERT_NOT_NULL(root);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(root));
    TEST_ASSERT_EQUAL_INT(
        48212, cJSON_GetObjectItem(cJSON_GetArrayItem(root, 1), "seq")->valueint
    );
    cJSON_Delete(root);

    // one reading is the fixture wrapped in [ ].
    char expected[FIXTURE_MAX + 2]; // fixture plus "[" and "]"
    read_fixture("valid/basic.json");
    snprintf(expected, sizeof(expected), "[%s]", fixture);
    build_batch_json(readings, 1, "esp32c6-01", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING(expected, out);
}

static void test_batch_json_limits(void) {
    static reading_t readings[TELEMETRY_MAX_BATCH + 1];
    static char out[TELEMETRY_MAX_BATCH * TELEMETRY_READING_JSON_MAX];
    for (int i = 0; i <= TELEMETRY_MAX_BATCH; i++) {
        readings[i] = basic_reading();
    }

    TEST_ASSERT_EQUAL_INT(-1, build_batch_json(readings, 0, "esp32c6-01", out, sizeof(out)));
    TEST_ASSERT_EQUAL_INT(
        -1, build_batch_json(readings, TELEMETRY_MAX_BATCH + 1, "esp32c6-01", out, sizeof(out))
    );

    int full = build_batch_json(readings, TELEMETRY_MAX_BATCH, "esp32c6-01", out, sizeof(out));
    TEST_ASSERT_TRUE(full > 0);

    // too small by one fails without writing past the end; exact fit works.
    char *tight = out;
    memset(tight, 'X', full + 2);
    TEST_ASSERT_EQUAL_INT(
        -1, build_batch_json(readings, TELEMETRY_MAX_BATCH, "esp32c6-01", tight, full)
    );
    TEST_ASSERT_EQUAL_CHAR('X', tight[full]);
    TEST_ASSERT_EQUAL_INT(
        full, build_batch_json(readings, TELEMETRY_MAX_BATCH, "esp32c6-01", tight, full + 1)
    );
}

// -- signing --

static void test_hmac_rfc4231_case_2(void) {
    char out[TELEMETRY_HMAC_HEX_LEN + 1];
    const char *body = "what do ya want for nothing?";

    TEST_ASSERT_EQUAL_INT(0, sign_body((const uint8_t *) "Jefe", 4, body, strlen(body), out));
    TEST_ASSERT_EQUAL_STRING(
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", out
    );
}

static void test_hmac_project_vector(void) {
    // the same vector the backend tests check (schema/fixtures/hmac/vector-1.json).
    size_t len = read_fixture("hmac/vector-1.json");
    cJSON *v = cJSON_ParseWithLength(fixture, len);
    TEST_ASSERT_NOT_NULL(v);

    const char *key_hex = cJSON_GetObjectItem(v, "key_hex")->valuestring;
    const char *body = cJSON_GetObjectItem(v, "body")->valuestring;
    const char *signature = cJSON_GetObjectItem(v, "signature")->valuestring;

    uint8_t key[64];
    size_t key_len = strlen(key_hex) / 2;
    for (size_t i = 0; i < key_len; i++) {
        unsigned int byte = 0;
        sscanf(key_hex + 2 * i, "%2x", &byte);
        key[i] = (uint8_t) byte;
    }

    char out[TELEMETRY_HMAC_HEX_LEN + 1];
    TEST_ASSERT_EQUAL_INT(0, sign_body(key, key_len, body, strlen(body), out));
    TEST_ASSERT_EQUAL_STRING(signature, out);

    // and the firmware's own batch for the basic reading is byte-for-byte that body.
    char batch[TELEMETRY_READING_JSON_MAX + 2];
    reading_t r = basic_reading();
    build_batch_json(&r, 1, "esp32c6-01", batch, sizeof(batch));
    TEST_ASSERT_EQUAL_STRING(body, batch);

    cJSON_Delete(v);
}

// -- ingest response --

static void test_response_mixed(void) {
    ingest_response_t resp;
    size_t len = read_fixture("response/mixed.json");

    TEST_ASSERT_EQUAL_INT(0, parse_ingest_response(fixture, len, &resp));
    TEST_ASSERT_EQUAL_INT(4, resp.result_count);

    TEST_ASSERT_EQUAL_UINT32(100, resp.results[0].seq);
    TEST_ASSERT_EQUAL_INT(OUTCOME_ACCEPTED, resp.results[0].outcome);
    TEST_ASSERT_EQUAL_INT(OUTCOME_LATE, resp.results[1].outcome);
    TEST_ASSERT_EQUAL_INT(OUTCOME_DUPLICATE, resp.results[2].outcome);
    TEST_ASSERT_EQUAL_UINT32(101, resp.results[3].seq);
    TEST_ASSERT_EQUAL_INT(OUTCOME_REJECTED, resp.results[3].outcome);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE(outcome_removes_reading(resp.results[i].outcome));
    }

    TEST_ASSERT_TRUE(resp.alert);
    TEST_ASSERT_TRUE(resp.server_ts == 1765242001456LL);
    TEST_ASSERT_TRUE(resp.has_cfg);
    TEST_ASSERT_FALSE(resp.cfg_rejected);
    TEST_ASSERT_EQUAL_UINT32(3, resp.cfg_ver);
    TEST_ASSERT_EQUAL_UINT32(30, resp.cfg_interval_s);
    TEST_ASSERT_EQUAL_UINT32(1, resp.cfg_conn_mode);
}

static void test_response_without_cfg(void) {
    ingest_response_t resp;
    size_t len = read_fixture("response/no-cfg.json");

    TEST_ASSERT_EQUAL_INT(0, parse_ingest_response(fixture, len, &resp));
    TEST_ASSERT_EQUAL_INT(1, resp.result_count);
    TEST_ASSERT_FALSE(resp.alert);
    TEST_ASSERT_FALSE(resp.has_cfg);
    TEST_ASSERT_FALSE(resp.cfg_rejected);
}

static void test_response_out_of_range_cfg_is_ignored(void) {
    ingest_response_t resp;
    size_t len = read_fixture("response/bad-cfg.json");

    // the readings are still handled; only the cfg is ignored.
    TEST_ASSERT_EQUAL_INT(0, parse_ingest_response(fixture, len, &resp));
    TEST_ASSERT_EQUAL_INT(1, resp.result_count);
    TEST_ASSERT_FALSE(resp.has_cfg);
    TEST_ASSERT_TRUE(resp.cfg_rejected);
}

static void test_response_unknown_outcome_keeps_reading(void) {
    ingest_response_t resp;
    size_t len = read_fixture("response/unknown-outcome.json");

    TEST_ASSERT_EQUAL_INT(0, parse_ingest_response(fixture, len, &resp));
    TEST_ASSERT_EQUAL_INT(2, resp.result_count);
    TEST_ASSERT_EQUAL_INT(OUTCOME_UNKNOWN, resp.results[0].outcome);
    TEST_ASSERT_EQUAL_INT(OUTCOME_UNKNOWN, resp.results[1].outcome);
    TEST_ASSERT_FALSE(outcome_removes_reading(resp.results[0].outcome));
}

static void test_response_wrong_shape_fails(void) {
    ingest_response_t resp;
    size_t len = read_fixture("response/missing-alert.json");
    TEST_ASSERT_EQUAL_INT(-1, parse_ingest_response(fixture, len, &resp));
    TEST_ASSERT_EQUAL_INT(0, resp.result_count);

    const char *garbage = "<html>502 Bad Gateway</html>";
    TEST_ASSERT_EQUAL_INT(-1, parse_ingest_response(garbage, strlen(garbage), &resp));

    // cut off mid-body
    len = read_fixture("response/mixed.json");
    TEST_ASSERT_EQUAL_INT(-1, parse_ingest_response(fixture, len / 2, &resp));

    const char *negative_seq =
        "{\"results\":[{\"seq\":-1,\"outcome\":\"accepted\"}],\"alert\":false}";
    TEST_ASSERT_EQUAL_INT(-1, parse_ingest_response(negative_seq, strlen(negative_seq), &resp));

    const char *fraction_seq =
        "{\"results\":[{\"seq\":1.5,\"outcome\":\"accepted\"}],\"alert\":false}";
    TEST_ASSERT_EQUAL_INT(-1, parse_ingest_response(fraction_seq, strlen(fraction_seq), &resp));
}

static void test_response_too_many_results_fails(void) {
    char body[FIXTURE_MAX];
    int len = snprintf(body, sizeof(body), "{\"results\":[");
    for (int i = 0; i <= TELEMETRY_MAX_BATCH; i++) {
        len += snprintf(
            body + len,
            sizeof(body) - len,
            "%s{\"seq\":%d,\"outcome\":\"accepted\"}",
            i ? "," : "",
            i
        );
    }
    len += snprintf(body + len, sizeof(body) - len, "],\"alert\":false}");

    ingest_response_t resp;
    TEST_ASSERT_EQUAL_INT(-1, parse_ingest_response(body, len, &resp));
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_seq_first_boot_reserves_a_block);
    RUN_TEST(test_seq_never_repeats_across_crashes);

    RUN_TEST(test_device_id_rules);
    RUN_TEST(test_key_id_rules);
    RUN_TEST(test_reading_json_matches_fixture);
    RUN_TEST(test_reading_json_optional_fields_match_fixture);
    RUN_TEST(test_reading_json_rejects_bad_input);
    RUN_TEST(test_reading_json_never_overflows);
    RUN_TEST(test_reading_json_worst_case_fits);
    RUN_TEST(test_batch_json);
    RUN_TEST(test_batch_json_limits);

    RUN_TEST(test_hmac_rfc4231_case_2);
    RUN_TEST(test_hmac_project_vector);

    RUN_TEST(test_response_mixed);
    RUN_TEST(test_response_without_cfg);
    RUN_TEST(test_response_out_of_range_cfg_is_ignored);
    RUN_TEST(test_response_unknown_outcome_keeps_reading);
    RUN_TEST(test_response_wrong_shape_fails);
    RUN_TEST(test_response_too_many_results_fails);

    return UNITY_END();
}
