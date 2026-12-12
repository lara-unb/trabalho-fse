/**
 * @file ultrassonic.c
 * @brief Medição de distância com sensor ultrassônico HC-SR04 no ESP-IDF, com detecção de obstáculo.
 *
 * Uma task FreeRTOS dispara um pulso no pino TRIG a cada período configurável e espera pela
 * largura do pulso no pino ECHO. Essa largura é medida pela ISR nas duas bordas do ECHO e
 * entregue à task por notificação. A distância passa por um filtro de mediana de 3 amostras
 * e por um limiar de obstáculo, e o callback é chamado apenas na transição de livre para
 * obstáculo.
 */

#include "ultrassonic.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"          // esp_rom_delay_us
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "ultrasonic";

// =============================================================================
// Parametros fixos
// =============================================================================
// Velocidade do som ~343 m/s => 58 us por cm (ida e volta).
#define US_PER_CM        58.0f
#define DIST_MIN_CM      2.0f     // faixa util do HC-SR04
#define DIST_MAX_CM      400.0f
#define ECHO_TIMEOUT_MS  30       // sem eco ate aqui => sem obstaculo na faixa

// =============================================================================
// Estado compartilhado (protegido por s_lock)
// =============================================================================
static SemaphoreHandle_t s_lock = NULL;

static float    s_distance  = ULTRASONIC_NO_READING;
static float    s_threshold = 20.0f;
static bool     s_obstacle  = false;
static uint32_t s_period_ms = 60;

static ultrasonic_obstacle_cb_t s_cb = NULL;

// Filtro de mediana de 3 amostras (reduz picos espurios).
static float s_buf[3];
static int   s_buf_count = 0;
static int   s_buf_idx   = 0;

// =============================================================================
// ISR do ECHO: mede a largura do pulso e notifica a task.
// =============================================================================
static volatile int64_t s_echo_start = 0;
static TaskHandle_t      s_task       = NULL;

/**
 * @brief Rotina de interrupção do pino ECHO, que mede a largura do pulso de eco.
 *
 * Na borda de subida, guarda o instante atual em s_echo_start. Na borda de descida, calcula
 * a largura em microssegundos e a envia à task "ultrasonic" como valor de notificação,
 * sobrescrevendo qualquer valor pendente. Se a task ainda não existir, não faz nada.
 *
 * @param arg Não utilizado (NULL em gpio_isr_handler_add()).
 */
static void IRAM_ATTR echo_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    if (gpio_get_level(ULTRASONIC_ECHO_GPIO)) {
        s_echo_start = now;                       // borda de subida
    } else {                                      // borda de descida
        if (s_task != NULL) {
            uint32_t width = (uint32_t)(now - s_echo_start);
            BaseType_t hpw = pdFALSE;
            xTaskNotifyFromISR(s_task, width, eSetValueWithOverwrite, &hpw);
            portYIELD_FROM_ISR(hpw);
        }
    }
}

// =============================================================================
// Filtro
// =============================================================================
/**
 * @brief Retorna a mediana de três valores.
 *
 * @param a Primeiro valor.
 * @param b Segundo valor.
 * @param c Terceiro valor.
 * @return O valor do meio, em ordem crescente.
 */
static float median3(float a, float b, float c)
{
    if ((a >= b && a <= c) || (a <= b && a >= c)) return a;
    if ((b >= a && b <= c) || (b <= a && b >= c)) return b;
    return c;
}

// =============================================================================
// Task de medicao
// =============================================================================
/**
 * @brief Task FreeRTOS que executa o ciclo de medição, o filtro e a detecção de obstáculo.
 *
 * Em cada ciclo:
 *  - limpa notificações antigas e gera o pulso de TRIG (10 µs em alto);
 *  - espera até ECHO_TIMEOUT_MS pela largura do eco, convertendo para centímetros
 *    (largura / 58) e aceitando só valores entre DIST_MIN_CM e DIST_MAX_CM;
 *  - se houver leitura válida, adiciona ao filtro de mediana de 3 amostras;
 *  - sob o mutex, atualiza a distância e o estado de obstáculo (distância <= limiar);
 *  - fora do mutex, chama o callback se houve transição de livre para obstáculo;
 *  - aguarda o período configurado.
 *
 * Leitura inválida ou timeout mantém a última distância válida.
 *
 * @param arg Não utilizado.
 */
static void ultrasonic_task(void *arg)
{
    s_task = xTaskGetCurrentTaskHandle();

    for (;;) {
        // Limpa notificacoes antigas (ecos atrasados de ciclos anteriores).
        xTaskNotifyStateClear(NULL);

        // Pulso de disparo: TRIG em ALTO por 10 us.
        gpio_set_level(ULTRASONIC_TRIG_GPIO, 0);
        esp_rom_delay_us(3);
        gpio_set_level(ULTRASONIC_TRIG_GPIO, 1);
        esp_rom_delay_us(10);
        gpio_set_level(ULTRASONIC_TRIG_GPIO, 0);

        // Aguarda a ISR entregar a largura do eco (ou estoura o timeout).
        uint32_t width_us = 0;
        bool got = xTaskNotifyWait(0, 0xFFFFFFFFUL, &width_us,
                                   pdMS_TO_TICKS(ECHO_TIMEOUT_MS)) == pdTRUE;

        float raw = ULTRASONIC_NO_READING;
        if (got) {
            float d = width_us / US_PER_CM;
            if (d >= DIST_MIN_CM && d <= DIST_MAX_CM) {
                raw = d;
            }
        }

        // Atualiza estado + filtro + deteccao de obstaculo.
        ultrasonic_obstacle_cb_t cb_to_call = NULL;
        float cb_dist = 0.0f;

        xSemaphoreTake(s_lock, portMAX_DELAY);

        float filtered = s_distance;
        if (raw != ULTRASONIC_NO_READING) {
            s_buf[s_buf_idx] = raw;
            s_buf_idx = (s_buf_idx + 1) % 3;
            if (s_buf_count < 3) s_buf_count++;

            filtered = (s_buf_count == 3)
                         ? median3(s_buf[0], s_buf[1], s_buf[2])
                         : raw;
            s_distance = filtered;
        }
        // Obs.: timeout/leitura invalida mantem a ultima distancia valida.

        bool now_obstacle = (s_distance != ULTRASONIC_NO_READING &&
                             s_distance <= s_threshold);
        if (now_obstacle && !s_obstacle) {     // transicao livre -> obstaculo
            cb_to_call = s_cb;
            cb_dist    = s_distance;
        }
        s_obstacle = now_obstacle;

        uint32_t period = s_period_ms;
        xSemaphoreGive(s_lock);

        if (cb_to_call != NULL) {
            cb_to_call(cb_dist);
        }

        vTaskDelay(pdMS_TO_TICKS(period));
    }
}

// =============================================================================
// API publica
// =============================================================================
/**
 * @brief Inicializa o HC-SR04 e inicia a task de medição.
 *
 * Configura TRIG como saída em nível baixo e ECHO como entrada com interrupção nas duas
 * bordas. Cria o mutex, instala o serviço de ISR do GPIO (aceitando ESP_ERR_INVALID_STATE,
 * caso já tenha sido instalado) e registra a ISR do ECHO. Inicia a task "ultrasonic"
 * (prioridade 5, pilha de 3072). Deve ser chamada antes das outras funções deste módulo.
 *
 * @return ESP_OK em sucesso; ESP_ERR_NO_MEM se o mutex não puder ser criado; o erro de
 *         gpio_install_isr_service, se for diferente de ESP_ERR_INVALID_STATE; ESP_FAIL se a
 *         task não puder ser criada. Falhas de gpio_config e de gpio_isr_handler_add abortam
 *         via ESP_ERROR_CHECK.
 */
esp_err_t ultrasonic_init(void)
{
    // TRIG como saida.
    gpio_config_t trig = {
        .pin_bit_mask = (1ULL << ULTRASONIC_TRIG_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&trig));
    gpio_set_level(ULTRASONIC_TRIG_GPIO, 0);

    // ECHO como entrada com interrupcao em ambas as bordas.
    gpio_config_t echo = {
        .pin_bit_mask = (1ULL << ULTRASONIC_ECHO_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_ANYEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&echo));

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "Falha ao criar mutex");
        return ESP_ERR_NO_MEM;
    }

    // Servico de ISR de GPIO (ignora ESP_ERR_INVALID_STATE se ja instalado
    // por outro modulo, ex.: sensor de choque).
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service: %s", esp_err_to_name(err));
        return err;
    }
    ESP_ERROR_CHECK(gpio_isr_handler_add(ULTRASONIC_ECHO_GPIO, echo_isr, NULL));

    if (xTaskCreate(ultrasonic_task, "ultrasonic", 3072, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Ultrassom iniciado (TRIG=%d, ECHO=%d, periodo=%lu ms)",
             ULTRASONIC_TRIG_GPIO, ULTRASONIC_ECHO_GPIO,
             (unsigned long)s_period_ms);
    return ESP_OK;
}

/**
 * @brief Retorna a última distância válida medida, em centímetros.
 *
 * @return Distância em cm, ou ULTRASONIC_NO_READING se ainda não houve nenhuma leitura válida.
 */
float ultrasonic_get_distance_cm(void)
{
    float d;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    d = s_distance;
    xSemaphoreGive(s_lock);
    return d;
}

/**
 * @brief Informa se há obstáculo dentro do limiar na última medição.
 *
 * @return true se a distância filtrada é menor ou igual ao limiar; false caso contrário.
 */
bool ultrasonic_obstacle_detected(void)
{
    bool o;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    o = s_obstacle;
    xSemaphoreGive(s_lock);
    return o;
}

/**
 * @brief Define a distância limite para considerar que há obstáculo.
 *
 * @param cm Limiar em centímetros. Vale a partir da próxima medição.
 */
void ultrasonic_set_threshold(float cm)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_threshold = cm;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Define o intervalo entre medições.
 *
 * Valores menores que 60 ms são elevados para 60 ms, para dar tempo ao eco de cada ciclo.
 *
 * @param ms Intervalo entre medições, em milissegundos.
 */
void ultrasonic_set_period(uint32_t ms)
{
    if (ms < 60) ms = 60;  // protege o tempo minimo entre medicoes
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_period_ms = ms;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Registra a função chamada quando um obstáculo aparece (transição de livre para obstáculo).
 *
 * O callback recebe a distância filtrada no momento da detecção e roda na task
 * "ultrasonic", fora do mutex. Passe NULL para removê-lo.
 *
 * @param cb Função do tipo ultrasonic_obstacle_cb_t, ou NULL.
 */
void ultrasonic_set_obstacle_callback(ultrasonic_obstacle_cb_t cb)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cb = cb;
    xSemaphoreGive(s_lock);
}
