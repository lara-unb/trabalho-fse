#include "shock.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <inttypes.h>

static const char *TAG = "shock";

static const int s_pins[SHOCK_SENSOR_COUNT] = SHOCK_SENSOR_GPIOS;

// =============================================================================
// Estado
// =============================================================================
static SemaphoreHandle_t s_lock  = NULL;
static QueueHandle_t     s_evt_q = NULL;      // indices de sensores acionados

static volatile int64_t  s_last_us[SHOCK_SENSOR_COUNT];   // ultimo aceite (ISR)
static volatile uint32_t s_debounce_us = SHOCK_DEBOUNCE_MS * 1000;

static uint32_t    s_count   = 0;
static bool        s_latched = false;
static shock_cb_t  s_cb      = NULL;

// =============================================================================
// ISR: aplica o debounce por tempo e so notifica disparos validos.
// =============================================================================
static void IRAM_ATTR shock_isr(void *arg)
{
    int idx = (int)arg;
    int64_t now = esp_timer_get_time();

    // Ignora repiques dentro da janela de debounce (vibracao do impacto).
    if (now - s_last_us[idx] < (int64_t)s_debounce_us) {
        return;
    }
    s_last_us[idx] = now;

    uint32_t i = (uint32_t)idx;
    BaseType_t hpw = pdFALSE;
    xQueueSendFromISR(s_evt_q, &i, &hpw);
    portYIELD_FROM_ISR(hpw);
}

// =============================================================================
// Task: trata a colisao fora do contexto de interrupcao.
// =============================================================================
static void shock_task(void *arg)
{
    uint32_t idx;
    for (;;) {
        if (xQueueReceive(s_evt_q, &idx, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        shock_cb_t cb;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_count++;
        s_latched = true;
        cb = s_cb;
        xSemaphoreGive(s_lock);

        ESP_LOGW(TAG, "Colisao detectada (sensor %"PRIu32")", idx);

        if (cb != NULL) {
            cb((int)idx);  // ex.: motors_evade(), rgb_led_set_mode(DAMAGE)...
        }
    }
}

// =============================================================================
// API publica
// =============================================================================
esp_err_t shock_init(void)
{
    uint64_t mask = 0;
    for (int i = 0; i < SHOCK_SENSOR_COUNT; i++) {
        mask |= (1ULL << s_pins[i]);
        s_last_us[i] = 0;
    }

    gpio_config_t io = {
        .pin_bit_mask = mask,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,    // 34-39 nao tem pull interno
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = SHOCK_ACTIVE_LOW ? GPIO_INTR_NEGEDGE : GPIO_INTR_POSEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    s_lock  = xSemaphoreCreateMutex();
    s_evt_q = xQueueCreate(8, sizeof(uint32_t));
    if (s_lock == NULL || s_evt_q == NULL) {
        ESP_LOGE(TAG, "Falha ao criar primitivos RTOS");
        return ESP_ERR_NO_MEM;
    }

    // Servico de ISR compartilhado (tolera ja estar instalado pelo ultrassom).
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service: %s", esp_err_to_name(err));
        return err;
    }

    for (int i = 0; i < SHOCK_SENSOR_COUNT; i++) {
        ESP_ERROR_CHECK(gpio_isr_handler_add(s_pins[i], shock_isr, (void *)i));
    }

    if (xTaskCreate(shock_task, "shock", 2560, NULL, 7, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Sensor(es) de choque iniciado(s): %d (debounce=%lu ms)",
             SHOCK_SENSOR_COUNT, (unsigned long)(s_debounce_us / 1000));
    return ESP_OK;
}

void shock_set_callback(shock_cb_t cb)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cb = cb;
    xSemaphoreGive(s_lock);
}

void shock_set_debounce(uint32_t ms)
{
    s_debounce_us = ms * 1000;  // leitura/escrita de 32 bits e atomica no ESP32
}

bool shock_triggered(void)
{
    bool t;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    t = s_latched;
    xSemaphoreGive(s_lock);
    return t;
}

void shock_clear(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_latched = false;
    xSemaphoreGive(s_lock);
}

uint32_t shock_count(void)
{
    uint32_t c;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    c = s_count;
    xSemaphoreGive(s_lock);
    return c;
}
