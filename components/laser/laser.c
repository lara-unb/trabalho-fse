/**
 * @file laser.c
 * @brief Controle de um módulo laser por GPIO no ESP-IDF, com disparo pulsado e modo contínuo.
 *
 * Mantém um estado compartilhado protegido por mutex e uma task FreeRTOS que, a cada
 * LASER_TICK_MS, executa a máquina de estados: liga o feixe em modo contínuo, inicia um
 * pulso quando há pedido pendente, encerra o pulso ao fim do tempo e garante o desligamento
 * fora de disparo. Um cooldown impede novos disparos logo após o anterior.
 */

#include "laser.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "laser";

// =============================================================================
// SEGURANCA: use um modulo de laser de BAIXA potencia (<= 1 mW, classe 2).
// No modo continuo o feixe varre o ambiente de forma imprevisivel; evite
// apontar para os olhos. O cooldown do disparo pulsado tambem reduz a chance
// de "saturacao de acertos" entre os robos.
// =============================================================================

#define LASER_TICK_MS  10  // resolucao da maquina de estados (~100 Hz)

// --- Estado compartilhado (protegido por s_lock) -----------------------------
static SemaphoreHandle_t s_lock = NULL;

static bool       s_continuous     = false;
static bool       s_firing         = false;
static bool       s_fire_requested = false;
static bool       s_is_on          = false;

static TickType_t s_fire_until     = 0;  // fim do pulso atual
static TickType_t s_cooldown_until = 0;  // momento em que novo disparo e liberado

static uint32_t   s_pulse_ms    = 150;
static uint32_t   s_cooldown_ms = 800;

static laser_fire_cb_t s_on_fire_cb = NULL;

// --- Controle do hardware ----------------------------------------------------
/**
 * @brief Escreve o nível do GPIO do laser e registra o estado atual.
 *
 * Não adquire o mutex: quem chama deve estar com s_lock tomado, ou ser a própria task.
 *
 * @param on true para ligar o feixe; false para desligá-lo.
 */
static void laser_write(bool on)
{
    gpio_set_level(LASER_GPIO, on ? 1 : 0);
    s_is_on = on;
}

// =============================================================================
// Task de controle
// =============================================================================
/**
 * @brief Task FreeRTOS que executa a máquina de estados do laser.
 *
 * Laço infinito. A cada LASER_TICK_MS, sob o mutex:
 *  - em modo contínuo, mantém o feixe ligado e descarta pedidos de pulso;
 *  - fora do modo contínuo, inicia um pulso se houver pedido pendente, encerra o pulso
 *    quando s_fire_until é atingido e desliga o feixe se não houver disparo em curso.
 *
 * A função de callback de disparo, se houver, é chamada fora do mutex.
 *
 * @param arg Não utilizado.
 */
static void laser_task(void *arg)
{
    const TickType_t tick = pdMS_TO_TICKS(LASER_TICK_MS);

    for (;;) {
        laser_fire_cb_t cb_to_call = NULL;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        TickType_t now = xTaskGetTickCount();

        if (s_continuous) {
            // Modo continuo: feixe sempre ligado, ignora pulsos.
            s_firing         = false;
            s_fire_requested = false;
            if (!s_is_on) {
                laser_write(true);
            }
        } else {
            // Inicia um novo disparo se houver pedido pendente.
            if (s_fire_requested && !s_firing) {
                s_fire_requested = false;
                s_firing         = true;
                s_fire_until     = now + pdMS_TO_TICKS(s_pulse_ms);
                laser_write(true);
                cb_to_call = s_on_fire_cb;  // chamar fora do lock
            }

            // Encerra o disparo quando o pulso termina.
            if (s_firing && now >= s_fire_until) {
                s_firing = false;
                laser_write(false);
            }

            // Fora de disparo e fora do modo continuo => garante desligado.
            if (!s_firing && s_is_on) {
                laser_write(false);
            }
        }

        xSemaphoreGive(s_lock);

        if (cb_to_call != NULL) {
            cb_to_call();
        }

        vTaskDelay(tick);
    }
}

// =============================================================================
// API publica
// =============================================================================
/**
 * @brief Inicializa o módulo laser.
 *
 * Configura LASER_GPIO como saída, deixa o feixe apagado, cria o mutex que protege o
 * estado e inicia a task "laser" (prioridade 4, pilha de 2560). Deve ser chamada antes
 * de qualquer outra função deste módulo.
 *
 * @return ESP_OK em sucesso; o erro de gpio_config se a configuração do pino falhar;
 *         ESP_ERR_NO_MEM se o mutex não puder ser criado; ESP_FAIL se a task não puder
 *         ser criada.
 */
esp_err_t laser_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << LASER_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Falha no gpio_config: %s", esp_err_to_name(err));
        return err;
    }
    gpio_set_level(LASER_GPIO, 0);  // comeca apagado
    s_is_on = false;

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "Falha ao criar mutex");
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(laser_task, "laser", 2560, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Laser inicializado no GPIO %d (pulso=%lu ms, cooldown=%lu ms)",
             LASER_GPIO, (unsigned long)s_pulse_ms, (unsigned long)s_cooldown_ms);
    return ESP_OK;
}

/**
 * @brief Liga ou desliga o modo contínuo do laser.
 *
 * No modo contínuo o feixe fica sempre ligado e os pedidos de disparo pulsado são
 * ignorados por laser_fire(). Ao desligar o modo, a máquina de estados volta a controlar
 * o feixe pelos pulsos.
 *
 * @param enable true para ativar o modo contínuo; false para voltar ao modo pulsado.
 */
void laser_set_continuous(bool enable)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_continuous = enable;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Solicita um disparo pulsado.
 *
 * O pedido é aceito somente se o modo contínuo estiver desligado, não houver pulso em
 * curso nem pedido pendente, e o cooldown anterior já tiver terminado. Ao aceitar, o
 * cooldown começa a contar a partir deste momento. O pulso é iniciado pela task na
 * próxima iteração.
 *
 * @return true se o pedido foi aceito; false se foi recusado.
 */
bool laser_fire(void)
{
    bool accepted = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    TickType_t now = xTaskGetTickCount();
    if (!s_continuous && !s_firing && !s_fire_requested && now >= s_cooldown_until) {
        s_fire_requested = true;
        s_cooldown_until = now + pdMS_TO_TICKS(s_cooldown_ms);
        accepted = true;
    }
    xSemaphoreGive(s_lock);
    return accepted;
}

/**
 * @brief Informa se o feixe está ligado no momento.
 *
 * @return true se o GPIO do laser está em nível alto; false caso contrário.
 */
bool laser_is_on(void)
{
    bool on;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    on = s_is_on;
    xSemaphoreGive(s_lock);
    return on;
}

/**
 * @brief Define a duração do pulso e o cooldown entre disparos.
 *
 * Os novos valores valem a partir do próximo pulso e do próximo cooldown iniciado.
 *
 * @param pulse_ms    Duração do pulso, em milissegundos.
 * @param cooldown_ms Intervalo mínimo entre o aceite de um disparo e o próximo, em
 *                    milissegundos.
 */
void laser_config(uint32_t pulse_ms, uint32_t cooldown_ms)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pulse_ms    = pulse_ms;
    s_cooldown_ms = cooldown_ms;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Registra a função chamada ao iniciar cada pulso.
 *
 * A função é executada na task do laser, fora do mutex, logo após o feixe ser ligado.
 * Passe NULL para remover o callback.
 *
 * @param cb Ponteiro para a função de callback do tipo laser_fire_cb_t, ou NULL.
 */
void laser_set_on_fire_callback(laser_fire_cb_t cb)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_on_fire_cb = cb;
    xSemaphoreGive(s_lock);
}
