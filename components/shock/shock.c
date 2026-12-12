/**
 * @file shock.c
 * @brief Detecção de colisão por sensores de choque (interrupção GPIO) no ESP-IDF.
 *
 * Cada sensor gera uma interrupção na borda configurada (SHOCK_ACTIVE_LOW define se é
 * descida ou subida). A ISR aplica um debounce por tempo, por sensor, e envia o índice do
 * sensor para uma fila. Uma task FreeRTOS retira o evento da fila, incrementa o contador,
 * marca o estado de colisão, registra o log e chama o callback do usuário fora do contexto
 * de interrupção.
 */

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
/**
 * @brief Rotina de interrupção de um sensor de choque, com debounce por tempo.
 *
 * Lê o instante atual em microssegundos. Se a última aceitação deste sensor foi há menos
 * de s_debounce_us, descarta a interrupção como repique. Caso contrário, registra o
 * instante e envia o índice do sensor para s_evt_q. Não bloqueia.
 *
 * @param arg Índice do sensor, passado como ponteiro (void *) em gpio_isr_handler_add().
 */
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
/**
 * @brief Task FreeRTOS que trata cada colisão aceita pela ISR.
 *
 * Aguarda indefinidamente um índice na fila. Para cada evento, sob o mutex, incrementa o
 * contador, marca o estado de colisão e copia o callback. Fora do mutex, registra o log de
 * aviso e chama o callback com o índice do sensor. A task tem prioridade 7 e pilha de 2560.
 *
 * @param arg Não utilizado.
 */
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
/**
 * @brief Inicializa os sensores de choque, a fila de eventos e a task de tratamento.
 *
 * Configura os pinos de SHOCK_SENSOR_GPIOS como entrada, sem pull-up ou pull-down, com
 * interrupção na borda definida por SHOCK_ACTIVE_LOW. Cria o mutex e a fila (8 posições),
 * instala o serviço de ISR do GPIO (aceitando ESP_ERR_INVALID_STATE, caso já tenha sido
 * instalado), registra a ISR de cada sensor e inicia a task "shock" (prioridade 7, pilha de
 * 2560). Deve ser chamada uma vez, antes das outras funções deste módulo.
 *
 * @return ESP_OK em sucesso; o erro de gpio_install_isr_service, se for diferente de
 *         ESP_ERR_INVALID_STATE; ESP_ERR_NO_MEM se o mutex ou a fila não puderem ser criados;
 *         ESP_FAIL se a task não puder ser criada. Falhas de gpio_config e de
 *         gpio_isr_handler_add abortam via ESP_ERROR_CHECK.
 */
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

/**
 * @brief Registra a função chamada a cada colisão aceita.
 *
 * O callback roda na task "shock", fora do mutex e fora da ISR. Passe NULL para removê-lo.
 *
 * @param cb Função do tipo shock_cb_t, que recebe o índice do sensor acionado, ou NULL.
 */
void shock_set_callback(shock_cb_t cb)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cb = cb;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Define a janela de debounce por sensor.
 *
 * Interrupções de um mesmo sensor dentro da janela são descartadas. Vale a partir da
 * próxima interrupção.
 *
 * @param ms Janela de debounce, em milissegundos.
 */
void shock_set_debounce(uint32_t ms)
{
    s_debounce_us = ms * 1000;  // leitura/escrita de 32 bits e atomica no ESP32
}

/**
 * @brief Informa se houve colisão desde a última chamada a shock_clear().
 *
 * @return true se alguma colisão foi registrada e ainda não foi limpa; false caso contrário.
 */
bool shock_triggered(void)
{
    bool t;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    t = s_latched;
    xSemaphoreGive(s_lock);
    return t;
}

/**
 * @brief Limpa o estado de colisão (latch) sem zerar o contador total.
 */
void shock_clear(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_latched = false;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Retorna o número total de colisões aceitas desde a inicialização.
 *
 * @return Contador de colisões, que não é zerado por shock_clear().
 */
uint32_t shock_count(void)
{
    uint32_t c;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    c = s_count;
    xSemaphoreGive(s_lock);
    return c;
}
