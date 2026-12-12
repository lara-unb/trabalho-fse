/**
 * @file main.c
 * @brief Integração dos módulos da viatura ESP32 (inspirada no RoboMaster S1) e ponto de entrada do firmware.
 *
 * Inicializa motores, LED RGB, buzzer, laser, ultrassom, sensor de choque, OLED e servidor
 * web, e conecta os callbacks entre eles. O estado de jogo (vida, acertos, modo debug, rota
 * automática e tempos de cada evento) fica em uma estrutura protegida por mutex. A função
 * app_main() roda um laço a cada 100 ms que revive o robô, aplica a rota automática, escolhe
 * o rótulo de estado e a expressão do OLED, atualiza o status e publica a telemetria da web.
 */

// =============================================================================
// Viatura ESP32 (inspirada no RoboMaster S1) - integracao de todos os modulos.
//
// Fluxo geral:
//   - Navegacao autonoma: anda para frente; ultrassom e sensor de choque
//     disparam a evasao (freia, da re, gira) e o robo volta a andar sozinho.
//   - Batalha: o laser atira. O sistema de dano (on_hit -> MAX_HITS ->
//     "destruido" -> revive) continua pronto, mas sem fonte de acerto ligada
//     (o LDR foi removido); basta chamar on_hit() de uma nova fonte.
//   - Web: dashboard para controle manual (sobrepoe a navegacao por alguns
//     segundos), atirar, buzinar, e visualizar a telemetria.
//   - OLED mostra uma boca vertical (feliz ao atirar, triste ao levar dano,
//     neutra "|" no resto) + status compacto no canto; LEDs fazem
//     giroflex/dano; buzina.
// =============================================================================

#include "rgb_led.h"
#include "laser.h"
#include "ultrassonic.h"
#include "buzzer.h"
#include "motors.h"
#include "shock.h"
#include "oled.h"
#include "web.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

#include <stdio.h> // snprintf

static const char *TAG = "main";

// -----------------------------------------------------------------------------
// Parametros de jogo / comportamento
// -----------------------------------------------------------------------------
#define DRIVE_SPEED 70         // velocidade da navegacao autonoma (%)
#define MANUAL_TIMEOUT_MS 2000 // tempo que um comando web "segura" o controle
#define EVADE_GUARD_MS 1300    // duracao protegida da manobra de evasao
#define MAX_HITS 5             // acertos de laser ate ser "destruido"
#define REVIVE_MS 5000         // tempo "destruido" antes de reviver
#define HIT_FACE_MS 1500       // quanto tempo mostra boca triste (dano)
#define COLL_FACE_MS 1200      // quanto tempo mostra status de "colidiu"
#define SHOOT_SHOW_MS 400      // quanto tempo mostra boca feliz (atirando)

// --- Rota automatica: percorre um quadrado de ~0,5 m de lado ----------------
// Sem encoders: distancia e giro sao por TEMPO e precisam ser calibrados no
// robo real. Meça no chão e ajuste estes valores:
//   AUTO_SIDE_MS = tempo andando reto para percorrer ~0,5 m (lado do quadrado)
//   AUTO_TURN_MS = tempo girando no eixo para virar ~90 graus
#define AUTO_SPEED 70     // velocidade da rota automatica (%)
#define AUTO_SIDE_MS 1500 // tempo por lado (~0,5 m) -- CALIBRAR
#define AUTO_TURN_MS 550  // tempo para girar ~90 graus -- CALIBRAR

// -----------------------------------------------------------------------------
// Estado compartilhado (protegido por g_lock)
// -----------------------------------------------------------------------------
static SemaphoreHandle_t g_lock;

static struct
{
    bool alive;
    int hits;
    bool invincible;           // modo debug: nunca e destruido
    bool auto_route;           // rota automatica (anda em quadrado)
    TickType_t manual_until;   // ate quando o controle manual (web) vale
    TickType_t evade_until;    // ate quando a evasao esta protegida
    TickType_t dead_until;     // quando reviver
    TickType_t last_hit;       // ultimo acerto de laser (0 = nunca)
    TickType_t last_collision; // ultima colisao (0 = nunca)
    TickType_t last_shot;      // ultimo disparo do laser (0 = nunca)
} g;

#define LOCK() xSemaphoreTake(g_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(g_lock)

// =============================================================================
// Callbacks dos modulos (executam nas tasks de cada periferico)
// =============================================================================

// Inicio de cada disparo do laser -> flash do LED.
/**
 * @brief Callback de início de disparo do laser: aciona o flash de tiro no LED RGB.
 *
 * Executado na task do módulo laser, logo após o feixe ser ligado.
 */
static void on_laser_fire(void)
{
    rgb_led_set_mode(LED_MODE_SHOOT);
}

// Obstaculo detectado pelo ultrassom -> emite um bipe de aviso.
/**
 * @brief Callback de obstáculo do ultrassom: registra a colisão e emite um bipe de aviso.
 *
 * Se o robô estiver vivo, grava o instante em last_collision e aciona a buzina por 300 ms.
 * Não aplica dano nem freia: a evasão não é disparada aqui.
 *
 * @param cm Distância filtrada, em centímetros, no momento da detecção. Não é usada.
 */
static void on_obstacle(float cm)
{
    TickType_t now = xTaskGetTickCount();
    bool alive;

    LOCK();
    alive = g.alive;
    if (alive)
    {
        g.last_collision = now;
    }
    UNLOCK();

    if (alive)
    {
        // Apita por 300ms como aviso de proximidade (sensor de obstaculo na frente)
        buzzer_horn(300);
    }
}

// Aplica dano (usado tanto por colisao fisica quanto por uma futura fonte de
// acerto de laser). Ao chegar em MAX_HITS, "destroi" o robo. Tambem marca
// last_hit, que e o que faz a boca do OLED ficar triste.
/**
 * @brief Aplica um acerto ao robô: conta o dano, marca o instante e pode destruí-lo.
 *
 * Se o robô estiver vivo e fora do modo debug, incrementa hits e grava last_hit. Ao atingir
 * MAX_HITS, marca o robô como destruído, define dead_until = agora + REVIVE_MS e para os
 * motores. No modo debug, não há dano: só dispara o flash de tiro. Fora do debug, dispara
 * o flash de dano no LED.
 */
static void apply_damage(void)
{
    TickType_t now = xTaskGetTickCount();
    bool died = false;
    bool invincible;

    LOCK();
    invincible = g.invincible;
    if (g.alive && !invincible)
    {
        g.hits++;
        g.last_hit = now;
        if (g.hits >= MAX_HITS)
        {
            g.alive = false;
            g.dead_until = now + pdMS_TO_TICKS(REVIVE_MS);
            died = true;
        }
    }
    UNLOCK();

    // Modo debug: registra o acerto so como efeito, sem causar dano.
    if (invincible)
    {
        rgb_led_set_mode(LED_MODE_SHOOT);
        return;
    }

    rgb_led_set_mode(LED_MODE_DAMAGE);
    if (died)
    {
        motors_stop();
        ESP_LOGW(TAG, "DESTRUIDO!");
    }
}

// Colisao detectada pelo sensor de choque -> tira vida, flash de dano e apito longo.
/**
 * @brief Callback do sensor de choque: registra a colisão, buzina por 1 s e aplica dano.
 *
 * Se o robô estiver vivo, grava last_collision, aciona a buzina por 1000 ms e chama
 * apply_damage().
 *
 * @param sensor Índice do sensor que detectou o choque. Não é usado.
 */
static void on_shock(int sensor)
{
    TickType_t now = xTaskGetTickCount();
    bool alive;

    LOCK();
    alive = g.alive;
    if (alive)
    {
        g.last_collision = now;
    }
    UNLOCK();

    if (alive)
    {
        buzzer_horn(1000); // Apita por 1 segundo inteiro
        apply_damage();    // colisao fisica tira vida e deixa a boca triste
    }
}

// Acerto do oponente -> dano; ao chegar em MAX_HITS, "destruido".
// Pronto para uso, mas sem fonte ligada (o LDR foi removido): chame on_hit()
// de uma nova fonte de acerto quando quiser reativar a batalha.
// (unused): evita warning enquanto nao ha chamador.
/**
 * @brief Acerto vindo de uma fonte de laser do oponente. Hoje não tem chamador.
 *
 * Só repassa a apply_damage(). Fica pronto para ser ligado a uma nova fonte de acerto.
 */
static void __attribute__((unused)) on_hit(void)
{
    apply_damage();
}

// Comando vindo da interface web (executa na task do servidor HTTP).
/**
 * @brief Trata um comando recebido da interface web (executado na task do servidor HTTP).
 *
 * Comandos de movimento (frente, ré, esquerda, direita e parar) são ignorados se o robô
 * estiver destruído ou na rota automática. Caso contrário, renovam manual_until por
 * MANUAL_TIMEOUT_MS e acionam os motores. Os demais comandos:
 *  - WEB_CMD_SHOOT: dispara o laser se estiver vivo e grava last_shot;
 *  - WEB_CMD_HORN: buzina por 400 ms;
 *  - WEB_CMD_DEBUG_ON / DEBUG_OFF: liga e desliga a invencibilidade (ligar revive e zera os
 *    acertos);
 *  - WEB_CMD_AUTO_ON / AUTO_OFF: liga e desliga a rota automática (desligar para os motores).
 *
 * @param c Comando recebido da interface web.
 */
static void on_web_cmd(web_cmd_t c)
{
    TickType_t now = xTaskGetTickCount();
    bool alive, auto_route;
    LOCK();
    alive = g.alive;
    auto_route = g.auto_route;
    UNLOCK();

    // Movimentos so valem se vivo e fora da rota automatica; "seguram" o
    // controle manual por alguns segundos.
    switch (c)
    {
    case WEB_CMD_FORWARD:
    case WEB_CMD_BACKWARD:
    case WEB_CMD_LEFT:
    case WEB_CMD_RIGHT:
    case WEB_CMD_STOP:
        if (!alive || auto_route)
            return;
        LOCK();
        g.manual_until = now + pdMS_TO_TICKS(MANUAL_TIMEOUT_MS);
        UNLOCK();
        break;
    default:
        break;
    }

    switch (c)
    {
    case WEB_CMD_FORWARD:
        motors_forward(DRIVE_SPEED);
        break;
    case WEB_CMD_BACKWARD:
        motors_backward(DRIVE_SPEED);
        break;
    case WEB_CMD_LEFT:
        motors_turn_left(DRIVE_SPEED);
        break;
    case WEB_CMD_RIGHT:
        motors_turn_right(DRIVE_SPEED);
        break;
    case WEB_CMD_STOP:
        motors_stop();
        break;
    case WEB_CMD_SHOOT:
        // O laser so acende aqui: dispara um pulso e registra o instante
        // para o status mostrar boca feliz por um curto intervalo.
        if (alive && laser_fire())
        {
            LOCK();
            g.last_shot = now;
            UNLOCK();
        }
        break;
    case WEB_CMD_HORN:
        buzzer_horn(400);
        break;
    case WEB_CMD_DEBUG_ON:
        // Liga a invencibilidade e revive na hora se estiver destruido.
        LOCK();
        g.invincible = true;
        g.alive = true;
        g.hits = 0;
        UNLOCK();
        ESP_LOGW(TAG, "Modo debug LIGADO: indestrutivel.");
        break;
    case WEB_CMD_DEBUG_OFF:
        LOCK();
        g.invincible = false;
        UNLOCK();
        ESP_LOGI(TAG, "Modo debug DESLIGADO.");
        break;
    case WEB_CMD_AUTO_ON:
        LOCK();
        g.auto_route = true;
        UNLOCK();
        ESP_LOGI(TAG, "Rota automatica LIGADA (quadrado).");
        break;
    case WEB_CMD_AUTO_OFF:
        LOCK();
        g.auto_route = false;
        UNLOCK();
        motors_stop();
        ESP_LOGI(TAG, "Rota automatica DESLIGADA.");
        break;
    }
}

// =============================================================================
// Inicializacao
// =============================================================================
/**
 * @brief Inicializa todos os módulos e conecta os callbacks entre eles.
 *
 * Ordem: motores, LED RGB, buzzer, laser, ultrassom, sensor de choque, OLED e servidor web.
 * Qualquer falha aborta via ESP_ERROR_CHECK. Depois registra os callbacks de disparo do
 * laser, obstáculo, choque e comando web, e fixa o limiar do ultrassom em 20 cm.
 */
static void init_all(void)
{
    ESP_ERROR_CHECK(motors_init());
    ESP_ERROR_CHECK(rgb_led_init());
    ESP_ERROR_CHECK(buzzer_init());
    ESP_ERROR_CHECK(laser_init());
    ESP_ERROR_CHECK(ultrasonic_init());
    ESP_ERROR_CHECK(shock_init());
    ESP_ERROR_CHECK(oled_init());
    ESP_ERROR_CHECK(web_init());

    // Conecta os callbacks entre os modulos.
    laser_set_on_fire_callback(on_laser_fire);
    ultrasonic_set_obstacle_callback(on_obstacle);
    ultrasonic_set_threshold(20.0f); // obstaculo a <= 20 cm
    shock_set_callback(on_shock);
    web_set_command_callback(on_web_cmd);
}

// =============================================================================
// app_main = task supervisora (decisoes de alto nivel + telemetria)
// =============================================================================
/**
 * @brief Ponto de entrada do firmware: cria o mutex, inicializa os módulos e roda o laço principal.
 *
 * A cada 100 ms, sob o mutex, copia o estado de jogo e então:
 *  - revive o robô quando now >= dead_until (zera acertos);
 *  - para os motores se o robô estiver destruído;
 *  - na rota automática, enfileira o próximo trecho (lado reto ou giro de 90°) quando os
 *    motores estão livres; ao sair da rota, para os motores;
 *  - atualiza o LED de fundo (giroflex se vivo, apagado se não);
 *  - escolhe o rótulo de estado (DESTRUIDO, DANO, ATIRANDO, EVITANDO, ROTA AUTO, DEBUG,
 *    MANUAL ou LIVRE) e a expressão do OLED (triste, feliz ou neutra);
 *  - monta as quatro linhas de status (distância, vida, colisões e siglas A/D/M) e as envia
 *    ao OLED;
 *  - publica a telemetria no servidor web.
 *
 * Nunca retorna.
 */
void app_main(void)
{
    g_lock = xSemaphoreCreateMutex();
    g.alive = true;

    init_all();
    ESP_LOGI(TAG, "Sistema pronto. Rede Wi-Fi: " WEB_WIFI_SSID);

    led_mode_t last_base = (led_mode_t)-1;

    bool last_auto = false; // rota automatica no ciclo anterior
    int auto_step = 0;      // passo do quadrado: par=lado, impar=giro 90

    for (;;)
    {
        TickType_t now = xTaskGetTickCount();

        bool alive, invincible, auto_route;
        int hits;
        TickType_t manual_until, dead_until, last_hit, last_collision, last_shot;
        LOCK();
        alive = g.alive;
        invincible = g.invincible;
        auto_route = g.auto_route;
        hits = g.hits;
        manual_until = g.manual_until;
        dead_until = g.dead_until;
        last_hit = g.last_hit;
        last_collision = g.last_collision;
        last_shot = g.last_shot;
        UNLOCK();

        // Reviver apos o tempo de "destruido".
        if (!alive && now >= dead_until)
        {
            LOCK();
            g.alive = true;
            g.hits = 0;
            UNLOCK();
            alive = true;
            ESP_LOGI(TAG, "Reativado.");
        }

        // --- Navegacao: somente manual (via web). Sem andar sozinho. ---
        if (!alive)
        {
            motors_stop(); // destruido: parado
        }

        // --- Rota automatica: quadrado de ~0,5 m de lado, em loop. ---
        // A cada passo livre enfileira o proximo trecho: lado (reto) ou giro
        // de 90 graus. 4 lados + 4 giros = 1 volta; repete enquanto ligada.
        if (auto_route && alive)
        {
            if (!last_auto)
            {
                auto_step = 0;
            } // (re)iniciou a rota
            if (!motors_is_busy())
            {
                if ((auto_step % 2) == 0)
                {
                    motors_drive_for(AUTO_SPEED, AUTO_SPEED, AUTO_SIDE_MS); // lado
                }
                else
                {
                    motors_drive_for(AUTO_SPEED, -AUTO_SPEED, AUTO_TURN_MS); // giro dir
                }
                auto_step = (auto_step + 1) % 8;
            }
        }
        else if (last_auto)
        {
            motors_stop(); // saiu da rota: para
        }
        last_auto = auto_route;

        // --- LED de fundo (giroflex enquanto vivo) ---
        led_mode_t base = alive ? LED_MODE_POLICE : LED_MODE_OFF;
        if (base != last_base)
        {
            rgb_led_set_mode(base);
            last_base = base;
        }

        // --- Rotulo de estado (usado na telemetria web) ---
        bool shooting = last_shot && (now - last_shot) < pdMS_TO_TICKS(SHOOT_SHOW_MS);
        bool hurting = last_hit && (now - last_hit) < pdMS_TO_TICKS(HIT_FACE_MS);

        const char *label;
        if (!alive)
        {
            label = "DESTRUIDO";
        }
        else if (hurting)
        {
            label = "DANO";
        }
        else if (shooting)
        {
            label = "ATIRANDO";
        }
        else if (last_collision && (now - last_collision) < pdMS_TO_TICKS(COLL_FACE_MS))
        {
            label = "EVITANDO";
        }
        else if (auto_route)
        {
            label = "ROTA AUTO";
        }
        else if (invincible)
        {
            label = "DEBUG";
        }
        else if (now < manual_until)
        {
            label = "MANUAL";
        }
        else
        {
            label = "LIVRE";
        }

        // --- Boca do OLED: feliz ao atirar, triste ao levar dano, neutra "|" no resto ---
        oled_face_t mouth;
        if (hurting)
            mouth = FACE_SAD;
        else if (shooting)
            mouth = FACE_HAPPY;
        else
            mouth = FACE_NEUTRAL;

        // --- Status compacto no canto do OLED (4 linhas curtas) ---
        float dist = ultrasonic_get_distance_cm();
        uint32_t collisions = shock_count();
        int life = MAX_HITS - hits;
        if (life < 0)
            life = 0;

        char l1[16], l2[16], l3[16], l4[16];
        if (dist < 0)
            snprintf(l1, sizeof(l1), "D:--");
        else
            snprintf(l1, sizeof(l1), "D:%d", (int)(dist + 0.5f));
        snprintf(l2, sizeof(l2), "V:%d/%d", life, MAX_HITS);
        snprintf(l3, sizeof(l3), "C:%lu", (unsigned long)collisions);
        snprintf(l4, sizeof(l4), "%s%s%s",
                 auto_route ? "A" : "",
                 invincible ? "D" : "",
                 (now < manual_until) ? "M" : "");

        oled_show_status(mouth, l1, l2, l3, l4);

        // --- Telemetria para o dashboard (mantem o rotulo completo) ---
        web_telemetry_t t = {
            .distance_cm = dist,
            .collisions = collisions,
            .alive = alive,
            .debug_on = invincible,
            .auto_on = auto_route,
            .mode = label,
        };
        web_update_telemetry(&t);

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
