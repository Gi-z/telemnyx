#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "uplink.h"

#define IPINFO_URL "https://ipinfo.io/json"
#define ECHO_TEST_URL "https://httpbin.org/post" // M0 only. M1 posts to ingest_url from NVS.

#define HTTP_TIMEOUT 10000 // 10 s in ms
#define RESPONSE_BUFFER_LEN 2048
#define ECHO_BODY_LEN 128

const char *UPLINK_TAG = "uplink";

// only used from the calling task, one request at a time.
static char response_buffer[RESPONSE_BUFFER_LEN];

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
        int len = esp_http_client_read_response(
            client, response_buffer, sizeof(response_buffer) - 1
        );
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

void post_echo_test() {
    char body[ECHO_BODY_LEN];
    int status = 0;
    int rx_len = 0;
    int64_t rtt_ms = 0;

    snprintf(
        body,
        sizeof(body),
        "{\"v\":1,\"test\":\"m0\",\"uptime_ms\":%" PRId64 "}",
        esp_timer_get_time() / 1000
    );

    ESP_LOGI(UPLINK_TAG, "Posting echo test. url=%s", ECHO_TEST_URL);

    esp_err_t err = http_request(HTTP_METHOD_POST, ECHO_TEST_URL, body, &status, &rx_len, &rtt_ms);
    if (err != ESP_OK) {
        return;
    }

    // tx/rx are app-layer body bytes only (no headers, TLS or TCP overhead).
    ESP_LOGI(
        UPLINK_TAG,
        "Echo POST done. status=%d rtt_ms=%" PRId64 " tx_body=%d rx_body=%d",
        status,
        rtt_ms,
        (int) strlen(body),
        rx_len
    );
}
