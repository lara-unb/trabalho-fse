#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Sensores de choque/impacto (ex.: SW-420). Suporta um ou mais sensores nas
// extremidades do chassi.
//
// Pino atual: GPIO 4 (tem pull interno, o que ajuda com SHOCK_ACTIVE_LOW).
// Alternativa: os GPIOs SO-DE-ENTRADA 34-39, mas eles NAO possuem pull interno
// -> nesse caso o modulo do sensor precisa de saida push-pull / pull-up proprio
// (a maioria dos SW-420 tem), ou um resistor de pull externo.
//
// Para adicionar sensores: aumente SHOCK_SENSOR_COUNT e a lista de GPIOs.
// -----------------------------------------------------------------------------
#define SHOCK_SENSOR_COUNT 1
#define SHOCK_SENSOR_GPIOS { 4 }   // ex. 2 sensores: { 34, 39 }

// Polaridade do sinal no impacto:
//   1 = sinal vai a BAIXO no impacto (idle ALTO)  -> interrupcao de descida
//   0 = sinal vai a ALTO  no impacto (idle BAIXO) -> interrupcao de subida
#define SHOCK_ACTIVE_LOW 1

// Janela de debounce padrao (ms): ignora novos disparos dentro desse intervalo.
#define SHOCK_DEBOUNCE_MS 200

// Callback chamado a cada colisao valida (ja com debounce). Recebe o indice do
// sensor (0..SHOCK_SENSOR_COUNT-1). Executa na task -> pode chamar motors_evade,
// rgb_led, buzzer, etc.
typedef void (*shock_cb_t)(int sensor_index);

// Inicializa GPIOs, interrupcoes e a task de tratamento. Chamar uma vez.
esp_err_t shock_init(void);

// Registra (ou remove, com NULL) o callback de colisao.
void shock_set_callback(shock_cb_t cb);

// Ajusta a janela de debounce em tempo de execucao (ms).
void shock_set_debounce(uint32_t ms);

// Flag "latched": true se houve colisao desde o ultimo shock_clear().
bool shock_triggered(void);
void shock_clear(void);

// Total de colisoes validas contadas.
uint32_t shock_count(void);

#ifdef __cplusplus
}
#endif
