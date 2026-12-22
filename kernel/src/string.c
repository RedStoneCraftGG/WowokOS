/*
 * Runtime freestanding minimal (WOS-N0 bagian 11).
 * Dikompilasi dengan -fno-builtin agar compiler tidak mengganti
 * pemanggilan ini dengan dirinya sendiri.
 */
#include <stddef.h>
#include <stdint.h>

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--)
        *d++ = *s++;
    return dst;
}

/*
 * Dipisah ke awal halaman (N8.4.4.1): loop salin 8-byte hasil optimasi
 * compiler harus berada dalam satu halaman 4 KiB. Bila loop melintasi batas
 * halaman, TCG QEMU memecah translation block dan setiap iterasi menyeberang
 * dua TB - fb_scroll_up (memmove 4 MiB per baris) menjadi ~3x lebih lambat
 * dan boot melewati ambang tick demo timer. Penempatan ini hanya tata letak,
 * semantik tidak berubah.
 */
__attribute__((aligned(4096))) void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0)
        return dst;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n--)
        *d++ = (uint8_t)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    while (n--) {
        if (*x != *y)
            return (int)*x - (int)*y;
        x++;
        y++;
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n--) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca != cb)
            return (int)ca - (int)cb;
        if (ca == 0)
            return 0;
    }
    return 0;
}
