#ifndef WOS_TERMINAL_H
#define WOS_TERMINAL_H

#include <stdint.h>

#include "wos/framebuffer.h"

/* Warna terminal, mengikuti urutan palet VGA 16 warna. */
#define WOS_COLOR_BLACK 0
#define WOS_COLOR_BLUE 1
#define WOS_COLOR_GREEN 2
#define WOS_COLOR_CYAN 3
#define WOS_COLOR_RED 4
#define WOS_COLOR_MAGENTA 5
#define WOS_COLOR_BROWN 6
#define WOS_COLOR_LIGHT_GRAY 7
#define WOS_COLOR_DARK_GRAY 8
#define WOS_COLOR_LIGHT_BLUE 9
#define WOS_COLOR_LIGHT_GREEN 10
#define WOS_COLOR_LIGHT_CYAN 11
#define WOS_COLOR_LIGHT_RED 12
#define WOS_COLOR_LIGHT_MAGENTA 13
#define WOS_COLOR_YELLOW 14
#define WOS_COLOR_WHITE 15

/*
 * Batas statis grid teks. Ukuran framebuffer di atas 2560x1600 akan
 * dipotong (terminal memakai pojok kiri atas). Heap baru ada di N7.
 */
#define WOS_TERM_MAX_COLS 320
#define WOS_TERM_MAX_ROWS 100

typedef struct wos_term {
    wos_fb_t *fb;
    uint32_t cols;
    uint32_t rows;
    uint32_t cx;
    uint32_t cy;
    uint8_t fg;
    uint8_t bg;
    int enabled;
    uint8_t cells[WOS_TERM_MAX_ROWS][WOS_TERM_MAX_COLS];
    uint8_t attr[WOS_TERM_MAX_ROWS][WOS_TERM_MAX_COLS];
} wos_term_t;

/* Mengembalikan 1 bila terminal aktif (framebuffer linear tersedia). */
int term_init(wos_term_t *t, wos_fb_t *fb, uint8_t fg, uint8_t bg);
void term_set_color(wos_term_t *t, uint8_t fg, uint8_t bg);
void term_clear(wos_term_t *t);
void term_putc(wos_term_t *t, char c);
void term_puts(wos_term_t *t, const char *s);

/* Untuk pengujian. */
uint8_t term_cell_char(const wos_term_t *t, uint32_t x, uint32_t y);
uint32_t term_cell_attr(const wos_term_t *t, uint32_t x, uint32_t y);
uint32_t term_color_rgb(uint8_t index);

#endif /* WOS_TERMINAL_H */
