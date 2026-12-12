#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Rede Wi-Fi (modo SoftAP: o robo cria a propria rede).
// Conecte o celular nesta rede e abra http://192.168.4.1
// Senha precisa ter >= 8 caracteres (WPA2); deixe "" para rede aberta.
// -----------------------------------------------------------------------------
#define WEB_WIFI_SSID "RoboMaster-S1"
#define WEB_WIFI_PASS "12345678"

// Comandos enviados pela interface web.
typedef enum {
    WEB_CMD_FORWARD = 0,
    WEB_CMD_BACKWARD,
    WEB_CMD_LEFT,
    WEB_CMD_RIGHT,
    WEB_CMD_STOP,
    WEB_CMD_SHOOT,       // atirar (laser)
    WEB_CMD_HORN,        // buzina (buzzer ativo)
    WEB_CMD_DEBUG_ON,    // liga modo debug: carrinho indestrutivel
    WEB_CMD_DEBUG_OFF,   // desliga modo debug
    WEB_CMD_AUTO_ON,     // liga rota automatica (anda em quadrado)
    WEB_CMD_AUTO_OFF,    // desliga rota automatica
} web_cmd_t;

// Telemetria mostrada no dashboard.
typedef struct {
    float       distance_cm;   // distancia do ultrassom (<0 = sem leitura)
    uint32_t    collisions;    // total de colisoes
    bool        alive;         // false = "destruido"
    bool        debug_on;      // modo debug (indestrutivel) ligado
    bool        auto_on;       // rota automatica (quadrado) ligada
    const char *mode;          // rotulo de estado (ex.: "LIVRE", "EVADINDO")
} web_telemetry_t;

// Callback chamado a cada comando recebido da web (no contexto do servidor).
typedef void (*web_cmd_cb_t)(web_cmd_t cmd);

// Inicializa NVS, Wi-Fi (SoftAP) e o servidor HTTP. Chamar uma vez.
esp_err_t web_init(void);

// Registra o callback que roteia os comandos para os modulos (motors, laser...).
void web_set_command_callback(web_cmd_cb_t cb);

// Atualiza a telemetria exibida no dashboard. Chame periodicamente.
void web_update_telemetry(const web_telemetry_t *t);

#ifdef __cplusplus
}
#endif
