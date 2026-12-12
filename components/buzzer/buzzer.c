#include "buzzer.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "buzzer";

#define TICK_MS 10

// =============================================================================
// Estado compartilhado (protegido por s_lock)
// =============================================================================
static SemaphoreHandle_t s_lock = NULL;

static bool       s_horn_hold  = false;       // buzina continua
static TickType_t s_horn_until = 0;           // buzina temporizada

// =============================================================================
// Task: aciona o buzzer ativo (buzina) conforme o estado.
// =============================================================================
static void buzzer_task(void *arg)
{
    const TickType_t tick = pdMS_TO_TICKS(TICK_MS);

    for (;;) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        TickType_t now = xTaskGetTickCount();
        bool horn_on = s_horn_hold || (s_horn_until != 0 && now < s_horn_until);
        xSemaphoreGive(s_lock);

        gpio_set_level(BUZZER_ACTIVE_GPIO, horn_on ? 1 : 0);

        vTaskDelay(tick);
    }
}

// =============================================================================
// API publica
// =============================================================================
esp_err_t buzzer_init(void)
{
    // Buzzer ativo: GPIO de saida.
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BUZZER_ACTIVE_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(BUZZER_ACTIVE_GPIO, 0);

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "Falha ao criar mutex");
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(buzzer_task, "buzzer", 2048, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Buzzer ativo iniciado (GPIO%d)", BUZZER_ACTIVE_GPIO);
    return ESP_OK;
}

void buzzer_horn(uint32_t duration_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_horn_until = xTaskGetTickCount() + pdMS_TO_TICKS(duration_ms);
    xSemaphoreGive(s_lock);
}

void buzzer_horn_set(bool on)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_horn_hold = on;
    if (!on) s_horn_until = 0;
    xSemaphoreGive(s_lock);
}

void buzzer_stop(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_horn_hold  = false;
    s_horn_until = 0;
    xSemaphoreGive(s_lock);
}
