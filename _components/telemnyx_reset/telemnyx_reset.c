#include "driver/gpio.h"
#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "led_strip.h"
#include "store.h"

#define RESET_PIN GPIO_NUM_9
#define RGB_LED_PIN GPIO_NUM_8

#define RESET_HOLD_TIME 10000000 // 10 s in us
#define RESET_HOLD_WARN_TIME 3000000 // 3 s in us, countdown blink starts here
#define RESET_BLINK_PERIOD 250000 // 250 ms in us
#define RESET_CONFIRM_TIME 2000 // 2 s in ms, solid red before restarting

#define RGB_LED_BRIGHTNESS 13
#define NUM_LEDS 5

const char *RESET_TAG = "telemnyx_reset";

int RESET_STATE = 0;

static led_strip_handle_t led_strip;

// STYLE-DEVIATION: event group instead of a polled bool, so stop_startup_pattern() can
// wait until the pattern task has let go of the LED strip before anyone else drives it.
#define STARTUP_PATTERN_STOP_BIT BIT0
#define STARTUP_PATTERN_DONE_BIT BIT1

static EventGroupHandle_t s_startup_pattern_event_group;
TaskHandle_t StartupPatternTaskHandle = NULL;

QueueHandle_t interruptQueue;

static void IRAM_ATTR gpio_interrupt_handler(void *args)
{
    int pinNumber = (int)args;
    xQueueSendFromISR(interruptQueue, &pinNumber, NULL);
}

static float skewed_sin(float pos, float skew_factor) {
    // pos: 0–1
    // skew_factor > 1 stretches black, < 1 stretches green
    float phase = pos * 2.0f * M_PI;
    float s = sinf(phase);

    // Map sine (-1..1) to (0..1) and apply skew
    float normalized = 0.5f + 0.5f * s;
    if (skew_factor != 1.0f) {
        // Gamma-like skew curve
        normalized = powf(normalized, skew_factor);
    }
    return normalized;
}

void stop_startup_pattern() {
    if (StartupPatternTaskHandle == NULL) {
        return;
    }

    xEventGroupSetBits(s_startup_pattern_event_group, STARTUP_PATTERN_STOP_BIT);

    // wait for the task to clear the LEDs and finish.
    xEventGroupWaitBits(
        s_startup_pattern_event_group, STARTUP_PATTERN_DONE_BIT, pdFALSE, pdFALSE, portMAX_DELAY
    );
    StartupPatternTaskHandle = NULL;
}

void startup_pattern_task() {
    const float scroll_speed = 0.05f;  // smaller = smoother motion
    const int total_frames   = 600;    // longer run for smooth loop
    const int frame_delay_ms = 20;     // faster refresh rate

    // Telnyx brand colours (telnyx.com/media-kit): black #000000 and green #00E3AA.
    // black on a WS2812 is off, so this reads as a green wave moving over dark pixels.
    // Black (R,G,B) = (0, 0, 0)
    const float black_r = 0, black_g = 0, black_b = 0;
    // Telnyx green (R,G,B) = (0, 227, 170)
    const float green_r = 0, green_g = 227, green_b = 170;

    const float black_bias = 1.5f; // >1 = black lasts longer, <1 = green lasts longer
    
    int frame = 0;
    while (!(xEventGroupGetBits(s_startup_pattern_event_group) & STARTUP_PATTERN_STOP_BIT)) {
        for (int i = 0; i < NUM_LEDS; i++) {
            float pos = fmodf((i * 0.5f) + (frame * scroll_speed), NUM_LEDS) / NUM_LEDS;
            float blend = skewed_sin(pos, black_bias);

            float r_f = black_r + (green_r - black_r) * blend;
            float g_f = black_g + (green_g - black_g) * blend;
            float b_f = black_b + (green_b - black_b) * blend;

            float brightness_factor = 0.20f + 0.70f * (0.5f + 0.5f * sinf((float)i / (NUM_LEDS - 1) * M_PI));
            float brightness_scale = RGB_LED_BRIGHTNESS / 255.0f;

            uint8_t r = (uint8_t)(r_f * brightness_factor * brightness_scale);
            uint8_t g = (uint8_t)(g_f * brightness_factor * brightness_scale);
            uint8_t b = (uint8_t)(b_f * brightness_factor * brightness_scale);

            led_strip_set_pixel(led_strip, i, r, g, b);
        }

        led_strip_refresh(led_strip);
        vTaskDelay(pdMS_TO_TICKS(frame_delay_ms));
        frame++;
    }

    // Optional: clear LEDs when stopping
    for (int i = 0; i < NUM_LEDS; i++) {
        led_strip_set_pixel(led_strip, i, 0, 0, 0);
    }
    led_strip_refresh(led_strip);

    xEventGroupSetBits(s_startup_pattern_event_group, STARTUP_PATTERN_DONE_BIT);
    vTaskDelete(NULL);
}

void play_startup_pattern() {
    if (s_startup_pattern_event_group == NULL) {
        s_startup_pattern_event_group = xEventGroupCreate();
    }
    xEventGroupClearBits(
        s_startup_pattern_event_group, STARTUP_PATTERN_STOP_BIT | STARTUP_PATTERN_DONE_BIT
    );

    xTaskCreatePinnedToCore(startup_pattern_task, "StartupPatternTask", 2048, NULL, 5, &StartupPatternTaskHandle, 0);
}

void set_led_red() {
    led_strip_set_pixel(led_strip, 0, RGB_LED_BRIGHTNESS, 0, 0);
    led_strip_refresh(led_strip);
}

void set_led_green() {
    led_strip_set_pixel(led_strip, 0, 0, RGB_LED_BRIGHTNESS, 0);
    led_strip_refresh(led_strip);
}

void set_led_blue() {
    led_strip_set_pixel(led_strip, 0, 0, 0, RGB_LED_BRIGHTNESS);
    led_strip_refresh(led_strip);
}

void set_led_orange() {
    led_strip_set_pixel(led_strip, 0, RGB_LED_BRIGHTNESS, 15, 0);
    led_strip_refresh(led_strip);
}

void turn_off_led() {
    led_strip_clear(led_strip);
}

void cycle_rgb() {
    set_led_red();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    set_led_green();
    vTaskDelay(1000 / portTICK_PERIOD_MS);
    set_led_blue();
    vTaskDelay(1000 / portTICK_PERIOD_MS);

    turn_off_led();
}

void identify() {
    for (int i = 0; i < 5; i++) {
        set_led_blue();
        vTaskDelay(500 / portTICK_PERIOD_MS);
        turn_off_led();
        vTaskDelay(500 / portTICK_PERIOD_MS);
    }
}

// holding BOOT for 10 s clears the reading queue and restarts.
// it never touches device_id, key_id, secret, ingest_url, wifi creds, boot_id or seq_ceil:
// those come from nvs.bin, and a full reset is a reflash from a laptop (see README).
void reset_procedure() {
    ESP_LOGW(RESET_TAG, "BOOT held for 10 s. Clearing the reading queue and restarting.");
    set_led_red();

    vTaskDelay(RESET_CONFIRM_TIME / portTICK_PERIOD_MS);

    if (store_clear() != 0) {
        ESP_LOGE(RESET_TAG, "Could not clear the reading queue.");
    }

    led_strip_clear(led_strip);
    esp_restart();
}

// TODO: the countdown drives pixel 0 directly. Hand it to led_task once that exists (M1),
// so only one task drives the strip.
void check_reset_state(void *params) {
    int pinNumber;

    while (true) {
        if (xQueueReceive(interruptQueue, &pinNumber, portMAX_DELAY)) {
            int64_t press_time = esp_timer_get_time();
            bool countdown_started = false;
            bool blink_on = false;

            // Wait for button release (polling), or for the hold to reach RESET_HOLD_TIME.
            while (gpio_get_level(RESET_PIN) == 0) {
                int64_t held_time = esp_timer_get_time() - press_time;

                if (held_time >= RESET_HOLD_TIME) {
                    reset_procedure();
                }

                if (held_time >= RESET_HOLD_WARN_TIME) {
                    if (!countdown_started) {
                        ESP_LOGI(
                            RESET_TAG, "BOOT held. Keep holding to reset, release to cancel."
                        );
                        countdown_started = true;
                    }

                    // blink orange while counting down.
                    bool on = ((held_time / RESET_BLINK_PERIOD) % 2) == 0;
                    if (on != blink_on) {
                        blink_on = on;
                        if (on) {
                            set_led_orange();
                        } else {
                            turn_off_led();
                        }
                    }
                }

                vTaskDelay(10 / portTICK_PERIOD_MS); // debounce + CPU relief
            }

            if (countdown_started) {
                ESP_LOGI(RESET_TAG, "BOOT released before 10 s. Reset cancelled.");
                turn_off_led();
            }

            // drop edges queued by contact bounce during the press.
            xQueueReset(interruptQueue);
        }
    }
}

void set_up_reset() {
    ESP_LOGI(RESET_TAG, "Setting up ResetTask.");

    gpio_config_t button_config = {
        .pin_bit_mask = (1ULL << RESET_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE // Прерывание по низкому уровню
    };
    gpio_config(&button_config);

    // create the queue before the ISR can write to it.
    interruptQueue = xQueueCreate(10, sizeof(int));

    gpio_install_isr_service(0);
    gpio_isr_handler_add(RESET_PIN, gpio_interrupt_handler, (void *)RESET_PIN);

    // TODO: Reduce stack size once log state can be removed.
    xTaskCreatePinnedToCore(check_reset_state, "ResetTask", 2048, NULL, 1, NULL, 0);

    led_strip_config_t strip_config = {
        .strip_gpio_num = RGB_LED_PIN,
        .max_leds = 5,
    };

    led_strip_rmt_config_t rmt_config = {
        .resolution_hz = 10 * 1000 * 1000, // 10MHz
        .flags.with_dma = false,
    };

    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_config, &rmt_config, &led_strip));
    led_strip_clear(led_strip);
    led_strip_refresh(led_strip);
}
