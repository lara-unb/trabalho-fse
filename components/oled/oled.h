#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C"
{
#endif

// -----------------------------------------------------------------------------
// Tela OLED SSD1306 128x64, I2C. Pinos do barramento (ver pinout consolidado):
//   SDA = 26, SCL = 27  (a maioria dos modulos ja tem pull-ups embutidos)
// Endereco I2C tipico: 0x3C (alguns modulos usam 0x3D).
// Para um modulo 128x32, veja a nota no .c (multiplex/compins).
// -----------------------------------------------------------------------------
#define OLED_SDA_GPIO 26
#define OLED_SCL_GPIO 27
#define OLED_I2C_ADDR 0x3C

    // Expressoes faciais ("rosto" do carrinho).
    typedef enum
    {
        FACE_HAPPY = 0, // andando livre
        FACE_NEUTRAL,   // parado / ocioso
        FACE_SAD,       // colidiu
        FACE_ANGRY,     // levou dano / bravo
        FACE_DEAD,      // "destruido" (olhos em X)
    } oled_face_t;

    // Inicializa o I2C, o SSD1306 e cria a task de renderizacao. Chamar uma vez.
    esp_err_t oled_init(void);

    // Mostra uma expressao facial (tela de rosto). Thread-safe.
    void oled_show_face(oled_face_t face);

    void oled_show_status(oled_face_t mouth, const char *l1, const char *l2,
                          const char *l3, const char *l4);

    // Limpa a tela (fica preta).
    void oled_clear_screen(void);

#ifdef __cplusplus
}
#endif
