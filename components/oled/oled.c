/**
 * @file oled.c
 * @brief Driver de display OLED SSD1306 de 128x64 pixels por I2C no ESP-IDF, com tela de status e rosto.
 *
 * Desenha em um framebuffer de 1024 bytes (páginas de 8 linhas de pixels) e envia ao display
 * somente quando o conteúdo muda, comparando com uma cópia do último quadro enviado. Uma task
 * FreeRTOS atualiza o display a cada 50 ms, usando o estado compartilhado protegido por mutex:
 * um rosto (feliz, triste ou neutro) à direita e até quatro linhas de texto à esquerda.
 */

#include "oled.h"

#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <string.h>
#include <stdlib.h> // abs

static const char *TAG = "oled";

#define W 128
#define H 64
#define PAGES (H / 8)
#define FB_SIZE (W * PAGES) // 1024 bytes

// =============================================================================
// I2C / SSD1306
// =============================================================================
static i2c_master_dev_handle_t s_dev = NULL;

/**
 * @brief Envia uma sequência de comandos ao SSD1306.
 *
 * Prefixa os comandos com o byte de controle 0x00 (stream de comandos) e transmite tudo em
 * uma única operação I2C, com timeout de 100 ms. O resultado de i2c_master_transmit não é
 * verificado.
 *
 * @param cmds Vetor com os bytes de comando.
 * @param n    Quantidade de bytes em cmds. Deve caber no buffer local de 40 bytes, sem o
 *             byte de controle.
 */
static void ssd_cmds(const uint8_t *cmds, size_t n)
{
    uint8_t buf[40];
    buf[0] = 0x00; // control: stream de comandos
    memcpy(&buf[1], cmds, n);
    i2c_master_transmit(s_dev, buf, n + 1, 100);
}

// =============================================================================
// Framebuffer + primitivas de desenho
// =============================================================================
static uint8_t s_fb[FB_SIZE];     // quadro sendo desenhado
static uint8_t s_shadow[FB_SIZE]; // ultimo quadro enviado (para flush so no diff)

/**
 * @brief Apaga o framebuffer, deixando todos os pixels desligados.
 */
static void fb_clear(void) { memset(s_fb, 0, FB_SIZE); }

/**
 * @brief Liga um pixel no framebuffer.
 *
 * Coordenadas fora da área de 128x64 são ignoradas. O byte é calculado como
 * (y / 8) * W + x, com o bit (y mod 8) ligado.
 *
 * @param x Coluna, de 0 a 127.
 * @param y Linha, de 0 a 63.
 */
static inline void px(int x, int y)
{
    if (x < 0 || x >= W || y < 0 || y >= H)
        return;
    s_fb[(y >> 3) * W + x] |= (1 << (y & 7));
}

/**
 * @brief Desenha uma linha entre dois pontos com o algoritmo de Bresenham.
 *
 * @param x0 Coluna inicial.
 * @param y0 Linha inicial.
 * @param x1 Coluna final.
 * @param y1 Linha final.
 */
static void line(int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;)
    {
        px(x0, y0);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy)
        {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx)
        {
            err += dx;
            y0 += sy;
        }
    }
}

// Boca vertical: eixo percorre Y, a curva "abre" em X.
// dir = +1 abre pra direita (feliz), -1 abre pra esquerda (triste)
/**
 * @brief Desenha a boca curva do rosto, com a abertura voltada para um dos lados.
 *
 * Cada linha da curva é uma parábola de amplitude amp: no centro (yc) a boca está na
 * posição xb + dir * amp, e nas pontas, em xb. A espessura é de 2 pixels.
 *
 * @param xb    Coluna de referência (as pontas da curva).
 * @param yc    Linha central da boca.
 * @param halfh Metade da altura da boca, em pixels.
 * @param amp   Profundidade da curva, em pixels.
 * @param dir   +1 abre para a direita (feliz); -1 abre para a esquerda (triste).
 */
static void mouth_curve_v(int xb, int yc, int halfh, int amp, int dir)
{
    for (int dy = -halfh; dy <= halfh; dy++)
    {
        int off = amp * (halfh * halfh - dy * dy) / (halfh * halfh);
        int x = xb + dir * off;
        px(x, yc + dy);
        px(x + 1, yc + dy); // 2 px de espessura
    }
}

// Boca neutra: barra reta na vertical " | "
/**
 * @brief Desenha a boca neutra: uma barra vertical de 2 pixels de espessura.
 *
 * @param xb    Coluna da barra.
 * @param yc    Linha central da barra.
 * @param halfh Metade da altura da barra, em pixels.
 */
static void mouth_bar_v(int xb, int yc, int halfh)
{
    line(xb, yc - halfh, xb, yc + halfh);
    line(xb + 1, yc - halfh, xb + 1, yc + halfh);
}

// =============================================================================
// Fonte 5x7 (column-major, bit0 = topo). Subconjunto: 0-9, A-Z, simbolos.
// =============================================================================
static const uint8_t FONT_DIGITS[10][5] = {
    {0x3E, 0x51, 0x49, 0x45, 0x3E},
    {0x00, 0x42, 0x7F, 0x40, 0x00},
    {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4B, 0x31},
    {0x18, 0x14, 0x12, 0x7F, 0x10},
    {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3C, 0x4A, 0x49, 0x49, 0x30},
    {0x01, 0x71, 0x09, 0x05, 0x03},
    {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1E},
};
static const uint8_t FONT_ALPHA[26][5] = {
    {0x7E, 0x11, 0x11, 0x11, 0x7E},
    {0x7F, 0x49, 0x49, 0x49, 0x36},
    {0x3E, 0x41, 0x41, 0x41, 0x22},
    {0x7F, 0x41, 0x41, 0x22, 0x1C},
    {0x7F, 0x49, 0x49, 0x49, 0x41},
    {0x7F, 0x09, 0x09, 0x09, 0x01},
    {0x3E, 0x41, 0x49, 0x49, 0x7A},
    {0x7F, 0x08, 0x08, 0x08, 0x7F},
    {0x00, 0x41, 0x7F, 0x41, 0x00},
    {0x20, 0x40, 0x41, 0x3F, 0x01},
    {0x7F, 0x08, 0x14, 0x22, 0x41},
    {0x7F, 0x40, 0x40, 0x40, 0x40},
    {0x7F, 0x02, 0x0C, 0x02, 0x7F},
    {0x7F, 0x04, 0x08, 0x10, 0x7F},
    {0x3E, 0x41, 0x41, 0x41, 0x3E},
    {0x7F, 0x09, 0x09, 0x09, 0x06},
    {0x3E, 0x41, 0x51, 0x21, 0x5E},
    {0x7F, 0x09, 0x19, 0x29, 0x46},
    {0x46, 0x49, 0x49, 0x49, 0x31},
    {0x01, 0x01, 0x7F, 0x01, 0x01},
    {0x3F, 0x40, 0x40, 0x40, 0x3F},
    {0x1F, 0x20, 0x40, 0x20, 0x1F},
    {0x3F, 0x40, 0x38, 0x40, 0x3F},
    {0x63, 0x14, 0x08, 0x14, 0x63},
    {0x07, 0x08, 0x70, 0x08, 0x07},
    {0x61, 0x51, 0x49, 0x45, 0x43},
};

/**
 * @brief Obtém as 5 colunas de pixels do caractere na fonte 5x7.
 *
 * Converte minúsculas para maiúsculas. Dígitos, letras A a Z e os símbolos `:`, `-`, `.`,
 * `/`, `%` e `!` têm glifo próprio. Qualquer outro caractere vira espaço (5 colunas em
 * zero).
 *
 * @param c   Caractere a converter.
 * @param out Vetor de 5 bytes que recebe as colunas do glifo.
 */
static void glyph(char c, uint8_t out[5])
{
    if (c >= 'a' && c <= 'z')
        c -= 32; // maiusculas
    if (c >= '0' && c <= '9')
    {
        memcpy(out, FONT_DIGITS[c - '0'], 5);
        return;
    }
    if (c >= 'A' && c <= 'Z')
    {
        memcpy(out, FONT_ALPHA[c - 'A'], 5);
        return;
    }
    static const uint8_t COLON[5] = {0x00, 0x36, 0x36, 0x00, 0x00};
    static const uint8_t DASH[5] = {0x08, 0x08, 0x08, 0x08, 0x08};
    static const uint8_t DOT[5] = {0x00, 0x60, 0x60, 0x00, 0x00};
    static const uint8_t SLASH[5] = {0x20, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t PCT[5] = {0x23, 0x13, 0x08, 0x64, 0x62};
    static const uint8_t EXCL[5] = {0x00, 0x00, 0x5F, 0x00, 0x00};
    switch (c)
    {
    case ':':
        memcpy(out, COLON, 5);
        return;
    case '-':
        memcpy(out, DASH, 5);
        return;
    case '.':
        memcpy(out, DOT, 5);
        return;
    case '/':
        memcpy(out, SLASH, 5);
        return;
    case '%':
        memcpy(out, PCT, 5);
        return;
    case '!':
        memcpy(out, EXCL, 5);
        return;
    default:
        memset(out, 0, 5);
        return; // espaco / desconhecido
    }
}

// max_x: limite direito (exclusivo) ate onde o texto pode desenhar --
// usado para o texto nao invadir a area da boca.
/**
 * @brief Escreve uma string em uma página do framebuffer, com um espaço de 1 coluna entre
 * caracteres.
 *
 * Cada caractere ocupa 6 colunas (5 do glifo e 1 de espaço). Os caracteres são gravados
 * sobre o conteúdo existente da página e param antes de ultrapassar max_x. O texto restante
 * é cortado sem aviso.
 *
 * @param x    Coluna inicial.
 * @param page Página (linha de texto) de 0 a 7.
 * @param s    String terminada em zero. Se for NULL, nada é desenhado.
 * @param max_x Limite direito exclusivo, em colunas.
 */
static void draw_text(int x, int page, const char *s, int max_x)
{
    if (!s)
        return;
    while (*s && x + 5 <= max_x)
    {
        uint8_t g[5];
        glyph(*s++, g);
        for (int i = 0; i < 5; i++)
            s_fb[page * W + x + i] = g[i];
        x += 6;
    }
}

// =============================================================================
// Layout da tela principal: boca vertical grande a direita, texto compacto
// no canto superior esquerdo.
// =============================================================================
#define MOUTH_X 100
#define MOUTH_Y 32
#define MOUTH_HALFH 22
#define MOUTH_AMP 12
#define INFO_MAXX (MOUTH_X - MOUTH_AMP - 6) // area do texto termina antes da boca

/**
 * @brief Monta o quadro principal: rosto à direita e até quatro linhas de texto à esquerda.
 *
 * Apaga o framebuffer, desenha a boca de acordo com mouth (curva voltada para a direita,
 * curva voltada para a esquerda ou barra neutra) e escreve as linhas nas páginas de 0 a 3,
 * limitadas por INFO_MAXX.
 *
 * @param mouth Expressão do rosto (FACE_HAPPY, FACE_SAD ou outra, que vira a barra neutra).
 * @param lines Quatro linhas de até 21 caracteres cada.
 */
static void render_main(oled_face_t mouth, const char lines[4][22])
{
    fb_clear();

    switch (mouth)
    {
    case FACE_HAPPY:
        mouth_curve_v(MOUTH_X, MOUTH_Y, MOUTH_HALFH, MOUTH_AMP, +1); // abre p/ direita
        break;
    case FACE_SAD:
        mouth_curve_v(MOUTH_X, MOUTH_Y, MOUTH_HALFH, MOUTH_AMP, -1); // abre p/ esquerda
        break;
    default:
        mouth_bar_v(MOUTH_X, MOUTH_Y, MOUTH_HALFH); // "|" neutro
        break;
    }

    for (int i = 0; i < 4; i++)
        draw_text(0, i, lines[i], INFO_MAXX);
}

// =============================================================================
// Estado da tela (protegido por s_lock)
// =============================================================================
typedef enum
{
    SCREEN_MAIN,
    SCREEN_BLANK
} screen_t;

static SemaphoreHandle_t s_lock = NULL;
static screen_t s_screen = SCREEN_MAIN;
static oled_face_t s_mouth = FACE_NEUTRAL;
static char s_lines[4][22];

// =============================================================================
// Flush: envia o framebuffer so quando muda.
// =============================================================================
/**
 * @brief Envia o framebuffer ao display, somente se ele difere do último quadro enviado.
 *
 * Compara s_fb com s_shadow. Se forem diferentes, define a janela de endereço (colunas
 * 0 a 127, páginas 0 a 7) e transmite os 1024 bytes de dados com o byte de controle 0x40.
 * Depois copia s_fb para s_shadow. Os resultados de transmissão não são verificados.
 */
static void flush_if_changed(void)
{
    if (memcmp(s_fb, s_shadow, FB_SIZE) == 0)
        return;

    uint8_t addr[] = {0x21, 0, W - 1, 0x22, 0, PAGES - 1}; // colunas e paginas
    ssd_cmds(addr, sizeof(addr));

    // Dados: control 0x40 + 1024 bytes em uma transmissao.
    static uint8_t out[1 + FB_SIZE];
    out[0] = 0x40;
    memcpy(&out[1], s_fb, FB_SIZE);
    i2c_master_transmit(s_dev, out, sizeof(out), 200);

    memcpy(s_shadow, s_fb, FB_SIZE);
}

// =============================================================================
// Task de renderizacao
// =============================================================================
/**
 * @brief Task FreeRTOS que renderiza e envia o display a cada 50 ms.
 *
 * Copia o estado compartilhado sob o mutex, desenha o quadro principal ou uma tela em
 * branco e chama flush_if_changed(). A task tem prioridade 3 e pilha de 4096 bytes.
 *
 * @param arg Não utilizado.
 */
static void oled_task(void *arg)
{
    const TickType_t tick = pdMS_TO_TICKS(50);

    for (;;)
    {
        screen_t screen;
        oled_face_t mouth;
        char lines[4][22];

        xSemaphoreTake(s_lock, portMAX_DELAY);
        screen = s_screen;
        mouth = s_mouth;
        memcpy(lines, s_lines, sizeof(lines));
        xSemaphoreGive(s_lock);

        if (screen == SCREEN_MAIN)
            render_main(mouth, lines);
        else
            fb_clear();

        flush_if_changed();
        vTaskDelay(tick);
    }
}

// =============================================================================
// Inicializacao do SSD1306
// =============================================================================
/**
 * @brief Envia a sequência de inicialização ao SSD1306 e liga o display.
 *
 * Configura modo de endereçamento horizontal, mapeamento de segmentos e COM, multiplex
 * 1/64, oscilador, pré-carga, VCOM, contraste (0x7F) e bomba de carga, e termina com
 * display ligado (0xAF). A função sempre retorna ESP_OK, porque a falha de transmissão não
 * é detectada.
 *
 * @return ESP_OK sempre.
 */
static esp_err_t ssd1306_init_seq(void)
{
    static const uint8_t init[] = {
        0xAE, // display off
        0x20,
        0x00, // addressing horizontal
        0xB0,
        0xC8, // page start / COM scan dec
        0x00,
        0x10,
        0x40, // col low/high, start line
        0x81,
        0x7F, // contraste
        0xA1,
        0xA6, // segment remap / normal
        0xA8,
        0x3F, // multiplex 1/64
        0xA4, // resume RAM
        0xD3,
        0x00, // offset
        0xD5,
        0x80, // clock
        0xD9,
        0xF1, // pre-charge
        0xDA,
        0x12, // COM pins
        0xDB,
        0x40, // vcom
        0x8D,
        0x14, // charge pump on
        0xAF, // display on
    };
    ssd_cmds(init, sizeof(init));
    return ESP_OK;
}

/**
 * @brief Inicializa o barramento I2C, o display OLED e a task de renderização.
 *
 * Cria o barramento I2C 0 com pull-ups internos e registra o dispositivo no endereço
 * OLED_I2C_ADDR, a 400 kHz. Envia a sequência de inicialização, zera o framebuffer e marca
 * o cache para forçar o primeiro envio. Em seguida cria o mutex e inicia a task "oled"
 * (prioridade 3, pilha de 4096). Deve ser chamada antes das outras funções deste módulo.
 *
 * @return ESP_OK em sucesso; o erro de i2c_new_master_bus ou i2c_master_bus_add_device se
 *         o barramento ou o dispositivo falharem; ESP_ERR_NO_MEM se o mutex não puder ser
 *         criado; ESP_FAIL se a task não puder ser criada.
 */
esp_err_t oled_init(void)
{
    i2c_master_bus_handle_t bus = NULL;
    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = OLED_SCL_GPIO,
        .sda_io_num = OLED_SDA_GPIO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "i2c bus: %s", esp_err_to_name(err));
        return err;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_I2C_ADDR,
        .scl_speed_hz = 400000,
    };
    err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "i2c dev: %s", esp_err_to_name(err));
        return err;
    }

    ssd1306_init_seq();
    fb_clear();
    memset(s_shadow, 0xFF, FB_SIZE); // forca o primeiro flush

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL)
        return ESP_ERR_NO_MEM;

    if (xTaskCreate(oled_task, "oled", 4096, NULL, 3, NULL) != pdPASS)
    {
        ESP_LOGE(TAG, "Falha ao criar task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OLED SSD1306 iniciado (SDA=%d SCL=%d addr=0x%02X)",
             OLED_SDA_GPIO, OLED_SCL_GPIO, OLED_I2C_ADDR);
    return ESP_OK;
}

// =============================================================================
// API publica
// =============================================================================
/**
 * @brief Mostra a tela principal com o rosto e até quatro linhas de texto.
 *
 * Substitui a tela atual (inclusive a tela em branco) pela tela principal. Cada linha é
 * copiada com no máximo 21 caracteres. Um ponteiro NULL apaga a linha correspondente. A
 * atualização do display acontece na próxima iteração da task.
 *
 * @param mouth Expressão do rosto (FACE_HAPPY, FACE_SAD ou FACE_NEUTRAL).
 * @param l1    Texto da linha 1 (página 0), ou NULL.
 * @param l2    Texto da linha 2 (página 1), ou NULL.
 * @param l3    Texto da linha 3 (página 2), ou NULL.
 * @param l4    Texto da linha 4 (página 3), ou NULL.
 */
void oled_show_status(oled_face_t mouth, const char *l1, const char *l2,
                      const char *l3, const char *l4)
{
    const char *src[4] = {l1, l2, l3, l4};
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_screen = SCREEN_MAIN;
    s_mouth = mouth;
    for (int i = 0; i < 4; i++)
    {
        if (src[i])
        {
            strncpy(s_lines[i], src[i], 21);
            s_lines[i][21] = 0;
        }
        else
        {
            s_lines[i][0] = 0;
        }
    }
    xSemaphoreGive(s_lock);
}

/**
 * @brief Apaga a tela, deixando o display em branco.
 *
 * O conteúdo das linhas é preservado. A próxima chamada a oled_show_status() volta a mostrar
 * a tela principal. A atualização do display acontece na próxima iteração da task.
 */
void oled_clear_screen(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_screen = SCREEN_BLANK;
    xSemaphoreGive(s_lock);
}
