/**
 * @file controle.c
 * @brief Controle remoto da viatura: lê um joystick analógico e envia comandos HTTP ao robô via Wi-Fi.
 *
 * O ESP32 se conecta, como estação, à rede Wi-Fi criada pelo robô (WIFI_SSID) e reconecta
 * automaticamente se a conexão cair. Após 4 s de espera, lê os eixos X e Y de um joystick
 * (ADC1, canais 4 e 5, nos GPIOs 32 e 33) a cada 50 ms, converte a posição em um dos comandos
 * fwd, back, left, right ou stop, e envia um comando HTTP ao robô (http://192.168.4.1/cmd)
 * somente quando o comando muda em relação ao anterior.
 */

#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/gpio.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_http_client.h"

#define EIXO_X_CHANNEL ADC_CHANNEL_4 // GPIO 32
#define EIXO_Y_CHANNEL ADC_CHANNEL_5 // GPIO 33
#define BOTAO_PIN 25

#define WIFI_SSID "RoboMaster-S1"
#define WIFI_PASS "12345678"

// --- NOVO: TRATADOR DE EVENTOS (AUTO-RECONNECT) ---
/**
 * @brief Tratador de eventos do Wi-Fi: tenta reconectar quando a estação é desconectada.
 *
 * Reage ao evento WIFI_EVENT_STA_DISCONNECTED, imprime um alerta e chama esp_wifi_connect().
 * Não usa intervalo entre tentativas.
 *
 * @param arg        Argumento registrado com o tratador (não utilizado, NULL).
 * @param event_base Base do evento (WIFI_EVENT para eventos de Wi-Fi).
 * @param event_id   Identificador do evento dentro da base.
 * @param event_data Dados do evento (não utilizados).
 */
static void wifi_event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        printf("\n[ALERTA] Sinal do carrinho perdido. Tentando reconectar...\n");
        esp_wifi_connect();
    }
}

/**
 * @brief Configura e inicia o Wi-Fi em modo estação, conectando à rede do robô.
 *
 * Inicializa a pilha de rede e o laço de eventos padrão, cria a interface de estação,
 * registra wifi_event_handler() para qualquer evento de Wi-Fi, aplica SSID e senha de
 * WIFI_SSID e WIFI_PASS, desliga a economia de energia (WIFI_PS_NONE) e inicia a conexão.
 * Os códigos de retorno das chamadas ESP-IDF não são verificados.
 */
void init_wifi() {
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    // Registra a função que não deixa o Wi-Fi morrer
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    esp_wifi_start();
    
    esp_wifi_set_ps(WIFI_PS_NONE); // Desliga a economia de bateria e trava o sinal no máximo
    
    esp_wifi_connect();
}

/**
 * @brief Envia um comando ao robô por HTTP GET em http://192.168.4.1/cmd?a=<comando>.
 *
 * Cria um cliente HTTP com timeout de 1000 ms, executa a requisição de forma bloqueante e
 * imprime o resultado. O cliente é liberado ao final. O comando é inserido na URL sem
 * codificação, então deve conter apenas caracteres seguros.
 *
 * @param comando Texto do comando, por exemplo "fwd", "back", "left", "right" ou "stop".
 */
void enviar_comando_http(const char* comando) {
    char url[100];
    snprintf(url, sizeof(url), "http://192.168.4.1/cmd?a=%s", comando);
    
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 1000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_err_t err = esp_http_client_perform(client);
    
    if (err == ESP_OK) {
        printf("[OK] Comando '%s' enviado!\n", comando);
    } else {
        printf("[ERRO] Falha na rede ao enviar comando '%s'\n", comando);
    }
    esp_http_client_cleanup(client);
}

/**
 * @brief Ponto de entrada: inicializa NVS, Wi-Fi e ADC, e lê o joystick em laço.
 *
 * Após inicializar a NVS (apagando-a se estiver sem páginas livres ou com versão nova),
 * conecta o Wi-Fi e espera 4 s. Configura o pino BOTAO_PIN como entrada com pull-up, e o
 * ADC1 nos canais X e Y com atenuação de 12 dB. A cada 50 ms lê os dois eixos e decide o
 * comando: Y acima de 3000 é fwd; Y abaixo de 1000 é back; X acima de 3000 é right; X abaixo
 * de 1000 é left; qualquer outra posição é stop. Quando o comando muda em relação ao último
 * enviado, chama enviar_comando_http(). Nunca retorna.
 */
void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    init_wifi();

    printf("\n[SISTEMA] Aguardando 4 segundos para o Wi-Fi estabilizar...\n");
    vTaskDelay(pdMS_TO_TICKS(4000));
    printf("[SISTEMA] Iniciando leitura dos motores!\n\n");

    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = (1ULL << BOTAO_PIN),
        .pull_down_en = 0,
        .pull_up_en = 1
    };
    gpio_config(&io_conf);

    adc_oneshot_unit_handle_t adc1_handle;
    adc_oneshot_unit_init_cfg_t init_config = { .unit_id = ADC_UNIT_1 };
    adc_oneshot_new_unit(&init_config, &adc1_handle);

    adc_oneshot_chan_cfg_t chan_config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12, 
    };
    adc_oneshot_config_channel(adc1_handle, EIXO_X_CHANNEL, &chan_config);
    adc_oneshot_config_channel(adc1_handle, EIXO_Y_CHANNEL, &chan_config);

    int valor_x = 0;
    int valor_y = 0;
    bool controle_ativo = true; 
    
    const char* comando_atual = "stop"; 
    const char* comando_anterior = "stop";

    while (1) {
        adc_oneshot_read(adc1_handle, EIXO_X_CHANNEL, &valor_x);
        adc_oneshot_read(adc1_handle, EIXO_Y_CHANNEL, &valor_y);

        if (controle_ativo) {
            if (valor_y > 3000) comando_atual = "fwd";
            else if (valor_y < 1000) comando_atual = "back";
            else if (valor_x > 3000) comando_atual = "right"; 
            else if (valor_x < 1000) comando_atual = "left";  
            else comando_atual = "stop";

            if (strcmp(comando_atual, comando_anterior) != 0) {
                printf("\n--- MUDANÇA DE DIREÇÃO DETECTADA ---\n");
                printf("Valores RAW -> X: %d | Y: %d\n", valor_x, valor_y);
                enviar_comando_http(comando_atual);
                
                comando_anterior = comando_atual; 
            }
        }

        vTaskDelay(pdMS_TO_TICKS(50)); 
    }
}
