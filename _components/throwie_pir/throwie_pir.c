#include "driver/gpio.h"
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "throwie_util.h"
#include "pirreading.pb-c.h"

#define PIR_PIN GPIO_NUM_11

#define READING_MSG_LEN 40
#define PIR_DELAY 500

const char *PIR_TAG = "throwie_pir";

int PIR_STATE = 0;

TaskHandle_t PIRTaskHandle = NULL;
QueueHandle_t pirInterruptQueue;

uint8_t pir_reading_buffer[READING_MSG_LEN];

void send_pir_update_message(int level) {
    ESP_EARLY_LOGI(PIR_TAG, "Sending PIRReading with level: %d", level);

    uint8_t *mac_addr = get_mac();

    Throwie__PIRReading msg = THROWIE__PIRREADING__INIT;
    msg.timestamp = xx_time_get_time();
    msg.device_mac.len = 6;
    msg.device_mac.data = mac_addr;
    msg.version = get_app_version();
    msg.level = level;

    memset(pir_reading_buffer, 0, sizeof(pir_reading_buffer));
	throwie__pirreading__pack(&msg, pir_reading_buffer + 1);

	size_t len = throwie__pirreading__get_packed_size(&msg);

	// Set first byte before protobuf to max to indicate pir reading.
	pir_reading_buffer[0] = 0x05;

    udp_client_task(pir_reading_buffer, len + 1);
}

static void IRAM_ATTR gpio_interrupt_handler(void *args) {
    int pinNumber = (int) args;
    xQueueSendFromISR(pirInterruptQueue, &pinNumber, NULL);
}

void check_pir_state(void *params) {
    int pinNumber;

    // Define our two states
    enum {
        STATE_IDLE,
        STATE_ACTIVE
    };
    int state = STATE_IDLE;

    while (true) {

        if (state == STATE_IDLE) {
            // --- We are OFF. Wait for any motion. ---
            // Block forever until the first interrupt
            if (xQueueReceive(pirInterruptQueue, &pinNumber, portMAX_DELAY)) {
                // Motion detected!
                state = STATE_ACTIVE;
                send_pir_update_message(1);
            }

        } else if (state == STATE_ACTIVE) {
            // --- We are ON. We need to see when motion stops. ---

            // 1. First, check if motion is *still* happening
            if (gpio_get_level(PIR_PIN) == 1) {
                // Pin is still HIGH (continuous motion).
                // Drain any flicker-interrupts that may have occurred.
                xQueueReceive(pirInterruptQueue, &pinNumber, 0);
                vTaskDelay(100 / portTICK_PERIOD_MS); // Poll every 100ms
                // Loop back to the top and stay in STATE_ACTIVE
                continue;
            }

            // 2. Pin is LOW. Motion has stopped. Start the cool-down.
            // Wait for PIR_DELAY, but wake up if a new interrupt fires.
            if (xQueueReceive(pirInterruptQueue, &pinNumber, PIR_DELAY / portTICK_PERIOD_MS)) {
                // RE-TRIGGER! Motion started again.
                // We are already in STATE_ACTIVE and our message is '1'.
                // Just loop back to the top. The 'if (gpio_get_level == 1)'
                // check will catch the new motion.
                continue;
            }

            // 3. Cool-down timer EXPIRED without a re-trigger.
            // Motion is officially over.
            state = STATE_IDLE;
            send_pir_update_message(0);
            // Loop will now restart in STATE_IDLE, waiting for first interrupt.
        }
    }

    vTaskDelete(NULL);
}

void set_up_pir() {
    ESP_LOGI(PIR_TAG, "Setting up PIRTask.");

    gpio_config_t pir_config = {
        .pin_bit_mask = (1ULL << PIR_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = true,
        .intr_type = GPIO_INTR_POSEDGE
    };
    gpio_config(&pir_config);

    pirInterruptQueue = xQueueCreate(10, sizeof(int));

    // gpio_install_isr_service(0);
    gpio_isr_handler_add(PIR_PIN, gpio_interrupt_handler, (void *) PIR_PIN);

    // TODO: Reduce stack size once log state can be removed.
    xTaskCreatePinnedToCore(check_pir_state, "PIRTask", 2048, NULL, 1, NULL, 0);
}
