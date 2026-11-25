/*
 * WowokOS Next - renderer framebuffer (N4)
 *
 * Tidak bergantung pada kode kernel lain sehingga dapat diuji di host
 * (lihat tests/test_render.c).
 */
#include <stddef.h>
#include "wos/string.h"

#include "wos/bootinfo.h"
#include "wos/framebuffer.h"

#define FB_BPP 4u /* GOP selalu 32 bit per piksel */

static void mask_prepare(uint32_t mask, uint8_t *shift, uint8_t *bits, uint8_t *loss)
{
    if (mask == 0) {
        *shift = 0;
        *bits = 0;
        *loss = 8;
        return;
    }
    uint8_t s = 0;
    while (((mask >> s) & 1u) == 0 && s < 32)
        s++;
    uint32_t m = mask >> s;
    uint8_t b = 0;
    while ((m & 1u) != 0) {
        b++;
        m >>= 1;
    }
    *shift = s;
    *bits = b;
    *loss = (uint8_t)(b >= 8 ? 0 : 8 - b);
}

int fb_init(wos_fb_t *fb, uint8_t *base, uint64_t size, uint32_t width, uint32_t height,
            uint32_t pitch, uint32_t format, uint32_t red_mask, uint32_t green_mask,
            uint32_t blue_mask)
{
    memset(fb, 0, sizeof(*fb));
    fb->base = base;
    fb->size = size;
    fb->width = width;
    fb->height = height;
    fb->pitch = pitch;
    fb->bpp = FB_BPP;
    fb->format = format;

    if (base == NULL || format == WOS_PIXEL_BLT_ONLY)
        return 0;
    if (width == 0 || height == 0)
        return 0;
    if (pitch < (uint64_t)width * FB_BPP)
        return 0;

    /* Jangan pernah menggambar di luar region yang benar-benar dipetakan. */
    uint64_t usable = size / pitch;
    if (usable == 0)
        return 0;
    if (usable < fb->height)
        fb->height = (uint32_t)usable;
    if (fb->height == 0)
        return 0;

    switch (format) {
    case WOS_PIXEL_RGB_RESERVED_8BIT:
        red_mask = 0x000000FFu;
        green_mask = 0x0000FF00u;
        blue_mask = 0x00FF0000u;
        break;
    case WOS_PIXEL_BGR_RESERVED_8BIT:
        red_mask = 0x00FF0000u;
        green_mask = 0x0000FF00u;
        blue_mask = 0x000000FFu;
        break;
    case WOS_PIXEL_BIT_MASK:
        if ((red_mask | green_mask | blue_mask) == 0)
            return 0;
        break;
    default:
        return 0;
    }

    mask_prepare(red_mask, &fb->r_shift, &fb->r_bits, &fb->r_loss);
    mask_prepare(green_mask, &fb->g_shift, &fb->g_bits, &fb->g_loss);
    mask_prepare(blue_mask, &fb->b_shift, &fb->b_bits, &fb->b_loss);

    fb->ready = 1;
    return 1;
}

static uint32_t channel(uint8_t c, uint8_t bits, uint8_t loss)
{
    if (bits == 0)
        return 0;
    uint32_t v = (uint32_t)(c >> loss);
    if (bits > 8)
        v <<= (bits - 8);
    return v;
}

uint32_t fb_color(const wos_fb_t *fb, uint8_t r, uint8_t g, uint8_t b)
{
    if (!fb->ready)
        return 0;
    return (channel(r, fb->r_bits, fb->r_loss) << fb->r_shift) |
           (channel(g, fb->g_bits, fb->g_loss) << fb->g_shift) |
           (channel(b, fb->b_bits, fb->b_loss) << fb->b_shift);
}

void fb_put(wos_fb_t *fb, int32_t x, int32_t y, uint32_t color)
{
    if (!fb->ready)
        return;
    if (x < 0 || y < 0)
        return;
    if ((uint32_t)x >= fb->width || (uint32_t)y >= fb->height)
        return;
    uint64_t off = (uint64_t)(uint32_t)y * fb->pitch + (uint64_t)(uint32_t)x * fb->bpp;
    if (off + fb->bpp > fb->size)
        return;
    *(uint32_t *)(fb->base + off) = color;
}

void fb_fill(wos_fb_t *fb, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    if (!fb->ready || w <= 0 || h <= 0)
        return;
    for (int32_t dy = 0; dy < h; dy++)
        for (int32_t dx = 0; dx < w; dx++)
            fb_put(fb, x + dx, y + dy, color);
}

void fb_clear(wos_fb_t *fb, uint32_t color)
{
    if (!fb->ready)
        return;
    fb_fill(fb, 0, 0, (int32_t)fb->width, (int32_t)fb->height, color);
}

void fb_scroll_up(wos_fb_t *fb, uint32_t lines, uint32_t bg)
{
    if (!fb->ready)
        return;
    if (lines == 0)
        return;
    if (lines >= fb->height) {
        fb_clear(fb, bg);
        return;
    }
    uint64_t shift = (uint64_t)lines * fb->pitch;
    uint64_t keep = (uint64_t)(fb->height - lines) * fb->pitch;
    if (shift + keep > fb->size)
        return;
    memmove(fb->base, fb->base + shift, (size_t)keep);
    fb_fill(fb, 0, (int32_t)(fb->height - lines), (int32_t)fb->width, (int32_t)lines, bg);
}
