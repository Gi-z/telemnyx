#include "uplink.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "runtime_cfg.h"
#include "sdkconfig.h"
#include "store.h"
#include "wifi_sta.h"

#define IPINFO_URL "https://ipinfo.io/json"

#define HTTP_TIMEOUT 10000 // 10 s in ms
#define RESPONSE_BUFFER_LEN 2048
#define BODY_BUFFER_LEN (TELEMETRY_MAX_BATCH * TELEMETRY_READING_JSON_MAX + 2)

#define BACKOFF_MIN 2           // s
#define BACKOFF_MAX 60          // s
#define AUTH_FAILED_WAIT 300    // s. a 401 won't fix itself quickly; don't hammer the server
#define BAD_REQUEST_MAX_TRIES 3 // a 400 for the whole body is a firmware bug, not a blip
#define READINGS_WAIT 5000      // ms. checks the queue at least this often
#define WIFI_WAIT 1000          // ms

// TCP keep-alive probes for conn_mode 1. they keep NAT and the server's idle timer from
// closing the connection between POSTs, and they cost bytes: a benchmark variable.
#define TCP_KEEPALIVE_IDLE 30     // s
#define TCP_KEEPALIVE_INTERVAL 10 // s
#define TCP_KEEPALIVE_COUNT 3

#define READINGS_BIT BIT0   // a reading was stored
#define ALERT_BIT BIT1      // the server says the alert is on (LED4)
#define AUTH_ERROR_BIT BIT2 // last POST got a 401 (LED5)
#define SEND_ERROR_BIT BIT3 // last POST failed: network, TLS or server error (LED5)
#define POST_OK_BIT BIT4 // a POST succeeded since LEDTask last looked (LED3 flash)

const char *UPLINK_TAG = "uplink";

// log_public_ip() runs on the main task at boot. UplinkTask has its own buffers below.
static char response_buffer[RESPONSE_BUFFER_LEN];

static device_identity_t identity;
static uint32_t conn_mode = CONFIG_UPLINK_CONN_MODE; // the mode in use. follows get_conn_mode()
static EventGroupHandle_t s_uplink_event_group = NULL;
TaskHandle_t UplinkTaskHandle = NULL;

// UplinkTask only.
static reading_t batch[TELEMETRY_MAX_BATCH];
static char body[BODY_BUFFER_LEN];
static char uplink_response[RESPONSE_BUFFER_LEN];
static esp_http_client_handle_t keepalive_client = NULL;
static bool connected_event = false; // set by the HTTP event handler on a new connection

typedef struct {
    int status;
    int64_t rtt_ms;
    bool handshake; // a new TCP + TLS connection was made for this POST
    int rx_len;     // response body bytes (app layer)
    int kept_len;   // of those, kept in uplink_response for parsing
} post_result_t;

// one HTTPS request, start to finish. the response body goes into response_buffer,
// NUL-terminated and cut at RESPONSE_BUFFER_LEN - 1 bytes.
// status, rx_len (body bytes read) and rtt_ms are always set, even on error.
static esp_err_t http_request(
    esp_http_client_method_t method,
    const char *url,
    const char *body,
    int *status,
    int *rx_len,
    int64_t *rtt_ms
) {
    *status = 0;
    *rx_len = 0;
    *rtt_ms = 0;
    response_buffer[0] = 0;

    esp_http_client_config_t config = {
        .url = url,
        .method = method,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = HTTP_TIMEOUT
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(UPLINK_TAG, "Could not create HTTP client. url=%s", url);
        return ESP_FAIL;
    }

    int body_len = 0;
    if (body != NULL) {
        body_len = strlen(body);
        esp_http_client_set_header(client, "Content-Type", "application/json");
    }

    int64_t start_time = esp_timer_get_time();

    esp_err_t err = esp_http_client_open(client, body_len);
    if (err == ESP_OK && body_len > 0) {
        if (esp_http_client_write(client, body, body_len) != body_len) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK) {
        if (esp_http_client_fetch_headers(client) < 0) {
            err = ESP_FAIL;
        }
    }
    if (err == ESP_OK) {
        int len =
            esp_http_client_read_response(client, response_buffer, sizeof(response_buffer) - 1);
        if (len < 0) {
            err = ESP_FAIL;
        } else {
            response_buffer[len] = 0;
            *rx_len = len;
        }
    }

    *rtt_ms = (esp_timer_get_time() - start_time) / 1000;
    *status = esp_http_client_get_status_code(client);

    if (err == ESP_OK && !esp_http_client_is_complete_data_received(client)) {
        ESP_LOGW(UPLINK_TAG, "Response truncated. url=%s kept_bytes=%d", url, *rx_len);
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        ESP_LOGE(
            UPLINK_TAG,
            "Error (%s) during HTTPS request. url=%s rtt_ms=%" PRId64,
            esp_err_to_name(err),
            url,
            *rtt_ms
        );
    }

    return err;
}

void log_public_ip() {
    int status = 0;
    int rx_len = 0;
    int64_t rtt_ms = 0;

    ESP_LOGI(UPLINK_TAG, "Looking up public IP. url=%s", IPINFO_URL);

    esp_err_t err = http_request(HTTP_METHOD_GET, IPINFO_URL, NULL, &status, &rx_len, &rtt_ms);
    if (err != ESP_OK) {
        return;
    }
    if (status != 200) {
        ESP_LOGE(UPLINK_TAG, "Public IP lookup failed. status=%d rtt_ms=%" PRId64, status, rtt_ms);
        return;
    }

    cJSON *root = cJSON_Parse(response_buffer);
    if (root == NULL) {
        ESP_LOGE(UPLINK_TAG, "Could not parse public IP response. rx=%d", rx_len);
        return;
    }

    cJSON *ip = cJSON_GetObjectItem(root, "ip");
    cJSON *org = cJSON_GetObjectItem(root, "org");

    ESP_LOGI(
        UPLINK_TAG,
        "Public IP lookup done. ip=%s org=\"%s\" status=%d rtt_ms=%" PRId64,
        cJSON_IsString(ip) ? ip->valuestring : "?",
        cJSON_IsString(org) ? org->valuestring : "?",
        status,
        rtt_ms
    );

    cJSON_Delete(root);
}

// -- UplinkTask: sends queued readings (handoff 5.5) --

static esp_err_t uplink_http_event(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_CONNECTED) {
        connected_event = true;
    }
    return ESP_OK;
}

static esp_http_client_handle_t create_client() {
    esp_http_client_config_t config = {
        .url = identity.ingest_url,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = HTTP_TIMEOUT,
        .event_handler = uplink_http_event
    };

    if (conn_mode == 1) {
        config.keep_alive_enable = true;
        config.keep_alive_idle = TCP_KEEPALIVE_IDLE;
        config.keep_alive_interval = TCP_KEEPALIVE_INTERVAL;
        config.keep_alive_count = TCP_KEEPALIVE_COUNT;
    }

    return esp_http_client_init(&config);
}

static void close_client(esp_http_client_handle_t client) {
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
}

// reads and drops the rest of the response body, so a kept connection is ready for the next
// request. returns the bytes dropped, or -1 if the connection broke. not
// esp_http_client_flush_response(): in IDF 5.4.2 it leaves response->buffer->raw_len counting
// the dropped bytes. on a kept connection the next response then caches body bytes behind that
// stale count, and a later request trips assert(orig_raw_data == raw_data) in http_on_body
// (seen on the board). esp_http_client_read() resets the count on every chunk.
static int drain_response(esp_http_client_handle_t client) {
    static char discard[512];
    int dropped = 0;

    while (!esp_http_client_is_complete_data_received(client)) {
        int len = esp_http_client_read(client, discard, sizeof(discard));
        if (len < 0) {
            return -1;
        }
        if (len == 0) {
            break; // the server closed the connection; it won't be reused
        }
        dropped += len;
    }

    return dropped;
}

// one POST on client. fills result. the response body is drained completely, so a keep-alive
// connection is ready for the next request.
static esp_err_t post_on_client(
    esp_http_client_handle_t client, int body_len, const char *signature, post_result_t *result
) {
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "X-Device-Id", identity.device_id);
    esp_http_client_set_header(client, "X-Key-Id", identity.key_id);
    esp_http_client_set_header(client, "X-Signature", signature);

    connected_event = false;
    int64_t start_time = esp_timer_get_time();

    esp_err_t err = esp_http_client_open(client, body_len);
    if (err == ESP_OK && esp_http_client_write(client, body, body_len) != body_len) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        int len =
            esp_http_client_read_response(client, uplink_response, sizeof(uplink_response) - 1);
        if (len < 0) {
            err = ESP_FAIL;
        } else {
            uplink_response[len] = 0;
            result->kept_len = len;
            // anything past the buffer (an echo endpoint returns a lot) is read and dropped.
            int dropped = drain_response(client);
            if (dropped < 0) {
                err = ESP_FAIL;
            } else {
                result->rx_len = len + dropped;
            }
        }
    }

    result->rtt_ms = (esp_timer_get_time() - start_time) / 1000;
    result->handshake = connected_event;
    result->status = esp_http_client_get_status_code(client);

    return err;
}

// conn_mode 0: a new connection (full TLS handshake) for every POST, closed afterwards.
// conn_mode 1: one connection kept open; if it went stale, reconnect once and retry.
static esp_err_t post_batch(int body_len, const char *signature, post_result_t *result) {
    memset(result, 0, sizeof(*result));

    if (conn_mode == 0) {
        esp_http_client_handle_t client = create_client();
        if (client == NULL) {
            return ESP_FAIL;
        }
        esp_err_t err = post_on_client(client, body_len, signature, result);
        close_client(client);
        return err;
    }

    if (keepalive_client == NULL) {
        keepalive_client = create_client();
        if (keepalive_client == NULL) {
            return ESP_FAIL;
        }
    }

    esp_err_t err = post_on_client(keepalive_client, body_len, signature, result);
    if (err != ESP_OK && !result->handshake) {
        // the reused connection was closed by the server or the network. one fresh try.
        ESP_LOGW(UPLINK_TAG, "Kept connection was closed. Reconnecting.");
        close_client(keepalive_client);
        keepalive_client = create_client();
        if (keepalive_client == NULL) {
            return ESP_FAIL;
        }
        err = post_on_client(keepalive_client, body_len, signature, result);
    }

    if (err != ESP_OK) {
        close_client(keepalive_client);
        keepalive_client = NULL;
    }

    return err;
}

// 2, 4, 8 ... 60 s, then +-20% jitter so many devices don't retry in step.
static int next_backoff(int backoff_s) {
    if (backoff_s == 0) {
        return BACKOFF_MIN;
    }
    backoff_s = backoff_s * 2;
    return backoff_s > BACKOFF_MAX ? BACKOFF_MAX : backoff_s;
}

static uint32_t with_jitter(int seconds) {
    uint32_t percent = 80 + esp_random() % 41; // 80..120
    return (uint32_t) seconds * 10 * percent;  // ms
}

#if !CONFIG_UPLINK_DEV_ACCEPT_ANY_2XX
static outcome_t find_outcome(const ingest_response_t *resp, uint32_t seq) {
    for (int i = 0; i < resp->result_count; i++) {
        if (resp->results[i].seq == seq) {
            return resp->results[i].outcome;
        }
    }
    return OUTCOME_UNKNOWN;
}
#endif

// the readings at the front of the batch that can leave the queue. stops at the first one that
// can't (unknown outcome), so the queue only ever loses its oldest readings.
static int handle_response(int count) {
#if CONFIG_UPLINK_DEV_ACCEPT_ANY_2XX
    ESP_LOGW(UPLINK_TAG, "Batch accepted. DEV mode: any 2xx counts. removed=%d", count);
    return count;
#else
    ingest_response_t resp;
    if (parse_ingest_response(uplink_response, strlen(uplink_response), &resp) != 0) {
        ESP_LOGE(UPLINK_TAG, "Response not understood. Keeping readings.");
        return 0;
    }

    int removable = 0;
    int tally[5] = {0}; // by outcome_t
    for (int i = 0; i < count; i++) {
        outcome_t outcome = find_outcome(&resp, batch[i].seq);
        if (!outcome_removes_reading(outcome)) {
            break;
        }
        tally[outcome]++;
        removable++;
    }

    if (resp.alert) {
        xEventGroupSetBits(s_uplink_event_group, ALERT_BIT);
    } else {
        xEventGroupClearBits(s_uplink_event_group, ALERT_BIT);
    }

    ESP_LOGI(
        UPLINK_TAG,
        "Batch result. accepted=%d late=%d duplicate=%d rejected=%d kept=%d alert=%s",
        tally[OUTCOME_ACCEPTED],
        tally[OUTCOME_LATE],
        tally[OUTCOME_DUPLICATE],
        tally[OUTCOME_REJECTED],
        count - removable,
        resp.alert ? "y" : "n"
    );

    if (resp.has_cfg && resp.cfg_ver != get_cfg_ver()) {
        // a new config from the server (handoff 5.7). readings report the new cfg_ver from now.
        apply_runtime_cfg(resp.cfg_ver, resp.cfg_interval_s, resp.cfg_conn_mode);
    } else if (resp.cfg_rejected) {
        ESP_LOGW(UPLINK_TAG, "Config in response out of range. Ignored.");
    }

    return removable;
#endif
}

// logs when the queue depth crosses one of these, going up or down.
static const uint32_t depth_thresholds[] = {20, 100, 500, 1000, 1500};

static void log_depth_change(uint32_t old_depth, uint32_t new_depth) {
    for (int i = 0; i < sizeof(depth_thresholds) / sizeof(depth_thresholds[0]); i++) {
        uint32_t t = depth_thresholds[i];
        if ((old_depth < t) != (new_depth < t)) {
            ESP_LOGI(
                UPLINK_TAG,
                "Queue depth %s %" PRIu32 ". queue_depth=%" PRIu32,
                new_depth >= t ? "above" : "below",
                t,
                new_depth
            );
        }
    }
}

void send_readings(void *params) {
    char signature[TELEMETRY_HMAC_HEX_LEN + 1];
    int backoff_s = 0;
    uint32_t bad_request_seq = 0;
    int bad_request_tries = 0;
    bool flushing = false;
    int64_t flush_start = 0;
    uint32_t flush_sent = 0;
    uint32_t last_depth = 0;
    bool stack_logged = false;

    conn_mode = get_conn_mode();

#if CONFIG_UPLINK_DEV_ACCEPT_ANY_2XX
    ESP_LOGW(UPLINK_TAG, "DEV mode: any 2xx removes the batch. Never use with the real backend.");
#endif
    ESP_LOGI(
        UPLINK_TAG, "Uplink started. conn_mode=%" PRIu32 " url=%s", conn_mode, identity.ingest_url
    );

    while (true) {
        uint32_t depth = store_count();
        log_depth_change(last_depth, depth);
        last_depth = depth;

        if (depth == 0) {
            if (flushing) {
                ESP_LOGI(
                    UPLINK_TAG,
                    "Queue flush finished. sent=%" PRIu32 " duration_ms=%" PRId64,
                    flush_sent,
                    (esp_timer_get_time() - flush_start) / 1000
                );
                flushing = false;
            }
            xEventGroupWaitBits(
                s_uplink_event_group,
                READINGS_BIT,
                pdTRUE,
                pdFALSE,
                READINGS_WAIT / portTICK_PERIOD_MS
            );
            continue;
        }

        if (!is_wifi_connected()) {
            vTaskDelay(WIFI_WAIT / portTICK_PERIOD_MS);
            continue;
        }

        if (depth > TELEMETRY_MAX_BATCH && !flushing) {
            // a backlog, e.g. after an outage: sent back to back until empty.
            ESP_LOGI(UPLINK_TAG, "Queue flush started. queue_depth=%" PRIu32, depth);
            flushing = true;
            flush_start = esp_timer_get_time();
            flush_sent = 0;
        }

        // the server may have changed the mode. a kept connection doesn't belong to mode 0.
        uint32_t new_conn_mode = get_conn_mode();
        if (new_conn_mode != conn_mode) {
            if (keepalive_client != NULL) {
                close_client(keepalive_client);
                keepalive_client = NULL;
            }
            ESP_LOGI(
                UPLINK_TAG,
                "Connection mode changed. conn_mode=%" PRIu32 "->%" PRIu32,
                conn_mode,
                new_conn_mode
            );
            conn_mode = new_conn_mode;
        }

        int count = store_peek(batch, TELEMETRY_MAX_BATCH);
        if (count <= 0) {
            ESP_LOGE(UPLINK_TAG, "Could not read the queue.");
            vTaskDelay(WIFI_WAIT / portTICK_PERIOD_MS);
            continue;
        }

        int body_len = build_batch_json(batch, count, identity.device_id, body, sizeof(body));
        if (body_len < 0) {
            // a queued reading can't be encoded. a firmware bug; drop it so the queue moves on.
            ESP_LOGE(
                UPLINK_TAG, "Reading can't be encoded. Dropping it. seq=%" PRIu32, batch[0].seq
            );
            store_pop(1);
            continue;
        }

        if (sign_body(identity.secret, TELEMETRY_SECRET_LEN, body, body_len, signature) != 0) {
            ESP_LOGE(UPLINK_TAG, "Could not sign the batch.");
            vTaskDelay(WIFI_WAIT / portTICK_PERIOD_MS);
            continue;
        }

        post_result_t result;
        esp_err_t err = post_batch(body_len, signature, &result);

        // the per-POST line the benchmark parses (handoff 5.5). bytes are app-layer bodies.
        ESP_LOGI(
            UPLINK_TAG,
            "POST done. seq=%" PRIu32 "-%" PRIu32 " count=%d mode=%" PRIu32
            " hs=%s rtt_ms=%" PRId64 " status=%d tx_body=%d rx_body=%d",
            batch[0].seq,
            batch[count - 1].seq,
            count,
            conn_mode,
            result.handshake ? "y" : "n",
            result.rtt_ms,
            result.status,
            body_len,
            result.rx_len
        );

        if (!stack_logged) {
            ESP_LOGI(
                UPLINK_TAG,
                "UplinkTask stack after first POST. min_free_bytes=%u",
                (unsigned) uxTaskGetStackHighWaterMark(NULL)
            );
            stack_logged = true;
        }

        uint32_t wait_ms = 0;

        if (err != ESP_OK || result.status >= 500 || result.status == 0) {
            // network, TLS, timeout or server error: keep everything and back off.
            backoff_s = next_backoff(backoff_s);
            wait_ms = with_jitter(backoff_s);
            ESP_LOGW(
                UPLINK_TAG,
                "POST failed. Keeping readings. err=%s status=%d retry_ms=%" PRIu32,
                esp_err_to_name(err),
                result.status,
                wait_ms
            );
            xEventGroupSetBits(s_uplink_event_group, SEND_ERROR_BIT);
        } else if (result.status == 401) {
            // losing data is worse than waiting (handoff 5.5).
            wait_ms = AUTH_FAILED_WAIT * 1000;
            ESP_LOGE(
                UPLINK_TAG,
                "Auth failed (401). Keeping readings. key_id=%s retry_ms=%" PRIu32,
                identity.key_id,
                wait_ms
            );
            xEventGroupSetBits(s_uplink_event_group, AUTH_ERROR_BIT);
        } else if (result.status == 400) {
            // the server couldn't use the body at all. retried a few times in case it was
            // corrupted in transit, then dropped: it's a firmware bug and would block the queue.
            if (bad_request_seq == batch[0].seq) {
                bad_request_tries++;
            } else {
                bad_request_seq = batch[0].seq;
                bad_request_tries = 1;
            }

            if (bad_request_tries >= BAD_REQUEST_MAX_TRIES) {
                ESP_LOGE(
                    UPLINK_TAG,
                    "Bad request (400) %d times. Dropping batch. seq=%" PRIu32 "-%" PRIu32
                    " response=%.200s",
                    bad_request_tries,
                    batch[0].seq,
                    batch[count - 1].seq,
                    uplink_response
                );
                store_pop(count);
                bad_request_tries = 0;
            } else {
                backoff_s = next_backoff(backoff_s);
                wait_ms = with_jitter(backoff_s);
                ESP_LOGE(
                    UPLINK_TAG,
                    "Bad request (400). Keeping readings. tries=%d response=%.200s",
                    bad_request_tries,
                    uplink_response
                );
            }
        } else if (result.status >= 200 && result.status < 300) {
            int removable = handle_response(count);
            if (removable > 0 && store_pop(removable) != 0) {
                ESP_LOGE(UPLINK_TAG, "Could not save the queue position. Readings may repeat.");
            }
            flush_sent += removable;
            xEventGroupClearBits(s_uplink_event_group, AUTH_ERROR_BIT | SEND_ERROR_BIT);
            xEventGroupSetBits(s_uplink_event_group, POST_OK_BIT);

            if (removable == count) {
                backoff_s = 0;
            } else {
                // some readings got no usable outcome. don't resend them in a tight loop.
                backoff_s = next_backoff(backoff_s);
                wait_ms = with_jitter(backoff_s);
            }
        } else {
            // other 3xx/4xx: likely a wrong ingest_url or a proxy. keep and back off.
            backoff_s = next_backoff(backoff_s);
            wait_ms = with_jitter(backoff_s);
            ESP_LOGE(
                UPLINK_TAG,
                "Unexpected status. Keeping readings. status=%d retry_ms=%" PRIu32,
                result.status,
                wait_ms
            );
            xEventGroupSetBits(s_uplink_event_group, SEND_ERROR_BIT);
        }

        if (wait_ms > 0) {
            vTaskDelay(wait_ms / portTICK_PERIOD_MS);
        }
    }

    vTaskDelete(NULL);
}

void start_uplink(const device_identity_t *device_identity) {
    identity = *device_identity;

    if (s_uplink_event_group == NULL) {
        s_uplink_event_group = xEventGroupCreate();
    }

    xTaskCreatePinnedToCore(send_readings, "UplinkTask", 8192, NULL, 4, &UplinkTaskHandle, 0);
}

void notify_reading_stored() {
    if (s_uplink_event_group != NULL) {
        xEventGroupSetBits(s_uplink_event_group, READINGS_BIT);
    }
}

bool is_alert_active() {
    return s_uplink_event_group != NULL
        && (xEventGroupGetBits(s_uplink_event_group) & ALERT_BIT) != 0;
}

bool has_auth_error() {
    return s_uplink_event_group != NULL
        && (xEventGroupGetBits(s_uplink_event_group) & AUTH_ERROR_BIT) != 0;
}

bool has_send_error() {
    return s_uplink_event_group != NULL
        && (xEventGroupGetBits(s_uplink_event_group) & SEND_ERROR_BIT) != 0;
}

bool take_post_success() {
    if (s_uplink_event_group == NULL) {
        return false;
    }
    EventBits_t bits = xEventGroupClearBits(s_uplink_event_group, POST_OK_BIT);
    return (bits & POST_OK_BIT) != 0;
}
