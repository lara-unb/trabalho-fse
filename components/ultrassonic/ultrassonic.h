#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Pinos do HC-SR04. Ajuste conforme sua montagem.
//   TRIG: saida (pulso de disparo)
//   ECHO: entrada (largura do pulso = tempo de voo do som)
//
// ATENCAO (hardware): o HC-SR04 e alimentado com 5V e seu pino ECHO entrega
// 5V, que NAO sao tolerados pela GPIO do ESP32. Use um divisor de tensao no
// ECHO (ex.: 1k em serie + 2k para o GND => ~3,3V) OU use a versao 3,3V
// (HC-SR04P / RCWL-1601), que pode ligar direto.
//
// ATENCAO (TRIG): use um pino com saida. Os GPIOs 34-39 sao SOMENTE entrada e
// nao podem servir de TRIG (gpio_config falha). Por isso o TRIG usa o 23; o
// ECHO, que e entrada, pode ficar no 34 (input-only).
// -----------------------------------------------------------------------------
#define ULTRASONIC_TRIG_GPIO 23
#define ULTRASONIC_ECHO_GPIO 34

// Distancia invalida / sem leitura.
#define ULTRASONIC_NO_READING (-1.0f)

// Callback opcional: chamado UMA vez na transicao "livre -> obstaculo"
// (quando a distancia cai abaixo do limiar). Recebe a distancia medida.
// Executa na task do sensor -> mantenha curto e nao-bloqueante.
typedef void (*ultrasonic_obstacle_cb_t)(float distance_cm);

// Inicializa GPIOs, interrupcao do ECHO e cria a task de medicao.
esp_err_t ultrasonic_init(void);

// Ultima distancia valida em cm (ja filtrada). ULTRASONIC_NO_READING se ainda
// nao houver leitura valida (fora de faixa / sem eco).
float ultrasonic_get_distance_cm(void);

// true se o ultimo valor filtrado esta dentro do limiar de obstaculo.
bool ultrasonic_obstacle_detected(void);

// Limiar de deteccao de obstaculo (cm). Default: 20 cm.
void ultrasonic_set_threshold(float cm);

// Periodo entre medicoes (ms). Default e minimo recomendado: 60 ms
// (abaixo disso o eco de uma medicao pode interferir na proxima).
void ultrasonic_set_period(uint32_t ms);

// Registra (ou remove, com NULL) o callback de obstaculo.
void ultrasonic_set_obstacle_callback(ultrasonic_obstacle_cb_t cb);

#ifdef __cplusplus
}
#endif
