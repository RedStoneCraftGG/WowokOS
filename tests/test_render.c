/*
 * WowokOS Next - unit test renderer + terminal (N4)
 *
 * Dikompilasi untuk host (x86_64-w64-mingw32) dan dijalankan sebagai
 * program biasa. Tidak ada kode kernel yang bergantung pada port I/O
 * di dalam fb.c / terminal.c, sehingga dapat diuji di luar QEMU.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wos/bootinfo.h"
#include "wos/font.h"
#include "wos/framebuffer.h"
#include "wos/terminal.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (cond) {                                                       \
            g_pass++;                                                     \
        } else {                                                          \
            g_fail++;                                                     \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                 \
    } while (0)

#define CHECK_EQ(a, b)                                                    \
    do {                                                                  \
        unsigned long long _a = (unsigned long long)(a);                  \
        unsigned long long _b = (unsigned long long)(b);                  \
        if (_a == _b) {                                                   \
            g_pass++;                                                     \
        } else {                                                          \
            g_fail++;                                                     \
            printf("  FAIL %s:%d  %s == %s (%llu != %llu)\n", __FILE__,    \
                   __LINE__, #a, #b, _a, _b);                             \
        }                                                                 \
    } while (0)

static void section(const char *name)
{
    printf("[%s]\n", name);
}

static uint32_t pixel_at(const wos_fb_t *fb, uint32_t x, uint32_t y)
{
    return *(const uint32_t *)(fb->base + (uint64_t)y * fb->pitch + (uint64_t)x * 4);
}

/* ---------------------------------------------------------------- */
static void test_color_formats(void)
{
    section("format piksel");

    uint8_t buf[4 * 4 * 4];
    wos_fb_t fb;

    CHECK(fb_init(&fb, buf, sizeof(buf), 4, 4, 16, WOS_PIXEL_RGB_RESERVED_8BIT, 0, 0, 0));
    CHECK_EQ(fb_color(&fb, 255, 0, 0), 0x000000FFu);
    CHECK_EQ(fb_color(&fb, 0, 255, 0), 0x0000FF00u);
    CHECK_EQ(fb_color(&fb, 0, 0, 255), 0x00FF0000u);
    CHECK_EQ(fb_color(&fb, 255, 255, 255), 0x00FFFFFFu);

    CHECK(fb_init(&fb, buf, sizeof(buf), 4, 4, 16, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));
    CHECK_EQ(fb_color(&fb, 255, 0, 0), 0x00FF0000u);
    CHECK_EQ(fb_color(&fb, 0, 0, 255), 0x000000FFu);

    /* RGB565 lewat PixelBitMask */
    CHECK(fb_init(&fb, buf, sizeof(buf), 4, 4, 16, WOS_PIXEL_BIT_MASK, 0x0000F800u,
                  0x000007E0u, 0x0000001Fu));
    CHECK_EQ(fb_color(&fb, 255, 255, 255), 0x0000FFFFu);
    CHECK_EQ(fb_color(&fb, 255, 0, 0), 0x0000F800u);
    CHECK_EQ(fb_color(&fb, 0, 255, 0), 0x000007E0u);
    CHECK_EQ(fb_color(&fb, 0, 0, 255), 0x0000001Fu);

    /* BitMask dengan mask nol harus ditolak, bukan menghasilkan sampah */
    CHECK_EQ(fb_init(&fb, buf, sizeof(buf), 4, 4, 16, WOS_PIXEL_BIT_MASK, 0, 0, 0), 0);

    /* PixelBltOnly: tidak ada framebuffer linear */
    CHECK_EQ(fb_init(&fb, buf, sizeof(buf), 4, 4, 16, WOS_PIXEL_BLT_ONLY, 0, 0, 0), 0);

    /* base NULL */
    CHECK_EQ(fb_init(&fb, NULL, 0, 4, 4, 16, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0), 0);
}

/* ---------------------------------------------------------------- */
static void test_pitch(void)
{
    section("pitch");

    /* 2x2 piksel, pitch 32 byte -> ada 16 byte padding per baris */
    uint8_t buf[2 * 32];
    memset(buf, 0xCD, sizeof(buf));
    wos_fb_t fb;

    CHECK(fb_init(&fb, buf, sizeof(buf), 2, 2, 32, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));
    CHECK_EQ(fb.height, 2u);

    fb_put(&fb, 1, 1, 0xAABBCCDD);
    CHECK_EQ(pixel_at(&fb, 1, 1), 0xAABBCCDDu);
    CHECK_EQ(*(uint32_t *)(buf + 1 * 32 + 1 * 4), 0xAABBCCDDu);
    /* padding baris 0 tidak boleh tersentuh */
    CHECK_EQ(*(uint32_t *)(buf + 8), 0xCDCDCDCDu);
    CHECK_EQ(*(uint32_t *)(buf + 28), 0xCDCDCDCDu);

    /* pitch lebih kecil dari width*4 harus ditolak */
    CHECK_EQ(fb_init(&fb, buf, sizeof(buf), 2, 2, 4, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0), 0);
}

/* ---------------------------------------------------------------- */
static void test_bounds(void)
{
    section("batas framebuffer");

    uint8_t buf[4 * 4 * 4];
    memset(buf, 0x5A, sizeof(buf));
    wos_fb_t fb;
    CHECK(fb_init(&fb, buf, sizeof(buf), 4, 4, 16, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));

    fb_put(&fb, -1, 0, 0xFFFFFFFFu);
    fb_put(&fb, 0, -1, 0xFFFFFFFFu);
    fb_put(&fb, 4, 0, 0xFFFFFFFFu);
    fb_put(&fb, 0, 4, 0xFFFFFFFFu);
    fb_put(&fb, 1000, 1000, 0xFFFFFFFFu);

    int untouched = 1;
    for (size_t i = 0; i < sizeof(buf); i++)
        if (buf[i] != 0x5A)
            untouched = 0;
    CHECK(untouched);

    fb_put(&fb, 3, 3, 0x11223344u);
    CHECK_EQ(*(uint32_t *)(buf + 3 * 16 + 3 * 4), 0x11223344u);

    /* size lebih kecil dari pitch*height -> tinggi dipotong, bukan overflow.
     * Array sengaja 64 byte tetapi hanya 32 byte yang diklaim terpetakan,
     * sehingga 32 byte sisanya berfungsi sebagai guard. */
    uint8_t small[64];
    memset(small, 0x11, sizeof(small));
    CHECK(fb_init(&fb, small, 32, 4, 8, 16, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));
    CHECK_EQ(fb.height, 2u);
    fb_put(&fb, 0, 2, 0xFFFFFFFFu);
    fb_put(&fb, 3, 1, 0x22222222u);
    CHECK_EQ(*(uint32_t *)(small + 3 * 4 + 16), 0x22222222u);
    CHECK_EQ(*(uint32_t *)(small + 32), 0x11111111u);
}

/* ---------------------------------------------------------------- */
static int count_fg(const wos_fb_t *fb, uint32_t x0, uint32_t y0, uint32_t fg)
{
    int n = 0;
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 8; x++)
            if (pixel_at(fb, x0 + x, y0 + y) == fg)
                n++;
    return n;
}

static void test_font(void)
{
    section("rendering font");

    uint8_t buf[80 * 64 * 4];
    memset(buf, 0, sizeof(buf));
    wos_fb_t fb;
    CHECK(fb_init(&fb, buf, sizeof(buf), 80, 64, 80 * 4, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));

    wos_term_t *t = malloc(sizeof(wos_term_t));
    CHECK(term_init(t, &fb, WOS_COLOR_WHITE, WOS_COLOR_BLACK));
    CHECK_EQ(t->cols, 10u);
    CHECK_EQ(t->rows, 4u);

    uint32_t fg = fb_color(&fb, 0xFF, 0xFF, 0xFF);
    uint32_t bg = fb_color(&fb, 0, 0, 0);

    term_putc(t, 'A');
    const uint8_t *g = wos_font_glyph('A');
    int expected = 0;
    for (int r = 0; r < 16; r++)
        for (int c = 0; c < 8; c++)
            if (g[r] & (0x80u >> c))
                expected++;
    CHECK(expected > 0);
    CHECK_EQ(count_fg(&fb, 0, 0, fg), (uint32_t)expected);

    /* piksel yang tidak diset harus berwarna background */
    CHECK_EQ(pixel_at(&fb, 0, 0), bg);

    /* spasi tidak menggambar apa pun */
    term_putc(t, ' ');
    CHECK_EQ(count_fg(&fb, 8, 0, fg), 0u);

    /* karakter di luar rentang memakai fallback, bukan crash */
    term_putc(t, (char)0x01); /* kontrol: diabaikan */
    CHECK_EQ(t->cx, 2u);
    term_putc(t, (char)0xA9);
    CHECK_EQ(count_fg(&fb, 16, 0, fg) > 0, 1);

    free(t);
}

/* ---------------------------------------------------------------- */
static void test_editing_and_scroll(void)
{
    section("newline, backspace, scroll");

    uint8_t buf[80 * 64 * 4];
    memset(buf, 0, sizeof(buf));
    wos_fb_t fb;
    CHECK(fb_init(&fb, buf, sizeof(buf), 80, 64, 80 * 4, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));

    wos_term_t *t = malloc(sizeof(wos_term_t));
    CHECK(term_init(t, &fb, WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK));
    CHECK_EQ(t->cols, 10u);
    CHECK_EQ(t->rows, 4u);

    term_puts(t, "AB\b");
    CHECK_EQ(t->cx, 1u);
    CHECK_EQ(term_cell_char(t, 1, 0), ' ');

    term_puts(t, "C\r\n");
    CHECK_EQ(t->cx, 0u);
    CHECK_EQ(t->cy, 1u);
    CHECK_EQ(term_cell_char(t, 0, 0), 'A');
    CHECK_EQ(term_cell_char(t, 1, 0), 'C');

    /* isi 4 baris; newline terakhir sudah memicu satu scroll */
    term_clear(t);
    term_puts(t, "L0\nL1\nL2\nL3\n");
    CHECK_EQ(t->cy, 3u);

    /* invariant scroll: baris 0 setelah scroll == baris 1 sebelumnya,
     * baik pada grid teks maupun pada piksel framebuffer. */
    uint8_t row_before[10];
    for (int i = 0; i < 10; i++)
        row_before[i] = term_cell_char(t, i, 1);

    uint8_t saved[80 * 16 * 4];
    memcpy(saved, buf + 16 * 80 * 4, sizeof(saved));

    term_puts(t, "X\n"); /* memicu scroll berikutnya */

    for (int i = 0; i < 10; i++)
        CHECK_EQ(term_cell_char(t, i, 0), row_before[i]);

    /* isi piksel baris 0 sekarang harus sama dengan baris 1 sebelumnya */
    CHECK(memcmp(buf, saved, sizeof(saved)) == 0);

    /* baris terakhir harus bersih */
    CHECK_EQ(term_cell_char(t, 0, 3), ' ');
    CHECK_EQ(term_cell_char(t, 5, 3), ' ');

    term_clear(t);
    CHECK_EQ(t->cx, 0u);
    CHECK_EQ(t->cy, 0u);
    CHECK_EQ(term_cell_char(t, 0, 0), ' ');

    free(t);
}

/* ---------------------------------------------------------------- */
static void test_headless(void)
{
    section("fallback headless");

    uint8_t buf[64];
    wos_fb_t fb;
    CHECK_EQ(fb_init(&fb, NULL, 0, 80, 64, 320, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0), 0);

    wos_term_t *t = malloc(sizeof(wos_term_t));
    CHECK_EQ(term_init(t, &fb, WOS_COLOR_WHITE, WOS_COLOR_BLACK), 0);
    CHECK_EQ(t->enabled, 0);

    /* tidak boleh crash dan tidak boleh menulis apa pun */
    term_putc(t, 'x');
    term_puts(t, "tidak akan tampil\n");
    term_clear(t);
    CHECK_EQ(term_cell_char(t, 0, 0), 0);
    CHECK_EQ(t->cx, 0u);

    /* framebuffer valid tapi terlalu kecil untuk satu sel */
    wos_fb_t tiny;
    CHECK(fb_init(&tiny, buf, sizeof(buf), 4, 8, 16, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));
    CHECK_EQ(term_init(t, &tiny, WOS_COLOR_WHITE, WOS_COLOR_BLACK), 0);

    free(t);
}

/* ---------------------------------------------------------------- */
static void test_attributes(void)
{
    section("warna terminal");

    uint8_t buf[80 * 64 * 4];
    memset(buf, 0, sizeof(buf));
    wos_fb_t fb;
    CHECK(fb_init(&fb, buf, sizeof(buf), 80, 64, 80 * 4, WOS_PIXEL_BGR_RESERVED_8BIT, 0, 0, 0));

    wos_term_t *t = malloc(sizeof(wos_term_t));
    CHECK(term_init(t, &fb, WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK));

    term_set_color(t, WOS_COLOR_LIGHT_RED, WOS_COLOR_BLUE);
    term_putc(t, '#');
    CHECK_EQ(term_cell_attr(t, 0, 0) & 0x0F, (uint32_t)WOS_COLOR_LIGHT_RED);
    CHECK_EQ((term_cell_attr(t, 0, 0) >> 4) & 0x0F, (uint32_t)WOS_COLOR_BLUE);

    /* warna berikutnya tidak mengubah sel sebelumnya */
    term_set_color(t, WOS_COLOR_WHITE, WOS_COLOR_BLACK);
    term_putc(t, '#');
    CHECK_EQ(term_cell_attr(t, 0, 0) & 0x0F, (uint32_t)WOS_COLOR_LIGHT_RED);
    CHECK_EQ(term_cell_attr(t, 1, 0) & 0x0F, (uint32_t)WOS_COLOR_WHITE);

    CHECK_EQ(term_color_rgb(WOS_COLOR_LIGHT_RED), 0xFF5555u);

    free(t);
}

/* ---------------------------------------------------------------- */
int main(void)
{
    printf("WowokOS Next - unit test renderer/terminal\n\n");

    test_color_formats();
    test_pitch();
    test_bounds();
    test_font();
    test_editing_and_scroll();
    test_headless();
    test_attributes();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
