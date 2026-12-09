#include "throwie_ota.h"

#include <inttypes.h>

#include <esp_ota_ops.h>
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_crt_bundle.h"
#include "esp_tls.h"

#include "esp_log.h"

#define OTA_URL_SIZE 256

#define MAX_HTTP_RECV_BUFFER 512
#define MAX_HTTP_OUTPUT_BUFFER 2048

TaskHandle_t OTACheckHandle = NULL;

char *CONFIG_FIRMWARE_PATH = "https://ea.573.sh/firmware/throwie-sensorcoex.bin";
char *CONFIG_FIRMWARE_VERSION_PATH = "https://ea.573.sh/firmware/throwie-sensorcoex-version.txt";

int IS_CHECKING = 0;
int IS_UPDATING = 0;
int UPDATE_AVAILABLE = 0;

static const char* OTA_TAG = "throwie_ota";

esp_err_t _http_event_handler(esp_http_client_event_t *evt)
{
    static char *output_buffer;  // Buffer to store response of http request from event handler
    static int output_len;       // Stores number of bytes read
    switch(evt->event_id) {
        case HTTP_EVENT_ERROR:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_ERROR");
            break;
        case HTTP_EVENT_ON_CONNECTED:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_ON_CONNECTED");
            break;
        case HTTP_EVENT_HEADER_SENT:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_HEADER_SENT");
            break;
        case HTTP_EVENT_ON_HEADER:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_ON_HEADER, key=%s, value=%s", evt->header_key, evt->header_value);
            break;
        case HTTP_EVENT_ON_DATA:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_ON_DATA, len=%d", evt->data_len);
            /*
             *  Check for chunked encoding is added as the URL for chunked encoding used in this example returns binary data.
             *  However, event handler can also be used in case chunked encoding is used.
             */
            if (!esp_http_client_is_chunked_response(evt->client)) {
                // If user_data buffer is configured, copy the response into the buffer
                if (evt->user_data) {
                    memcpy(evt->user_data + output_len, evt->data, evt->data_len);
                } else {
                    if (output_buffer == NULL) {
                        output_buffer = (char *) malloc(esp_http_client_get_content_length(evt->client));
                        output_len = 0;
                        if (output_buffer == NULL) {
                            ESP_LOGE(OTA_TAG, "Failed to allocate memory for output buffer");
                            return ESP_FAIL;
                        }
                    }
                    memcpy(output_buffer + output_len, evt->data, evt->data_len);
                }
                output_len += evt->data_len;
            }

            break;
        case HTTP_EVENT_ON_FINISH:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_ON_FINISH");
            if (output_buffer != NULL) {
                // Response is accumulated in output_buffer. Uncomment the below line to print the accumulated response
                // ESP_LOG_BUFFER_HEX(OTA_TAG, output_buffer, output_len);
                free(output_buffer);
                output_buffer = NULL;
            }
            output_len = 0;
            break;
        case HTTP_EVENT_DISCONNECTED:
            ESP_LOGI(OTA_TAG, "HTTP_EVENT_DISCONNECTED");
            int mbedtls_err = 0;
            esp_err_t err = esp_tls_get_and_clear_last_error(evt->data, &mbedtls_err, NULL);
            if (err != 0) {
                if (output_buffer != NULL) {
                    free(output_buffer);
                    output_buffer = NULL;
                }
                output_len = 0;
                ESP_LOGI(OTA_TAG, "Last esp error code: 0x%x", err);
                ESP_LOGI(OTA_TAG, "Last mbedtls failure: 0x%x", mbedtls_err);
            }
            break;
        case HTTP_EVENT_REDIRECT:
            ESP_LOGD(OTA_TAG, "HTTP_EVENT_REDIRECT");
            esp_http_client_set_header(evt->client, "From", "user@example.com");
            esp_http_client_set_header(evt->client, "Accept", "text/html");
            break;
    }
    return ESP_OK;
}

/* Event handler for catching system events */
static void _ota_event_handler(void* arg, esp_event_base_t event_base,
                        int32_t event_id, void* event_data)
{
    if (event_base == ESP_HTTPS_OTA_EVENT) {
        switch (event_id) {
            case ESP_HTTPS_OTA_START:
                ESP_LOGI(OTA_TAG, "OTA started");
                break;
            case ESP_HTTPS_OTA_CONNECTED:
                ESP_LOGI(OTA_TAG, "Connected to server");
                break;
            case ESP_HTTPS_OTA_GET_IMG_DESC:
                ESP_LOGI(OTA_TAG, "Reading Image Description");
                break;
            case ESP_HTTPS_OTA_VERIFY_CHIP_ID:
                ESP_LOGI(OTA_TAG, "Verifying chip id of new image: %d", *(esp_chip_id_t *)event_data);
                break;
            case ESP_HTTPS_OTA_DECRYPT_CB:
                ESP_LOGI(OTA_TAG, "Callback to decrypt function");
                break;
            case ESP_HTTPS_OTA_WRITE_FLASH:
                ESP_LOGD(OTA_TAG, "Writing to flash: %d written", *(int *)event_data);
                break;
            case ESP_HTTPS_OTA_UPDATE_BOOT_PARTITION:
                ESP_LOGI(OTA_TAG, "Boot partition updated. Next Partition: %d", *(esp_partition_subtype_t *)event_data);
                break;
            case ESP_HTTPS_OTA_FINISH:
                ESP_LOGI(OTA_TAG, "OTA finish");
                break;
            case ESP_HTTPS_OTA_ABORT:
                ESP_LOGI(OTA_TAG, "OTA abort");
                break;
        }
    }
}

const char* get_current_app_version() {
    const esp_app_desc_t *desc = esp_app_get_description();
    return desc->version;
}

char* get_remote_firmware_version() {
    char local_response_buffer[MAX_HTTP_OUTPUT_BUFFER] = {0};
    static char remote_app_version[10] = {0};

    ESP_LOGI(OTA_TAG, "esp_get_free_heap_size(): %" PRIu32, esp_get_free_heap_size());
    ESP_LOGI(OTA_TAG, "esp_get_minimum_free_heap_size(): %" PRIu32, esp_get_free_heap_size());

    esp_http_client_config_t config = {
        .url = CONFIG_FIRMWARE_VERSION_PATH,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .method = HTTP_METHOD_GET,
        .event_handler = _http_event_handler,
        .user_data = local_response_buffer,
        .timeout_ms = 5000
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);

    ESP_LOGI(OTA_TAG, "Downloading manifest from: %s", CONFIG_FIRMWARE_VERSION_PATH);

    // GET
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (status != 200) {
        ESP_LOGE(OTA_TAG, "Server returned non-OK: %d", status);
    }

    if (err == ESP_OK) {
        ESP_LOGI(
            OTA_TAG,
            "HTTP GET Status = %d, content_length = %" PRId64,
            esp_http_client_get_status_code(client),
            esp_http_client_get_content_length(client)
        );
        memcpy(remote_app_version, local_response_buffer, 10);
    } else {
        ESP_LOGE(OTA_TAG, "HTTP GET request failed: %s", esp_err_to_name(err));
        memcpy(remote_app_version, get_current_app_version(), 10);
    }

    // workaround for newline bytes the editor adds
    remote_app_version[strcspn(remote_app_version, "\n")] = 0;

    ESP_LOGI(OTA_TAG, "Current installed firmware version is %s", get_current_app_version());
    ESP_LOGI(OTA_TAG, "Current available firmware version is %s", remote_app_version);

    return remote_app_version;
}

void run_ota_update() {
    ESP_ERROR_CHECK(esp_event_handler_register(ESP_HTTPS_OTA_EVENT, ESP_EVENT_ANY_ID, &_ota_event_handler, NULL));

    esp_http_client_config_t config = {
        .url = CONFIG_FIRMWARE_PATH,
        .crt_bundle_attach = esp_crt_bundle_attach,
        //.event_handler = _ota_http_event_handler,
        .keep_alive_enable = true
    };

    esp_https_ota_config_t ota_config = {
        .http_config = &config,
    };

    ESP_LOGI(OTA_TAG, "Attempting to download update from %s", config.url);
    esp_err_t ret = esp_https_ota(&ota_config);
    if (ret == ESP_OK) {
        ESP_LOGI(OTA_TAG, "OTA Succeed, Rebooting...");
        esp_restart();
    } else {
        ESP_LOGE(OTA_TAG, "Firmware upgrade failed");
    }
    while (1) {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}

void check_for_ota_update()
{
    ESP_LOGI(OTA_TAG, "Checking available firmware version...");
    if (!!strcmp(get_remote_firmware_version(), get_current_app_version())) {
        IS_UPDATING = 1;
        ESP_LOGI(OTA_TAG, "New firmware version found. Initiating OTA update.");
        run_ota_update();
    }

    IS_CHECKING = 0;
    vTaskDelete(OTACheckHandle);
}

void setup_ota(char* firmware_path, char* firmware_version_path, bool is_polling) {
    CONFIG_FIRMWARE_PATH = firmware_path;
    CONFIG_FIRMWARE_VERSION_PATH = firmware_version_path;
    UPDATE_AVAILABLE = false;

    IS_CHECKING = 1;

    xTaskCreatePinnedToCore(
        check_for_ota_update, "OTATask", 8192, NULL, 1, &OTACheckHandle, 0
    );

    while (IS_CHECKING) {
        vTaskDelay(100 / portTICK_PERIOD_MS);
    }
}

void verify_successful_ota() {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            // run diagnostic

            if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
                ESP_LOGI(OTA_TAG, "App is valid, rollback cancelled successfully");
            } else {
                ESP_LOGE(OTA_TAG, "Failed to cancel rollback");
            }
        }
    }
}

void mark_app_valid() { esp_ota_mark_app_valid_cancel_rollback(); }
void mark_app_invalid() { esp_ota_mark_app_invalid_rollback_and_reboot(); }
