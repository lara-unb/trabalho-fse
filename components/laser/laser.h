#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// GPIO do emissor de laser. Ajuste conforme sua montagem.
// Default: GPIO 2 (pino liberado apos remover o enable dos motores; e um pino
// de strapping, entao mantenha-o em nivel baixo durante a gravacao).
// -----------------------------------------------------------------------------
#define LASER_GPIO 2

// Callback opcional, chamado no INICIO de cada disparo pulsado. Util para
// acionar o buzzer passivo (som do tiro) e o efeito LED_MODE_SHOOT em conjunto.
// Executa no contexto da task do laser -> mantenha curto e nao-bloqueante.
typedef void (*laser_fire_cb_t)(void);

// Inicializa o GPIO e cria a task de controle. Chamar uma vez no app_main.
esp_err_t laser_init(void);

// --- Modo continuo (varredura sempre ligada, conforme o item 5 do README) ----
// Enquanto ligado, o feixe permanece aceso e os disparos pulsados sao ignorados.
void laser_set_continuous(bool enable);

// --- Disparo pulsado (acionado pela interface web / evento de "atirar") -------
// Nao bloqueante: liga o laser por "pulse_ms" e desliga sozinho.
// Retorna true se o disparo foi aceito; false se estava em cooldown, ja
// disparando, ou em modo continuo.
bool laser_fire(void);

// Estado atual do feixe (ligado/desligado).
bool laser_is_on(void);

// Configura a duracao do pulso e o tempo de cooldown entre disparos (em ms).
// Defaults: pulso = 150 ms, cooldown = 800 ms.
void laser_config(uint32_t pulse_ms, uint32_t cooldown_ms);

// Registra (ou remove, passando NULL) o callback de inicio de disparo.
void laser_set_on_fire_callback(laser_fire_cb_t cb);

#ifdef __cplusplus
}
#endif
