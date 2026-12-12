/**
 * @file motors.c
 * @brief Controle de dois motores (esquerdo e direito) por ponte H L298N no ESP-IDF.
 *
 * Os motores são comandados só pelos pinos de sentido (IN1 a IN4), sem PWM. Há um alvo
 * persistente, alterado por motors_set() e as funções de movimento, e uma fila de manobras
 * (motors_drive_for() e motors_evade()) que tem prioridade enquanto houver passos. Uma task
 * FreeRTOS aplica o comando a cada TASK_TICK_MS.
 */

#include "motors.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "motors";

#define TASK_TICK_MS      20

// Comando aplicado a um instante. "brake" tem prioridade sobre l/r.
// "ms" so e usado quando o comando esta na fila de manobras.
typedef struct {
    int      l;
    int      r;
    bool     brake;
    uint32_t ms;
} motor_cmd_t;

// =============================================================================
// Estado compartilhado (protegido por s_lock)
// =============================================================================
static SemaphoreHandle_t s_lock   = NULL;
static QueueHandle_t     s_step_q = NULL;          // fila de manobras

static motor_cmd_t s_target = {0, 0, false, 0};    // alvo "persistente"
static bool        s_cancel = false;               // pede cancelar manobra atual
static bool        s_busy   = false;               // manobra em execucao?

// =============================================================================
// Aplicacao no hardware
// =============================================================================
// Sem enable/PWM: so definimos o sentido pelos pinos IN. O modulo da
// velocidade e ignorado; apenas o sinal importa (frente/re/livre).
/**
 * @brief Aplica o sentido de um motor nos dois pinos IN da ponte H.
 *
 * Freio: ambos os pinos em alto. Frente (speed > 0): IN_A alto e IN_B baixo. Ré
 * (speed < 0): IN_A baixo e IN_B alto. Livre (speed == 0): ambos baixos. A magnitude de
 * speed não é usada.
 *
 * @param in_a  Pino IN do lado A do motor.
 * @param in_b  Pino IN do lado B do motor.
 * @param speed Sinal define o sentido: positivo, negativo ou zero.
 * @param brake true para freio ativo, que tem prioridade sobre speed.
 */
static void side_apply(int in_a, int in_b, int speed, bool brake)
{
    bool a, b;

    if (brake) {            // freio ativo: ambas as entradas em ALTO
        a = true;  b = true;
    } else if (speed > 0) { // frente
        a = true;  b = false;
    } else if (speed < 0) { // re
        a = false; b = true;
    } else {                // livre (coast)
        a = false; b = false;
    }

    gpio_set_level(in_a, a);
    gpio_set_level(in_b, b);
}

/**
 * @brief Aplica um comando completo aos dois motores.
 *
 * @param c Comando com os valores do lado esquerdo (l), do lado direito (r) e o freio.
 */
static void apply(motor_cmd_t c)
{
    side_apply(M_LEFT_IN1,  M_LEFT_IN2,  c.l, c.brake);
    side_apply(M_RIGHT_IN3, M_RIGHT_IN4, c.r, c.brake);
}

// =============================================================================
// Task
// =============================================================================
/**
 * @brief Task FreeRTOS que executa a fila de manobras e aplica o alvo persistente.
 *
 * Laço infinito, a cada TASK_TICK_MS:
 *  - se s_cancel estiver marcado, interrompe o passo atual;
 *  - encerra o passo quando s_step_until é atingido e busca o próximo na fila;
 *  - aplica o passo em execução ou, se não houver, o alvo persistente;
 *  - atualiza s_busy (passo em execução ou itens na fila).
 *
 * @param arg Não utilizado.
 */
static void motors_task(void *arg)
{
    const TickType_t tick = pdMS_TO_TICKS(TASK_TICK_MS);

    motor_cmd_t cur_step;
    bool        running    = false;
    TickType_t  step_until = 0;

    for (;;) {
        TickType_t now = xTaskGetTickCount();

        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_cancel) {          // comando imediato/evade pediu reinicio
            running   = false;
            s_cancel  = false;
        }
        motor_cmd_t target = s_target;
        xSemaphoreGive(s_lock);

        // Encerra o passo atual quando seu tempo expira.
        if (running && now >= step_until) {
            running = false;
        }

        // Pega o proximo passo da fila, se houver.
        if (!running) {
            motor_cmd_t next;
            if (xQueueReceive(s_step_q, &next, 0) == pdTRUE) {
                cur_step   = next;
                running    = true;
                step_until = now + pdMS_TO_TICKS(next.ms);
            }
        }

        // Aplica: passo da manobra, ou o alvo persistente.
        apply(running ? cur_step : target);

        // Atualiza flag de ocupado.
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_busy = running || (uxQueueMessagesWaiting(s_step_q) > 0);
        xSemaphoreGive(s_lock);

        vTaskDelay(tick);
    }
}

// =============================================================================
// Helpers internos
// =============================================================================
/**
 * @brief Define o alvo persistente e cancela a manobra em andamento.
 *
 * Esvazia a fila de manobras e marca s_cancel, para que a task aplique o novo alvo já na
 * próxima iteração.
 *
 * @param l     Valor do lado esquerdo (sinal define o sentido).
 * @param r     Valor do lado direito (sinal define o sentido).
 * @param brake true para freio ativo nos dois motores.
 */
static void set_target(int l, int r, bool brake)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_target = (motor_cmd_t){ .l = l, .r = r, .brake = brake, .ms = 0 };
    s_cancel = true;             // cancela manobra em andamento
    xQueueReset(s_step_q);
    xSemaphoreGive(s_lock);
}

// =============================================================================
// API publica
// =============================================================================
/**
 * @brief Inicializa os motores.
 *
 * Configura os quatro pinos IN como saída em nível baixo (motores parados), cria o mutex
 * e a fila de manobras (8 posições) e inicia a task "motors" (prioridade 6, pilha de 3072).
 * Deve ser chamada antes de qualquer outra função deste módulo.
 *
 * @return ESP_OK em sucesso; ESP_ERR_NO_MEM se o mutex ou a fila não puderem ser criados;
 *         ESP_FAIL se a task não puder ser criada. Falha em gpio_config aborta via
 *         ESP_ERROR_CHECK.
 */
esp_err_t motors_init(void)
{
    // Pinos de direcao como saida, todos em 0 (motores parados).
    uint64_t dir_mask = (1ULL << M_LEFT_IN1)  | (1ULL << M_LEFT_IN2) |
                        (1ULL << M_RIGHT_IN3) | (1ULL << M_RIGHT_IN4);
    gpio_config_t io = {
        .pin_bit_mask = dir_mask,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(M_LEFT_IN1, 0);  gpio_set_level(M_LEFT_IN2, 0);
    gpio_set_level(M_RIGHT_IN3, 0); gpio_set_level(M_RIGHT_IN4, 0);

    // RTOS
    s_lock = xSemaphoreCreateMutex();
    s_step_q = xQueueCreate(8, sizeof(motor_cmd_t));
    if (s_lock == NULL || s_step_q == NULL) {
        ESP_LOGE(TAG, "Falha ao criar primitivos RTOS");
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(motors_task, "motors", 3072, NULL, 6, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Motores L298N iniciados (sem PWM: sentido apenas via IN)");
    return ESP_OK;
}

/**
 * @brief Define o alvo persistente com valores independentes para cada lado.
 *
 * @param left  Valor do lado esquerdo (positivo: frente; negativo: ré; zero: livre).
 * @param right Valor do lado direito (positivo: frente; negativo: ré; zero: livre).
 */
void motors_set(int left, int right)   { set_target(left, right, false); }

/**
 * @brief Move os dois motores para frente.
 *
 * @param speed Valor positivo. Só o sinal é usado pelo hardware, sem controle de velocidade.
 */
void motors_forward(int speed)         { set_target(speed, speed, false); }

/**
 * @brief Move os dois motores para trás.
 *
 * @param speed Valor positivo. Só o sinal é usado pelo hardware, sem controle de velocidade.
 */
void motors_backward(int speed)        { set_target(-speed, -speed, false); }

/**
 * @brief Gira para a esquerda: lado esquerdo para trás e lado direito para frente.
 *
 * @param speed Valor positivo. Só o sinal é usado pelo hardware, sem controle de velocidade.
 */
void motors_turn_left(int speed)       { set_target(-speed, speed, false); }

/**
 * @brief Gira para a direita: lado esquerdo para frente e lado direito para trás.
 *
 * @param speed Valor positivo. Só o sinal é usado pelo hardware, sem controle de velocidade.
 */
void motors_turn_right(int speed)      { set_target(speed, -speed, false); }

/**
 * @brief Para os motores em modo livre (coast).
 */
void motors_stop(void)                 { set_target(0, 0, false); }

/**
 * @brief Para os motores com freio ativo (ambas as entradas de cada ponte em alto).
 */
void motors_brake(void)                { set_target(0, 0, true); }

/**
 * @brief Enfileira um passo de movimento com duração definida.
 *
 * O passo é executado antes do alvo persistente e, ao terminar, o alvo volta a valer.
 * Se a fila estiver cheia (8 passos), o passo é descartado sem aviso.
 *
 * @param left  Valor do lado esquerdo durante o passo.
 * @param right Valor do lado direito durante o passo.
 * @param ms    Duração do passo, em milissegundos.
 */
void motors_drive_for(int left, int right, uint32_t ms)
{
    motor_cmd_t step = { .l = left, .r = right, .brake = false, .ms = ms };
    xSemaphoreTake(s_lock, portMAX_DELAY);
    xQueueSend(s_step_q, &step, 0);
    xSemaphoreGive(s_lock);
}

/**
 * @brief Executa a manobra de evasão: freio, ré e giro para a esquerda.
 *
 * Esvazia a fila e enfileira três passos: freio (200 ms), ré (450 ms, 70 nos dois lados)
 * e giro (500 ms, -80 e 80). Marca s_cancel para reiniciar a execução de imediato.
 */
void motors_evade(void)
{
    motor_cmd_t brake_step  = { .l = 0,   .r = 0,  .brake = true,  .ms = 200 };
    motor_cmd_t back_step   = { .l = -70, .r = -70, .brake = false, .ms = 450 };
    motor_cmd_t rotate_step = { .l = -80, .r = 80,  .brake = false, .ms = 500 };

    xSemaphoreTake(s_lock, portMAX_DELAY);
    xQueueReset(s_step_q);          // descarta manobra anterior
    xQueueSend(s_step_q, &brake_step,  0);
    xQueueSend(s_step_q, &back_step,   0);
    xQueueSend(s_step_q, &rotate_step, 0);
    s_cancel = true;                // reinicia a execucao de passos ja
    xSemaphoreGive(s_lock);
}

/**
 * @brief Informa se há manobra em execução ou passos aguardando na fila.
 *
 * @return true se os motores estão ocupados com uma manobra; false caso contrário.
 */
bool motors_is_busy(void)
{
    bool b;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    b = s_busy;
    xSemaphoreGive(s_lock);
    return b;
}
