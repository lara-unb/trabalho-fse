/**
 * @file web.c
 * @brief Servidor web e ponto de acesso Wi-Fi da viatura no ESP-IDF, com dashboard e API de comandos.
 *
 * Cria um ponto de acesso Wi-Fi (SoftAP) com SSID e senha de WEB_WIFI_SSID e WEB_WIFI_PASS
 * (WPA2 se a senha tiver 8 caracteres ou mais, aberto caso contrário) e um servidor HTTP com
 * três rotas: "/" entrega o dashboard HTML, "/cmd?a=<comando>" recebe comandos e repassa ao
 * callback registrado, e "/status" devolve a telemetria em JSON. O dashboard mostra a
 * distância, as batidas, o estado, a câmera (CAM_STREAM_URL) e os controles de movimento,
 * disparo, buzina, debug e rota automática. O estado de telemetria é protegido por mutex.
 */

#include "web.h"
#define CAM_STREAM_URL "http://192.168.4.50:81/stream"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "web";

// =============================================================================
// Pagina (dashboard). HTML/CSS/JS usam apenas aspas simples para nao colidir
// com a string C (aspas duplas).
// =============================================================================
static const char PAGE[] =
    "<!DOCTYPE html><html lang='pt'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1,user-scalable=no'>"
    "<title>Viatura ESP32</title><style>"
    "*{box-sizing:border-box}"
    "body{margin:0;font-family:'Segoe UI',system-ui,Arial,sans-serif;color:#e6e9ef;text-align:center;min-height:100vh;"
    "background:radial-gradient(circle at 50% -10%,#1b2942,#0a0e17 60%);-webkit-user-select:none;user-select:none}"
    "header{padding:16px 12px;font-size:15px;font-weight:700;letter-spacing:2px;"
    "background:linear-gradient(90deg,#1f3864,#2c5aa0);box-shadow:0 2px 14px rgba(0,0,0,.45)}"
    "header small{display:block;font-weight:400;font-size:10px;opacity:.65;letter-spacing:3px;margin-top:3px}"
    ".wrap{max-width:420px;margin:0 auto;padding:14px}"
    ".card{background:rgba(255,255,255,.05);border:1px solid rgba(255,255,255,.08);border-radius:18px;"
    "padding:14px;margin:12px 0;backdrop-filter:blur(6px);box-shadow:0 6px 20px rgba(0,0,0,.25)}"
    ".stat{display:flex;justify-content:space-around}"
    ".stat>div{flex:1}"
    ".stat .l{font-size:11px;color:#8a93a8;letter-spacing:1px}"
    ".stat b{display:block;font-size:26px;font-weight:700;color:#7fd1ff;margin-top:3px}"
    ".pill{display:inline-block;margin-top:6px;padding:5px 14px;border-radius:20px;background:#22aa77;color:#04210f;font-weight:700;font-size:13px;transition:background .3s}"
    ".bar{height:8px;border-radius:6px;background:rgba(255,255,255,.08);margin:14px 4px 2px;overflow:hidden}"
    ".bar i{display:block;height:100%;width:0;border-radius:6px;background:#2ecc71;transition:width .25s,background .25s}"
    ".pad{display:grid;grid-template-columns:repeat(3,1fr);gap:12px;max-width:270px;margin:2px auto}"
    ".pad button{aspect-ratio:1;font-size:24px;color:#e6e9ef;border:0;border-radius:18px;touch-action:none;"
    "background:linear-gradient(145deg,#2b3550,#212a40);box-shadow:0 4px 10px rgba(0,0,0,.3);transition:transform .08s,background .15s}"
    ".pad button:active{transform:scale(.94);background:#3a4a6b}"
    ".pad .stop{background:linear-gradient(145deg,#4a5570,#333c56)}"
    ".sp{visibility:hidden}"
    ".act{display:flex;gap:10px;margin-top:14px}"
    ".act button{flex:1;font-size:14px;font-weight:700;letter-spacing:.5px;color:#fff;border:0;border-radius:14px;"
    "padding:16px 0;box-shadow:0 4px 10px rgba(0,0,0,.3);touch-action:none;transition:transform .08s,filter .15s}"
    ".act button:active{transform:scale(.96)}"
    ".fire{background:linear-gradient(145deg,#e74c3c,#b03225)}"
    ".horn{background:linear-gradient(145deg,#f39c12,#d17d0a);color:#1a1207}"
    ".row{display:flex;align-items:center;justify-content:space-between;padding:10px 4px}"
    ".row+.row{border-top:1px solid rgba(255,255,255,.06)}"
    ".row .t{font-size:14px;font-weight:600;text-align:left}"
    ".row .t small{display:block;font-size:10px;color:#8a93a8;font-weight:400;letter-spacing:.5px}"
    ".sw{width:52px;height:30px;border-radius:16px;background:#39425c;position:relative;cursor:pointer;flex:none;transition:background .25s}"
    ".sw i{position:absolute;top:3px;left:3px;width:24px;height:24px;border-radius:50%;background:#e6e9ef;box-shadow:0 2px 4px rgba(0,0,0,.4);transition:left .25s}"
    ".sw.on{background:#2ecc71}.sw.on i{left:25px}"
    ".sw.dbg.on{background:#f1c40f}"
    "</style></head><body>"
    "<header>VIATURA ESP32<small>ROBOMASTER S1</small></header>"
    "<div class='wrap'>"
    "<div class='card'>"
    "<div class='stat'>"
    "<div><span class='l'>DIST (cm)</span><b id='d'>--</b></div>"
    "<div><span class='l'>BATIDAS</span><b id='c' style='color:#ff8b7f'>0</b></div>"
    "<div><span class='l'>STATUS</span><br><span id='s' class='pill'>--</span></div>"
    "</div>"
    "<div class='bar'><i id='bar'></i></div>"
    "</div>"
    "<div class='card'>"
    "<img id='cam' src='" CAM_STREAM_URL "' style='width:100%;border-radius:14px;display:block;background:#000'"
    " onerror=\"this.style.opacity=0.3\" onload=\"this.style.opacity=1\">"
    "</div>"
    "<div class='card'>"
    "<div class='pad'>"
    "<span class='sp'></span><button data-d='fwd'>&#9650;</button><span class='sp'></span>"
    "<button data-d='left'>&#9664;</button><button class='stop' data-d='stop'>&#9632;</button><button data-d='right'>&#9654;</button>"
    "<span class='sp'></span><button data-d='back'>&#9660;</button><span class='sp'></span>"
    "</div>"
    "<div class='act'>"
    "<button class='fire' id='fire'>&#128293; ATIRAR</button>"
    "<button class='horn' id='horn'>&#128266; BUZINA</button>"
    "</div>"
    "</div>"
    "<div class='card'>"
    "<div class='row'><span class='t'>Modo Debug<small>INDESTRUTIVEL</small></span><div class='sw dbg' id='dbg'><i></i></div></div>"
    "<div class='row'><span class='t'>Rota Automatica<small>QUADRADO 0,5 M</small></span><div class='sw' id='aut'><i></i></div></div>"
    "</div>"
    "</div>"
    "<script>"
    "function cmd(a){fetch('/cmd?a='+a).catch(function(){})}"
    "document.querySelectorAll('.pad button').forEach(function(b){"
    "var d=b.getAttribute('data-d');"
    "if(d==='stop'){b.onclick=function(){cmd('stop')};return}"
    "b.addEventListener('pointerdown',function(e){e.preventDefault();cmd(d)});"
    "b.addEventListener('pointerup',function(){cmd('stop')});"
    "b.addEventListener('pointerleave',function(){cmd('stop')});});"
    "document.getElementById('fire').onclick=function(){cmd('shoot')};"
    "document.getElementById('horn').onclick=function(){cmd('horn')};"
    "var db=false,dbg=document.getElementById('dbg');"
    "dbg.onclick=function(){db=!db;cmd(db?'debug_on':'debug_off');dbg.classList.toggle('on',db)};"
    "var au=false,aut=document.getElementById('aut');"
    "aut.onclick=function(){au=!au;cmd(au?'auto_on':'auto_off');aut.classList.toggle('on',au)};"
    "setInterval(function(){fetch('/status').then(function(r){return r.json()}).then(function(j){"
    "var de=document.getElementById('d'),bar=document.getElementById('bar');"
    "if(j.dist<0){de.textContent='--';de.style.color='#7fd1ff';bar.style.width='0';}"
    "else{de.textContent=j.dist;"
    "var col=j.dist<=20?'#e74c3c':(j.dist<=50?'#f1c40f':'#2ecc71');"
    "de.style.color=col;var p=100-j.dist;if(p<0)p=0;if(p>100)p=100;"
    "bar.style.width=p+'%';bar.style.background=col;}"
    "document.getElementById('c').textContent=j.col;"
    "var s=document.getElementById('s');s.textContent=j.mode;s.style.background=j.alive?'#22aa77':'#c0392b';"
    "db=j.debug;dbg.classList.toggle('on',db);"
    "au=j.auto;aut.classList.toggle('on',au);"
    "}).catch(function(){})},300);"
    "</script></body></html>";

// =============================================================================
// Estado
// =============================================================================
static SemaphoreHandle_t s_lock = NULL;
static web_cmd_cb_t s_cb = NULL;

static struct
{
    float dist;
    uint32_t col;
    bool alive;
    bool debug;
    bool autor;
    char mode[16];
} s_tele = {-1.0f, 0, true, false, false, "LIVRE"};

// =============================================================================
// Handlers HTTP
// =============================================================================
/**
 * @brief Handler de "/": envia o dashboard HTML.
 *
 * @param req Requisição HTTP recebida.
 * @return ESP_OK se a resposta foi enviada; erro do httpd em caso de falha.
 */
static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, PAGE, HTTPD_RESP_USE_STRLEN);
}

/**
 * @brief Handler de "/cmd": traduz o parâmetro "a" em um web_cmd_t e chama o callback.
 *
 * Aceita fwd, back, left, right, stop, shoot, horn, debug_on, debug_off, auto_on e
 * auto_off. Se o parâmetro estiver ausente ou for desconhecido, responde "bad" e não chama
 * o callback. Caso contrário, chama o callback registrado (fora do mutex) e responde "ok".
 * A resposta sempre tem Cache-Control: no-store.
 *
 * @param req Requisição HTTP com a query string (por exemplo, ?a=fwd).
 * @return ESP_OK após enviar a resposta.
 */
static esp_err_t cmd_handler(httpd_req_t *req)
{
    char query[40], val[16];
    web_cmd_t c = WEB_CMD_STOP;
    bool ok = false;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "a", val, sizeof(val)) == ESP_OK)
    {
        ok = true;
        if (!strcmp(val, "fwd"))
            c = WEB_CMD_FORWARD;
        else if (!strcmp(val, "back"))
            c = WEB_CMD_BACKWARD;
        else if (!strcmp(val, "left"))
            c = WEB_CMD_LEFT;
        else if (!strcmp(val, "right"))
            c = WEB_CMD_RIGHT;
        else if (!strcmp(val, "stop"))
            c = WEB_CMD_STOP;
        else if (!strcmp(val, "shoot"))
            c = WEB_CMD_SHOOT;
        else if (!strcmp(val, "horn"))
            c = WEB_CMD_HORN;
        else if (!strcmp(val, "debug_on"))
            c = WEB_CMD_DEBUG_ON;
        else if (!strcmp(val, "debug_off"))
            c = WEB_CMD_DEBUG_OFF;
        else if (!strcmp(val, "auto_on"))
            c = WEB_CMD_AUTO_ON;
        else if (!strcmp(val, "auto_off"))
            c = WEB_CMD_AUTO_OFF;
        else
            ok = false;
    }

    if (ok)
    {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        web_cmd_cb_t cb = s_cb;
        xSemaphoreGive(s_lock);
        if (cb)
            cb(c);
    }

    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, ok ? "ok" : "bad");
    return ESP_OK;
}

/**
 * @brief Handler de "/status": devolve a telemetria atual em JSON.
 *
 * Copia a telemetria sob o mutex e monta o JSON com as chaves dist, col, alive, debug, auto
 * e mode. A distância sai sem casas decimais; -1 indica sem leitura.
 *
 * @param req Requisição HTTP recebida.
 * @return ESP_OK após enviar a resposta em application/json.
 */
static esp_err_t status_handler(httpd_req_t *req)
{
    char buf[192];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    float dist = s_tele.dist;
    uint32_t col = s_tele.col;
    bool alive = s_tele.alive;
    bool debug = s_tele.debug;
    bool autor = s_tele.autor;
    char mode[16];
    strcpy(mode, s_tele.mode);
    xSemaphoreGive(s_lock);

    snprintf(buf, sizeof(buf),
             "{\"dist\":%.0f,\"col\":%lu,\"alive\":%s,\"debug\":%s,\"auto\":%s,\"mode\":\"%s\"}",
             dist, (unsigned long)col, alive ? "true" : "false",
             debug ? "true" : "false", autor ? "true" : "false", mode);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, buf);
}

/**
 * @brief Inicia o servidor HTTP e registra as rotas "/", "/cmd" e "/status".
 *
 * Usa a configuração padrão com lru_purge_enable ligado, para liberar conexões antigas
 * quando o limite de sockets é atingido.
 *
 * @return Handle do servidor, ou NULL se o httpd não puder ser iniciado.
 */
static httpd_handle_t start_webserver(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK)
    {
        ESP_LOGE(TAG, "Falha ao iniciar httpd");
        return NULL;
    }
    httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = root_handler};
    httpd_uri_t cmd = {.uri = "/cmd", .method = HTTP_GET, .handler = cmd_handler};
    httpd_uri_t status = {.uri = "/status", .method = HTTP_GET, .handler = status_handler};
    httpd_register_uri_handler(server, &root);
    httpd_register_uri_handler(server, &cmd);
    httpd_register_uri_handler(server, &status);
    return server;
}

// =============================================================================
// Wi-Fi SoftAP
// =============================================================================
/**
 * @brief Configura e inicia o ponto de acesso Wi-Fi (SoftAP).
 *
 * Cria a interface AP padrão, inicializa o Wi-Fi e aplica SSID WEB_WIFI_SSID no canal 1,
 * com até 4 conexões. Usa WPA2-PSK se WEB_WIFI_PASS tiver 8 caracteres ou mais; caso
 * contrário, a rede fica aberta. Qualquer falha aborta via ESP_ERROR_CHECK.
 */
static void wifi_init_softap(void)
{
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wc = {0};
    strncpy((char *)wc.ap.ssid, WEB_WIFI_SSID, sizeof(wc.ap.ssid));
    wc.ap.ssid_len = strlen(WEB_WIFI_SSID);
    strncpy((char *)wc.ap.password, WEB_WIFI_PASS, sizeof(wc.ap.password));
    wc.ap.channel = 1;
    wc.ap.max_connection = 4;
    wc.ap.authmode = (strlen(WEB_WIFI_PASS) >= 8) ? WIFI_AUTH_WPA2_PSK
                                                  : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
}

// =============================================================================
// API publica
// =============================================================================
/**
 * @brief Inicializa NVS, rede, o ponto de acesso Wi-Fi e o servidor web.
 *
 * Inicializa a NVS (apagando-a se estiver sem páginas livres ou com versão nova), a pilha
 * de rede e o laço de eventos padrão, cria o mutex, inicia o SoftAP e o servidor HTTP.
 * Deve ser chamada antes das outras funções deste módulo.
 *
 * @return ESP_OK em sucesso; ESP_ERR_NO_MEM se o mutex não puder ser criado; ESP_FAIL se o
 *         servidor HTTP não puder ser iniciado. Falhas de NVS, rede e Wi-Fi abortam via
 *         ESP_ERROR_CHECK.
 */
esp_err_t web_init(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL)
        return ESP_ERR_NO_MEM;

    wifi_init_softap();

    if (start_webserver() == NULL)
    {
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Wi-Fi AP '%s' no ar. Acesse http://192.168.4.1", WEB_WIFI_SSID);
    return ESP_OK;
}

/**
 * @brief Registra a função chamada a cada comando recebido em "/cmd".
 *
 * O callback roda na task do servidor HTTP. Passe NULL para removê-lo.
 *
 * @param cb Função do tipo web_cmd_cb_t, que recebe o comando, ou NULL.
 */
void web_set_command_callback(web_cmd_cb_t cb)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cb = cb;
    xSemaphoreGive(s_lock);
}

/**
 * @brief Atualiza a telemetria exibida em "/status" e no dashboard.
 *
 * Copia os campos de t para o estado protegido por mutex. O texto de mode é truncado para
 * caber em 15 caracteres mais o terminador. Se t for NULL, não faz nada.
 *
 * @param t Telemetria a publicar.
 */
void web_update_telemetry(const web_telemetry_t *t)
{
    if (!t)
        return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_tele.dist = t->distance_cm;
    s_tele.col = t->collisions;
    s_tele.alive = t->alive;
    s_tele.debug = t->debug_on;
    s_tele.autor = t->auto_on;
    strncpy(s_tele.mode, t->mode ? t->mode : "", sizeof(s_tele.mode) - 1);
    s_tele.mode[sizeof(s_tele.mode) - 1] = 0;
    xSemaphoreGive(s_lock);
}
