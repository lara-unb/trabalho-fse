#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Buzzer ATIVO (buzina): oscilador interno -> apenas liga/desliga (GPIO digital).
// -----------------------------------------------------------------------------
#define BUZZER_ACTIVE_GPIO  15   // buzzer ativo (buzina)

// Inicializa o GPIO do buzzer ativo e cria a task. Chamar uma vez.
esp_err_t buzzer_init(void);

// --- Buzzer ATIVO (buzina) ---------------------------------------------------
// Buzina por "duration_ms" (nao bloqueante).
void buzzer_horn(uint32_t duration_ms);
// Segura/solta a buzina continuamente (ex.: enquanto botao pressionado).
void buzzer_horn_set(bool on);

// Silencia a buzina.
void buzzer_stop(void);

#ifdef __cplusplus
}
#endif
