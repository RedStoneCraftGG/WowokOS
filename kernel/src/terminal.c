/*
 * WowokOS Next - terminal teks di atas framebuffer (N4)
 *
 * Bukan desktop dan bukan window manager: satu grid teks penuh layar,
 * satu kursor, tanpa jendela, tanpa compositor.
 */
#include "wos/string.h"

#include "wos/font.h"
#include "wos/framebuffer.h"
#include "wos/terminal.h"

static const uint8_t g_palette[16][3] = {
    { 0x00, 0x00, 0x00 }, { 0x00, 0x00, 0xAA }, { 0x00, 0xAA, 0x00 }, { 0x00, 0xAA, 0xAA },
    { 0xAA, 0x00, 0x00 }, { 0xAA, 0x00, 0xAA }, { 0xAA, 0x55, 0x00 }, { 0xAA, 0xAA, 0xAA },
    { 0x55, 0x55, 0x55 }, { 0x55, 0x55, 0xFF }, { 0x55, 0xFF, 0x55 }, { 0x55, 0xFF, 0xFF },
    { 0xFF, 0x55, 0x55 }, { 0xFF, 0x55, 0xFF }, { 0xFF, 0xFF, 0x55 }, { 0xFF, 0xFF, 0xFF },
};

uint32_t term_color_rgb(uint8_t index)
{
    index &= 0x0F;
    return ((uint32_t)g_palette[index][0] << 16) | ((uint32_t)g_palette[index][1] << 8) |
           (uint32_t)g_palette[index][2];
}

static uint32_t color_of(const wos_term_t *t, uint8_t index)
{
    index &= 0x0F;
    return fb_color(t->fb, g_palette[index][0], g_palette[index][1], g_palette[index][2]);
}

static void draw_cell(wos_term_t *t, uint32_t x, uint32_t y)
{
    if (x >= t->cols || y >= t->rows)
        return;
    const uint8_t *glyph = wos_font_glyph(t->cells[y][x]);
    uint8_t a = t->attr[y][x];
    uint32_t fg = color_of(t, (uint8_t)(a & 0x0F));
    uint32_t bg = color_of(t, (uint8_t)((a >> 4) & 0x0F));
    int32_t px = (int32_t)(x * WOS_FONT_WIDTH);
    int32_t py = (int32_t)(y * WOS_FONT_HEIGHT);

    for (int row = 0; row < WOS_FONT_HEIGHT; row++) {
        uint8_t bits = glyph[row];
        for (int col = 0; col < WOS_FONT_WIDTH; col++)
            fb_put(t->fb, px + col, py + row, (bits & (0x80u >> col)) ? fg : bg);
    }
}

static void clear_cell(wos_term_t *t, uint32_t x, uint32_t y)
{
    if (x >= t->cols || y >= t->rows)
        return;
    t->cells[y][x] = ' ';
    t->attr[y][x] = (uint8_t)((t->bg << 4) | (t->fg & 0x0F));
    draw_cell(t, x, y);
}

static void scroll(wos_term_t *t)
{
    for (uint32_t y = 1; y < t->rows; y++) {
        memmove(t->cells[y - 1], t->cells[y], t->cols);
        memmove(t->attr[y - 1], t->attr[y], t->cols);
    }
    for (uint32_t x = 0; x < t->cols; x++) {
        t->cells[t->rows - 1][x] = ' ';
        t->attr[t->rows - 1][x] = (uint8_t)((t->bg << 4) | (t->fg & 0x0F));
    }
    fb_scroll_up(t->fb, WOS_FONT_HEIGHT, color_of(t, t->bg));
}

static void newline(wos_term_t *t)
{
    t->cy++;
    if (t->cy >= t->rows) {
        t->cy = t->rows - 1;
        scroll(t);
    }
}

int term_init(wos_term_t *t, wos_fb_t *fb, uint8_t fg, uint8_t bg)
{
    memset(t, 0, sizeof(*t));
    t->fb = fb;
    t->fg = fg & 0x0F;
    t->bg = bg & 0x0F;
    if (fb == NULL || !fb->ready)
        return 0;

    t->cols = fb->width / WOS_FONT_WIDTH;
    t->rows = fb->height / WOS_FONT_HEIGHT;
    if (t->cols > WOS_TERM_MAX_COLS)
        t->cols = WOS_TERM_MAX_COLS;
    if (t->rows > WOS_TERM_MAX_ROWS)
        t->rows = WOS_TERM_MAX_ROWS;
    if (t->cols == 0 || t->rows == 0)
        return 0;

    t->enabled = 1;
    term_clear(t);
    return 1;
}

void term_set_color(wos_term_t *t, uint8_t fg, uint8_t bg)
{
    t->fg = fg & 0x0F;
    t->bg = bg & 0x0F;
}

void term_clear(wos_term_t *t)
{
    if (!t->enabled)
        return;
    for (uint32_t y = 0; y < t->rows; y++) {
        for (uint32_t x = 0; x < t->cols; x++) {
            t->cells[y][x] = ' ';
            t->attr[y][x] = (uint8_t)((t->bg << 4) | (t->fg & 0x0F));
        }
    }
    t->cx = 0;
    t->cy = 0;
    fb_clear(t->fb, color_of(t, t->bg));
}

void term_putc(wos_term_t *t, char c)
{
    if (!t->enabled)
        return;

    switch (c) {
    case '\n':
        t->cx = 0;
        newline(t);
        return;
    case '\r':
        t->cx = 0;
        return;
    case '\b':
        if (t->cx > 0) {
            t->cx--;
            clear_cell(t, t->cx, t->cy);
        }
        return;
    case '\t': {
        uint32_t next = (t->cx + 8u) & ~7u;
        if (next > t->cols)
            next = t->cols;
        while (t->cx < next)
            term_putc(t, ' ');
        return;
    }
    default:
        break;
    }

    if ((uint8_t)c < 0x20)
        return;

    if (t->cx >= t->cols) {
        t->cx = 0;
        newline(t);
    }

    t->cells[t->cy][t->cx] = (uint8_t)c;
    t->attr[t->cy][t->cx] = (uint8_t)((t->bg << 4) | (t->fg & 0x0F));
    draw_cell(t, t->cx, t->cy);
    t->cx++;
}

void term_puts(wos_term_t *t, const char *s)
{
    while (*s)
        term_putc(t, *s++);
}

uint8_t term_cell_char(const wos_term_t *t, uint32_t x, uint32_t y)
{
    if (x >= t->cols || y >= t->rows)
        return 0;
    return t->cells[y][x];
}

uint32_t term_cell_attr(const wos_term_t *t, uint32_t x, uint32_t y)
{
    if (x >= t->cols || y >= t->rows)
        return 0;
    return t->attr[y][x];
}
