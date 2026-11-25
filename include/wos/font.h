#ifndef WOS_FONT_H
#define WOS_FONT_H

#include <stdint.h>

#define WOS_FONT_WIDTH 8
#define WOS_FONT_HEIGHT 16
#define WOS_FONT_FIRST 0x20
#define WOS_FONT_LAST 0x7E
#define WOS_FONT_GLYPHS (WOS_FONT_LAST - WOS_FONT_FIRST + 1)

/* Setiap glyph: 16 byte, satu byte per baris, bit 7 = piksel paling kiri. */
extern const uint8_t wos_font8x16[WOS_FONT_GLYPHS][WOS_FONT_HEIGHT];
extern const uint8_t wos_font_fallback[WOS_FONT_HEIGHT];

static inline const uint8_t *wos_font_glyph(unsigned char c)
{
    if (c < WOS_FONT_FIRST || c > WOS_FONT_LAST)
        return wos_font_fallback;
    return wos_font8x16[c - WOS_FONT_FIRST];
}

#endif /* WOS_FONT_H */
