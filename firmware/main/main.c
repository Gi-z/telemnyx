#include <stdbool.h>

#include "csimsg.pb-c.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_tls.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "nvs_flash.h"
#include "rom/crc.h"
#include "sntp_recv.h"
#include "string.h"
#include "throwie_bme280.h"
#include "throwie_compression.h"
#include "throwie_control_forwarder.h"
#include "throwie_defs.h"
#include "throwie_nvs.h"
#include "throwie_ota.h"
#include "throwie_pir.h"
#include "throwie_reset.h"
#include "throwie_util.h"
#include "esp_now.h"
#include "wifi_sta.h"

#define CONFIG_FIRMWARE_PATH "https://ea.573.sh/firmware/throwie-sensorcoex.bin"
#define CONFIG_FIRMWARE_VERSION_PATH "https://ea.573.sh/firmware/throwie-sensorcoex-version.txt"

typedef struct {
    char ssid[32];
    char password[64];
} esp_now_wps_packet;

static const char *TAG = "sensorcoex";

uint8_t IDENTIFIER_MAC[6] = {0x00, 0x16, 0xea, 0x12, 0x34, 0x56};

int HAS_WPS_STARTED = 0;

enum { CSI_DATA_LEN = 128 };
//enum { CSI_DATA_LEN = 512 };
uint8_t csi_data_total[CSI_DATA_LEN];

#define CONFIG_GAIN_CONTROL 1
#define CONFIG_FORCE_GAIN 0

/**
 * @brief Enable/disable automatic fft gain control and set its value
 * @param[in] force_en true to disable automatic fft gain control
 * @param[in] force_value forced fft gain value
 */
extern void phy_fft_scale_force(bool force_en, uint8_t force_value);

/**
 * @brief Enable/disable automatic gain control and set its value
 * @param[in] force_en true to disable automatic gain control
 * @param[in] force_value forced gain value
 */
extern void phy_force_rx_gain(int force_en, int force_value);

typedef struct {
    unsigned : 32; /**< reserved */
    unsigned : 32; /**< reserved */
    unsigned : 32; /**< reserved */
    unsigned : 32; /**< reserved */
    unsigned : 32; /**< reserved */
    unsigned : 16; /**< reserved */
    unsigned fft_gain : 8;
    unsigned agc_gain : 8;
    unsigned : 32; /**< reserved */
    unsigned : 32; /**< reserved */
    unsigned : 32; /**< reserved */
} wifi_pkt_rx_ctrl_phy_t;

void _wifi_csi_cb(void *ctx, wifi_csi_info_t *data) {
    wifi_csi_info_t d = data[0];

    //ESP_LOGI(
    //    "TAG",
    //    "MAC Address: %02X:%02X:%02X:%02X:%02X:%02X",
    //    d.mac[0],
    //    d.mac[1],
    //    d.mac[2],
    //    d.mac[3],
    //    d.mac[4],
    //    d.mac[5]
    //);

    // Check MAC to identify incoming CSI data.
    // TODO: Check for MAC filtering options in esp_wifi.
    if (d.mac[1] != 0x16 || d.mac[2] != 0xea) {
        // ESP_LOGI(TAG, "Discarding unsolicited CSI.");
        return;
    }

    if (!IS_READY || !data) {
        return;
    }

    static int s_count = 0;
    wifi_pkt_rx_ctrl_phy_t *phy_info = (wifi_pkt_rx_ctrl_phy_t *) data;

    #if CONFIG_GAIN_CONTROL
        static uint16_t agc_gain_sum = 0;
        static uint16_t fft_gain_sum = 0;
        static uint8_t agc_gain_force_value = 0;
        static uint8_t fft_gain_force_value = 0;
        if (s_count < 100) {
            agc_gain_sum += phy_info->agc_gain;
            fft_gain_sum += phy_info->fft_gain;

            s_count++;
        } else if (s_count == 100) {
            agc_gain_force_value = agc_gain_sum / 100;
            fft_gain_force_value = fft_gain_sum / 100;
    #if CONFIG_FORCE_GAIN
            phy_fft_scale_force(1, fft_gain_force_value);
            phy_force_rx_gain(1, agc_gain_force_value);
    #endif
            ESP_LOGI(TAG, "rssi %d, fft_force %d, agc_force %d", d.rx_ctrl.rssi, fft_gain_force_value, agc_gain_force_value);

            s_count++;
        }
    #endif

    //ESP_LOGI(TAG, "rssi %d, fft_gain %d, agc_gain %d", d.rx_ctrl.rssi, phy_info->fft_gain, phy_info->agc_gain);

    // Get pointer to CSI data.
    void *csi_data = (void *) data->buf;
    memcpy(csi_data_total, csi_data, CSI_DATA_LEN);

    // Initialise outgoing protobuf.
    Throwie__CSIMessage msg = THROWIE__CSIMESSAGE__INIT;

    // msg.timestamp = d.rx_ctrl.timestamp;
    msg.timestamp = xx_time_get_time();

    // Get sequence identifier from MAC.
    msg.sequence_identifier = data->rx_seq;

    // Add MAC address.
    msg.src_mac.len = sizeof(IDENTIFIER_MAC);
    msg.src_mac.data = (uint8_t *) IDENTIFIER_MAC;

    // Antenna indicator
    msg.antenna = 0;

    // Addtl. metadata.
    msg.noise_floor = (int32_t) d.rx_ctrl.noise_floor;
    msg.rssi = (int32_t) d.rx_ctrl.rssi;

    // gain control info
    msg.fft_gain = (int32_t) phy_info->fft_gain;
    msg.agc_gain = (int32_t) phy_info->agc_gain;

    // Generate a CRC32 checksum for the CSI data.
    // And put the data into the csi_data section of the protobuf.
    msg.csi_crc32 = crc32_le(0, csi_data_total, sizeof(csi_data_total));
    msg.csi_data.len = sizeof(csi_data_total);
    msg.csi_data.data = csi_data_total;

    // Debug message. Disable for performance.
    //ESP_LOGI(
    //   TAG,
    //   "Sent CSI msg with noise_floor: %d, rssi: %d",
    //   d.rx_ctrl.noise_floor,
    //   d.rx_ctrl.rssi
    //);

    add_frame_to_buffer(&msg, IS_COMPRESSION);
}

void csi_init() {
    const wifi_promiscuous_filter_t filt = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};

    esp_wifi_set_promiscuous(true);
    esp_wifi_set_promiscuous_filter(&filt);

    wifi_csi_config_t csi_config = {
        .enable = true,
        .acquire_csi_legacy = false,
        .acquire_csi_ht20 = true,
        .acquire_csi_ht40 = false,
        .acquire_csi_su = true,
        .acquire_csi_mu = false,
        .acquire_csi_dcm = false,
        .acquire_csi_beamformed = false,
        .acquire_csi_he_stbc = false,
        .val_scale_cfg = false,
        .dump_ack_en = false,
        .reserved = false};

    esp_wifi_set_csi_config(&csi_config);
    esp_wifi_set_csi_rx_cb(&_wifi_csi_cb, NULL);
    esp_wifi_set_csi(1);

    esp_read_mac(IDENTIFIER_MAC, ESP_MAC_EFUSE_FACTORY);
}

static void espnow_recv_cb(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len)
{
    uint8_t * mac_addr = recv_info->src_addr;
    uint8_t * des_addr = recv_info->des_addr;

    if (mac_addr == NULL || data == NULL || len <= 0) {
        ESP_LOGE(TAG, "Receive cb arg error");
        return;
    }

    //ESP_LOGI(TAG, "Receive broadcast ESPNOW data");

    if (len == 96 && HAS_WPS_STARTED == 0) { // hoo boy is this unsafe
        HAS_WPS_STARTED = 1; // this bit specifically is a lazy hack to avoid queueing
        // recv_cb is a task so we'll expect to see multiple of these

        esp_now_wps_packet packet = {0};
        memcpy(packet.ssid, data, 32);
        memcpy(packet.password, data + 32, 64);

        ESP_LOGI(TAG, "ssid: %s password: %s", packet.ssid, packet.password);

        write_string_to_nvs("ssid", packet.ssid);
        write_string_to_nvs("password", packet.password);

        // set led green and wait 3 seconds before rebooting.
        set_led_green();
        vTaskDelay(3000 / portTICK_PERIOD_MS);

        esp_restart();
    }
}

void wps_waiting_mode() {
    ESP_LOGI(TAG, "Waiting for credentials over ESP-NOW.");

    set_led_blue();

    // init wifi for espnow
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(espnow_recv_cb));

    // sweep channels for wps beacon
    for (int tries = 0; tries < 10; tries++) {
        for (int i = 1; i < 12; i++) {
            ESP_ERROR_CHECK(esp_wifi_set_channel(i, WIFI_SECOND_CHAN_NONE));

            vTaskDelay(500 / portTICK_PERIOD_MS);
        }
    }
}

// Main application
void app_main() {
    // Initialize NVS
    throwie_nvs_init();
    set_up_reset();

    const char *ssid = read_string_from_nvs("ssid");
    const char *password = read_string_from_nvs("password");

    if (strcmp(ssid, "NONE") == 0) {
        // no stored credentials. can't start up. go into wps waiting mode.
        wps_waiting_mode();
        vTaskDelay(10000 / portTICK_PERIOD_MS);
        esp_restart();
    }

    play_startup_pattern();

    wifi_init_sta("sensorcoex", ssid, password);

    set_up_proxy_socket();

    // init sntp
    init_time();

    verify_successful_ota();

    // Set up OTA support.
    setup_ota(CONFIG_FIRMWARE_PATH, CONFIG_FIRMWARE_VERSION_PATH, false);

    csi_init();

    // Set up remote control.
    control_setup();

    // iwefiwefhnwief
    init_compression_buffers();

    // Disable RGB LED on C6 devboard.
    gpio_set_level(8, 0);

    ESP_LOGI(TAG, "Ready to receive!");
    IS_READY = 1;

    // flash rgb to indicate ready.
    stop_startup_pattern();
    cycle_rgb();

    init_bme280();
    set_up_pir();

    while (true) {
        if (!IS_READY) {
            vTaskDelay(1000);
            continue;
        }

        if (IS_BATCH_CHANGE_NOTIFICATION || IS_COMPRESSION_CHANGE_NOTIFICATION) {
            ESP_LOGI(TAG, "Resetting compression buffers.");

            IS_BATCH_CHANGE_NOTIFICATION = 0;
            IS_COMPRESSION_CHANGE_NOTIFICATION = 0;

            init_compression_buffers();
        }

        vTaskDelay(1000);
    }
}
