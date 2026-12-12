/**
 * @file rgb_led.c
 * @brief Controle de um LED RGB por PWM (LEDC) no ESP-IDF, com modos de animação.
 *
 * Usa três canais LEDC (vermelho, verde e azul) no grupo de alta velocidade, timer 0,
 * resolução de 8 bits e frequência de 5 kHz. Uma task FreeRTOS, a cerca de 50 Hz, lê uma
 * fila de modos e produz a animação correspondente: modos persistentes (desligado, ocioso,
 * giroflex) e modos transitórios por tempo (dano e tiro), que retornam ao modo persistente
 * ao terminar. O brilho global é aplicado a todos os canais, e a lógica é invertida se
 * RGB_LED_COMMON_ANODE estiver definido.
 */

#include "rgb_led.h"

#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"

static const char *TAG = "rgb_led";

// =============================================================================
// LEDC: 3 canais (R, G, B) no grupo HIGH_SPEED, timer 0.
// (Os LEDs em paralelo compartilham essas 3 linhas.)
// =============================================================================
#define LEDC_MODE        LEDC_HIGH_SPEED_MODE
#define LEDC_TIMER       LEDC_TIMER_0
#define LEDC_FREQ_HZ     5000
#define LEDC_RESOLUTION  LEDC_TIMER_8_BIT   // 0..255
#define LEDC_DUTY_MAX    255

#define CH_R  LEDC_CHANNEL_0
#define CH_G  LEDC_CHANNEL_1
#define CH_B  LEDC_CHANNEL_2

// =============================================================================
// Cores pre-definidas
// =============================================================================
const rgb_color_t RGB_OFF     = {0,   0,   0};
const rgb_color_t RGB_RED     = {255, 0,   0};
const rgb_color_t RGB_GREEN   = {0,   255, 0};
const rgb_color_t RGB_BLUE    = {0,   0,   255};
const rgb_color_t RGB_YELLOW  = {255, 255, 0};
const rgb_color_t RGB_CYAN    = {0,   255, 255};
const rgb_color_t RGB_MAGENTA = {255, 0,   255};
const rgb_color_t RGB_WHITE   = {255, 255, 255};
const rgb_color_t RGB_ORANGE  = {255, 90,  0};

// =============================================================================
// Estado interno
// =============================================================================
static uint8_t       s_brightness = 255;
static QueueHandle_t s_mode_queue = NULL;

// =============================================================================
// Escrita de baixo nivel (aplica brilho e tipo de LED)
// =============================================================================
/**
 * @brief Converte um valor de cor (0 a 255) em duty de PWM, aplicando o brilho global.
 *
 * O resultado é value * brilho / 255. Se RGB_LED_COMMON_ANODE estiver definido, o duty é
 * invertido (LEDC_DUTY_MAX - valor), porque o LED acende com nível baixo.
 *
 * @param value Componente de cor, de 0 a 255.
 * @return Duty de PWM, de 0 a LEDC_DUTY_MAX.
 */
static inline uint32_t apply_duty(uint8_t value)
{
    uint32_t v = ((uint32_t)value * s_brightness) / 255;
#ifdef RGB_LED_COMMON_ANODE
    v = LEDC_DUTY_MAX - v;   // anodo comum: logica invertida
#endif
    return v;
}

/**
 * @brief Define e aplica o duty de um canal LEDC.
 *
 * @param ch    Canal LEDC (CH_R, CH_G ou CH_B).
 * @param value Componente de cor, de 0 a 255, antes do brilho.
 */
static void write_ch(ledc_channel_t ch, uint8_t value)
{
    ledc_set_duty(LEDC_MODE, ch, apply_duty(value));
    ledc_update_duty(LEDC_MODE, ch);
}

/**
 * @brief Aplica uma cor ao LED RGB, com o brilho global.
 *
 * @param color Cor a exibir, com componentes vermelho, verde e azul de 0 a 255.
 */
void rgb_led_set(rgb_color_t color)
{
    write_ch(CH_R, color.r);
    write_ch(CH_G, color.g);
    write_ch(CH_B, color.b);
}

/**
 * @brief Apaga o LED RGB.
 */
void rgb_led_clear(void)            { rgb_led_set(RGB_OFF); }

/**
 * @brief Define o brilho global, aplicado a todas as cores a partir da próxima escrita.
 *
 * @param b Brilho de 0 (apagado) a 255 (máximo).
 */
void rgb_led_set_brightness(uint8_t b) { s_brightness = b; }

// =============================================================================
// Animacao
// =============================================================================
/**
 * @brief Gera uma onda triangular de 0 a 255 e de volta a 0, por período.
 *
 * Sobe linearmente na primeira metade do período e desce na segunda.
 *
 * @param phase  Contador de passos (tick da animação).
 * @param period Número de passos de um ciclo completo.
 * @return Valor de 0 a 255.
 */
static uint8_t triangle(uint32_t phase, uint32_t period)
{
    uint32_t half = period / 2;
    uint32_t p    = phase % period;
    uint32_t v    = (p < half) ? p : (period - p);
    return (uint8_t)((v * 255) / half);
}

/**
 * @brief Task FreeRTOS que processa a fila de modos e produz a animação a cada 20 ms.
 *
 * Ao receber um modo, DAMAGE (1500 ms) e SHOOT (250 ms) viram o modo ativo por tempo
 * determinado; os demais viram o modo persistente e cancelam qualquer transitório. Quando
 * o transitório expira, volta o modo persistente. Cada modo gera a cor do quadro atual:
 *  - OFF: apagado;
 *  - IDLE: verde em respiração, com período de 2 s;
 *  - POLICE: alterna azul e vermelho a cada 200 ms;
 *  - DAMAGE: pisca vermelho a cada 100 ms;
 *  - SHOOT: flash branco nos primeiros 100 ms, depois azul.
 *
 * @param arg Não utilizado.
 */
static void rgb_led_task(void *arg)
{
    const TickType_t tick = pdMS_TO_TICKS(20);  // ~50 Hz

    led_mode_t persistent = LED_MODE_IDLE;
    led_mode_t active      = LED_MODE_IDLE;
    uint32_t   phase       = 0;
    TickType_t transient_until = 0;

    for (;;) {
        led_mode_t incoming;
        while (xQueueReceive(s_mode_queue, &incoming, 0) == pdTRUE) {
            if (incoming == LED_MODE_DAMAGE || incoming == LED_MODE_SHOOT) {
                active = incoming;
                phase  = 0;
                uint32_t dur_ms = (incoming == LED_MODE_DAMAGE) ? 1500 : 250;
                transient_until = xTaskGetTickCount() + pdMS_TO_TICKS(dur_ms);
            } else {
                persistent      = incoming;
                active          = incoming;
                phase           = 0;
                transient_until = 0;
            }
        }

        if (transient_until != 0 && xTaskGetTickCount() >= transient_until) {
            transient_until = 0;
            active          = persistent;
            phase           = 0;
        }

        switch (active) {
        case LED_MODE_OFF:
            rgb_led_set(RGB_OFF);
            break;

        case LED_MODE_IDLE: {
            uint8_t level = triangle(phase, 100);   // verde "respirando" ~2 s
            rgb_color_t c = {.r = 0, .g = level, .b = 0};
            rgb_led_set(c);
            break;
        }

        case LED_MODE_POLICE: {
            // Giroflex: alterna vermelho/azul a cada ~200 ms (em unissono).
            bool blue = ((phase / 10) % 2) == 0;
            rgb_led_set(blue ? RGB_BLUE : RGB_RED);
            break;
        }

        case LED_MODE_DAMAGE: {
            bool on = ((phase / 5) % 2) == 0;        // pisca vermelho ~100 ms
            rgb_led_set(on ? RGB_RED : RGB_OFF);
            break;
        }

        case LED_MODE_SHOOT:
            rgb_led_set(phase < 5 ? RGB_WHITE : RGB_BLUE);  // flash curto
            break;
        }

        phase++;
        vTaskDelay(tick);
    }
}

// =============================================================================
// Inicializacao
// =============================================================================
/**
 * @brief Inicializa o PWM, o LED RGB e a task de animação.
 *
 * Configura o timer LEDC 0 (5 kHz, 8 bits, clock automático) e os três canais nos pinos
 * RGB_GPIO_R, RGB_GPIO_G e RGB_GPIO_B, com duty zero. Apaga o LED, cria a fila de modos
 * (8 posições) e inicia a task "rgb_led" (prioridade 4, pilha de 3072). Deve ser chamada
 * antes das outras funções deste módulo que dependem da fila.
 *
 * @return ESP_OK em sucesso; ESP_ERR_NO_MEM se a fila não puder ser criada; ESP_FAIL se a
 *         task não puder ser criada. Falhas de ledc_timer_config e ledc_channel_config
 *         abortam via ESP_ERROR_CHECK.
 */
esp_err_t rgb_led_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode      = LEDC_MODE,
        .timer_num       = LEDC_TIMER,
        .duty_resolution = LEDC_RESOLUTION,
        .freq_hz         = LEDC_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    const int gpios[3]          = {RGB_GPIO_R, RGB_GPIO_G, RGB_GPIO_B};
    const ledc_channel_t chs[3] = {CH_R, CH_G, CH_B};
    for (int i = 0; i < 3; i++) {
        ledc_channel_config_t ccfg = {
            .gpio_num   = gpios[i],
            .speed_mode = LEDC_MODE,
            .channel    = chs[i],
            .timer_sel  = LEDC_TIMER,
            .duty       = 0,
            .hpoint     = 0,
        };
        ESP_ERROR_CHECK(ledc_channel_config(&ccfg));
    }

    rgb_led_clear();

    s_mode_queue = xQueueCreate(8, sizeof(led_mode_t));
    if (s_mode_queue == NULL) {
        ESP_LOGE(TAG, "Falha ao criar fila de modos");
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(rgb_led_task, "rgb_led", 3072, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "RGB (paralelo) iniciado: R=%d G=%d B=%d",
             RGB_GPIO_R, RGB_GPIO_G, RGB_GPIO_B);
    return ESP_OK;
}

/**
 * @brief Envia um modo de animação para a task do LED.
 *
 * Não faz nada se rgb_led_init() ainda não tiver criado a fila. Se a fila estiver cheia
 * (8 posições), o modo é descartado sem aviso.
 *
 * @param mode Modo a aplicar: persistente (OFF, IDLE, POLICE) ou transitório (DAMAGE, SHOOT).
 */
void rgb_led_set_mode(led_mode_t mode)
{
    if (s_mode_queue != NULL) {
        xQueueSend(s_mode_queue, &mode, 0);
    }
}
