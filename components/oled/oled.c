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

static void fb_clear(void) { memset(s_fb, 0, FB_SIZE); }

static inline void px(int x, int y)
{
    if (x < 0 || x >= W || y < 0 || y >= H)
        return;
    s_fb[(y >> 3) * W + x] |= (1 << (y & 7));
}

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

void oled_clear_screen(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_screen = SCREEN_BLANK;
    xSemaphoreGive(s_lock);
}