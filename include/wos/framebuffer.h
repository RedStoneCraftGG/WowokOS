#ifndef WOS_FRAMEBUFFER_H
#define WOS_FRAMEBUFFER_H

#include <stdint.h>

/*
 * Renderer framebuffer linear berbasis informasi GOP aktual.
 *
 * Aturan yang dipegang (WOS-N0 bagian 9):
 *  - format piksel tidak diasumsikan BGRA; mask dibaca dari firmware
 *  - pitch dipakai apa adanya, bukan width * 4
 *  - setiap penulisan diperiksa terhadap batas width/height dan size
 *  - PixelBltOnly berarti tidak ada framebuffer linear -> ready = 0
 */
typedef struct wos_fb {
    uint8_t *base;   /* alamat virtual framebuffer */
    uint64_t size;   /* ukuran region yang dipetakan, byte */
    uint32_t width;
    uint32_t height;
    uint32_t pitch;  /* byte per baris */
    uint32_t bpp;    /* byte per piksel */
    uint32_t format; /* WOS_PIXEL_* dari BootInfo */

    /* hasil pra-komputasi dari mask */
    uint8_t r_shift, r_bits, r_loss;
    uint8_t g_shift, g_bits, g_loss;
    uint8_t b_shift, b_bits, b_loss;

    int ready;
} wos_fb_t;

/* Mengembalikan 1 bila framebuffer dapat dipakai, 0 bila tidak. */
int fb_init(wos_fb_t *fb, uint8_t *base, uint64_t size, uint32_t width, uint32_t height,
            uint32_t pitch, uint32_t format, uint32_t red_mask, uint32_t green_mask,
            uint32_t blue_mask);

uint32_t fb_color(const wos_fb_t *fb, uint8_t r, uint8_t g, uint8_t b);

void fb_put(wos_fb_t *fb, int32_t x, int32_t y, uint32_t color);
void fb_fill(wos_fb_t *fb, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void fb_clear(wos_fb_t *fb, uint32_t color);
void fb_scroll_up(wos_fb_t *fb, uint32_t lines, uint32_t bg);

#endif /* WOS_FRAMEBUFFER_H */
