#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Mapeamento L298N -> ESP32 (direcao diferencial, 2 canais).
// Chassi 4WD: os 2 motores da esquerda ligam em paralelo no canal A (OUT1/OUT2)
// e os 2 da direita no canal B (OUT3/OUT4).
//
//   IN1 / IN2 : sentido do lado ESQUERDO
//   IN3 / IN4 : sentido do lado DIREITO
//
// Sem controle de velocidade: os enables ENA/ENB do L298N ficam fixos em ALTO
// (jumper para VCC). Os motores giram sempre em velocidade cheia; so o sentido
// e controlado, pelos pinos IN.
//
// ATENCAO: evite pinos de strapping aqui: um nivel errado no boot poderia girar
// os motores. Os pinos IN sao colocados em 0 no init, deixando os motores
// parados apos a inicializacao.
// -----------------------------------------------------------------------------
#define M_LEFT_IN1   5    // lado esquerdo, sentido A
#define M_LEFT_IN2   18   // lado esquerdo, sentido B
#define M_RIGHT_IN3  19   // lado direito, sentido A
#define M_RIGHT_IN4  21   // lado direito, sentido B

// Inicializa GPIOs de direcao e cria a task. Chamar uma vez.
esp_err_t motors_init(void);

// --- Controle imediato -------------------------------------------------------
// O sinal da velocidade define o sentido (>0 frente, <0 re, 0 livre/coast).
// O modulo e ignorado (sem PWM). Qualquer comando imediato cancela uma manobra
// temporizada em andamento.
void motors_set(int left, int right);
void motors_forward(int speed);
void motors_backward(int speed);
void motors_turn_left(int speed);    // gira no proprio eixo p/ a esquerda
void motors_turn_right(int speed);   // gira no proprio eixo p/ a direita
void motors_stop(void);              // livre (coast)
void motors_brake(void);             // freio ativo

// --- Manobras temporizadas (nao bloqueantes) --------------------------------
// Executa (left,right) por "ms" e depois retorna ao ultimo comando imediato.
void motors_drive_for(int left, int right, uint32_t ms);

// Sequencia padrao de evasao apos colisao: freia, da re e gira. Ao terminar,
// volta sozinha ao ultimo comando imediato (ex.: seguir em frente).
void motors_evade(void);

// true enquanto uma manobra temporizada esta em execucao.
bool motors_is_busy(void);

#ifdef __cplusplus
}
#endif
