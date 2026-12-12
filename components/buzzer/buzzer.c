/**
 * @file buzzer.c
 * @brief Controle do buzzer ativo (buzina) por GPIO no ESP-IDF.
 *
 * Mantém um estado compartilhado, protegido por mutex, e uma task FreeRTOS que a cada
 * TICK_MS liga ou desliga o GPIO conforme a buzina esteja em modo contínuo ou dentro de
 * um tempo determinado.
 */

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
/**
 * @brief Task FreeRTOS que aplica o estado da buzina ao GPIO.
 *
 * Laço infinito: a cada TICK_MS lê, sob o mutex, se a buzina deve estar ligada (modo
 * contínuo ou tempo temporizado ainda não expirado) e escreve o nível correspondente
 * no GPIO BUZZER_ACTIVE_GPIO.
 *
 * @param arg Não utilizado.
 */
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
/**
 * @brief Inicializa o buzzer ativo.
 *
 * Configura BUZZER_ACTIVE_GPIO como saída em nível baixo, cria o mutex que protege o
 * estado e inicia a task "buzzer" (prioridade 4, pilha de 2048). Deve ser chamada antes
 * de qualquer outra função deste módulo.
 *
 * @return ESP_OK em sucesso; ESP_ERR_NO_MEM se o mutex não puder ser criado; ESP_FAIL se
 *         a task não puder ser criada. Falha em gpio_config aborta via ESP_ERROR_CHECK.
 */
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

/**
 * @brief Liga a buzina por um tempo determinado.
 *
 * Define o instante final como o tick atual somado a duration_ms. Não altera o modo
 * contínuo definido por buzzer_horn_set().
 *
 * @param duration_ms Duração da buzina, em milissegundos.
 */
void buzzer_horn(uint32_t duration_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_horn_until = xTaskGetTickCount() + pdMS_TO_TICKS(duration_ms);
    xSemaphoreGive(s_lock);
}

/**
 * @brief Liga ou desliga a buzina em modo contínuo.
 *
 * Ao desligar (on = false), também cancela qualquer buzina temporizada em andamento.
 *
 * @param on true para manter a buzina ligada; false para desligá-la.
 */
void buzzer_horn_set(bool on)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_horn_hold = on;
    if (!on) s_horn_until = 0;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Desliga a buzina por completo.
 *
 * Zera o modo contínuo e a buzina temporizada. O GPIO é atualizado na próxima iteração
 * da task, em até TICK_MS.
 */
void buzzer_stop(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_horn_hold  = false;
    s_horn_until = 0;
    xSemaphoreGive(s_lock);
}
