#include "driver/gpio.h"
#include <inttypes.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "telemnyx_pir.h"

#define PIR_PIN GPIO_NUM_11

#define PIR_DELAY 500
#define PIR_WARMUP_TIME 30000 // ms. EKMB circuit stability time, ~25 s typ (docs/INVENTORY.md)
#define PIR_QUIET_TIME 120000000 // us. motion after 2 min of quiet asks for a reading now
#define PIR_READING_MIN_GAP 10000000 // us. at most one immediate reading per 10 s

#define PIR_READING_BIT BIT0

const char *PIR_TAG = "telemnyx_pir";

TaskHandle_t PIRTaskHandle = NULL;
QueueHandle_t pirInterruptQueue;

// PIRTask counts motion; SensorTask takes the count with each reading.
static SemaphoreHandle_t motion_mutex = NULL;
static uint32_t motion_count = 0;

// PIRTask sets PIR_READING_BIT; SensorTask waits on it.
static EventGroupHandle_t s_pir_event_group = NULL;

static uint32_t count_motion() {
    xSemaphoreTake(motion_mutex, portMAX_DELAY);
    motion_count++;
    uint32_t count = motion_count;
    xSemaphoreGive(motion_mutex);
    return count;
}

uint32_t take_motion_count() {
    if (motion_mutex == NULL) {
        return 0;
    }

    xSemaphoreTake(motion_mutex, portMAX_DELAY);
    uint32_t count = motion_count;
    motion_count = 0;
    xSemaphoreGive(motion_mutex);
    return count;
}

bool wait_for_motion_reading(uint32_t timeout_ms) {
    if (s_pir_event_group == NULL) {
        vTaskDelay(timeout_ms / portTICK_PERIOD_MS);
        return false;
    }

    EventBits_t bits = xEventGroupWaitBits(
        s_pir_event_group, PIR_READING_BIT, pdTRUE, pdFALSE, timeout_ms / portTICK_PERIOD_MS
    );
    return (bits & PIR_READING_BIT) != 0;
}

static void IRAM_ATTR gpio_interrupt_handler(void *args) {
    int pinNumber = (int) args;
    xQueueSendFromISR(pirInterruptQueue, &pinNumber, NULL);
}

void check_pir_state(void *params) {
    int pinNumber;
    int64_t last_activity_time = 0; // us. last trigger or end of motion
    int64_t last_reading_time = 0; // us. last immediate reading asked for
    bool has_activity = false;
    bool has_reading = false;

    // warm-up: the PIR output isn't reliable until its circuit settles. ignore triggers.
    int ignored = 0;
    int64_t warmup_end = esp_timer_get_time() + (int64_t) PIR_WARMUP_TIME * 1000;
    while (esp_timer_get_time() < warmup_end) {
        int64_t remaining_ms = (warmup_end - esp_timer_get_time()) / 1000 + 1;
        if (xQueueReceive(pirInterruptQueue, &pinNumber, remaining_ms / portTICK_PERIOD_MS)) {
            ignored++;
        }
    }
    ESP_LOGI(PIR_TAG, "PIR warm-up finished. ignored_triggers=%d", ignored);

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

                // the first motion after a quiet spell asks for a reading now (rate limited).
                int64_t now = esp_timer_get_time();
                bool was_quiet = !has_activity || now - last_activity_time >= PIR_QUIET_TIME;
                bool gap_ok = !has_reading || now - last_reading_time >= PIR_READING_MIN_GAP;
                bool immediate = was_quiet && gap_ok;

                uint32_t count = count_motion();
                if (immediate) {
                    last_reading_time = now;
                    has_reading = true;
                    xEventGroupSetBits(s_pir_event_group, PIR_READING_BIT);
                }
                last_activity_time = now;
                has_activity = true;

                ESP_LOGI(
                    PIR_TAG,
                    "PIR motion. motion_count=%" PRIu32 " immediate=%s",
                    count,
                    immediate ? "y" : "n"
                );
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
            // Motion is officially over. the quiet spell starts now.
            state = STATE_IDLE;
            last_activity_time = esp_timer_get_time();
            ESP_LOGI(PIR_TAG, "PIR motion ended.");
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
    motion_mutex = xSemaphoreCreateMutex();
    s_pir_event_group = xEventGroupCreate();

    // gpio_install_isr_service(0);
    gpio_isr_handler_add(PIR_PIN, gpio_interrupt_handler, (void *) PIR_PIN);

    xTaskCreatePinnedToCore(check_pir_state, "PIRTask", 3072, NULL, 1, &PIRTaskHandle, 0);
}
