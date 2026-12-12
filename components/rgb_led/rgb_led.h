#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Versao PARALELA: os 3 LEDs RGB compartilham as mesmas linhas R, G e B
// (R com R, G com G, B com B), usando apenas 3 canais de PWM. Os 3 LEDs sempre
// exibem a MESMA cor. Isso libera 6 GPIOs para o driver de motores (L298N).
//
// Pinos default (ver pinout consolidado). Ajuste conforme a montagem.
// -----------------------------------------------------------------------------
#define RGB_GPIO_R 25
#define RGB_GPIO_G 33
#define RGB_GPIO_B 32

// Tipo de LED: mantenha apenas UMA linha descomentada.
#define RGB_LED_COMMON_CATHODE
//#define RGB_LED_COMMON_ANODE

// Cor RGB de 8 bits por canal (0..255).
typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} rgb_color_t;

// Cores pre-definidas.
extern const rgb_color_t RGB_OFF;
extern const rgb_color_t RGB_RED;
extern const rgb_color_t RGB_GREEN;
extern const rgb_color_t RGB_BLUE;
extern const rgb_color_t RGB_YELLOW;
extern const rgb_color_t RGB_CYAN;
extern const rgb_color_t RGB_MAGENTA;
extern const rgb_color_t RGB_WHITE;
extern const rgb_color_t RGB_ORANGE;

// Modos de animacao. OFF/IDLE/POLICE sao persistentes (modos de fundo);
// DAMAGE e SHOOT sao transientes (tocam e voltam ao modo de fundo anterior).
typedef enum {
    LED_MODE_OFF = 0,   // apagado
    LED_MODE_IDLE,      // robo livre: verde "respirando"
    LED_MODE_POLICE,    // giroflex: pisca vermelho/azul em unissono
    LED_MODE_DAMAGE,    // dano: pisca vermelho (transiente)
    LED_MODE_SHOOT,     // disparo: flash branco/azul (transiente)
} led_mode_t;

// Inicializa o LEDC (3 canais) e cria a task de animacao. Chamar uma vez.
esp_err_t rgb_led_init(void);

// Define a cor imediatamente (depuracao / uso manual).
void rgb_led_set(rgb_color_t color);
void rgb_led_clear(void);

// Brilho global 0..255 (escala aplicada a todas as cores).
void rgb_led_set_brightness(uint8_t brightness);

// Controle por modo (thread-safe, via fila).
void rgb_led_set_mode(led_mode_t mode);

#ifdef __cplusplus
}
#endif
