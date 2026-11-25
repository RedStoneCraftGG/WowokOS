/*
 * WowokOS Next - console awal (N1)
 * Backend tunggal: serial COM1. N4 akan menambahkan sink GOP TerminalWork
 * dan menjadikan console sebagai multiplexer.
 */
#include <stdint.h>

#include "wos/console.h"
#include "wos/io.h"

#define COM1_BASE 0x3F8

static int g_serial_present;

static int serial_tx_empty(void)
{
    return (inb(COM1_BASE + 5) & 0x20) != 0;
}

void console_init(void)
{
    outb(COM1_BASE + 1, 0x00); /* interrupt off */
    outb(COM1_BASE + 3, 0x80); /* DLAB on */
    outb(COM1_BASE + 0, 0x01); /* divisor 1 = 115200 */
    outb(COM1_BASE + 1, 0x00);
    outb(COM1_BASE + 3, 0x03); /* 8N1 */
    outb(COM1_BASE + 2, 0xC7); /* FIFO on, clear, 14-byte threshold */
    outb(COM1_BASE + 4, 0x0B); /* DTR, RTS, OUT2 */

    /* Uji keberadaan port lewat mode loopback. Kalau tidak ada,
     * kernel tetap jalan tanpa output serial (WOS-N0 bagian 10). */
    outb(COM1_BASE + 4, 0x1B); /* LOOP | DTR | RTS | OUT2 */
    outb(COM1_BASE + 0, 0xAE);
    g_serial_present = (inb(COM1_BASE + 0) == 0xAE);
    outb(COM1_BASE + 4, 0x0B);
}

void kputc(char c)
{
    if (!g_serial_present)
        return;
    while (!serial_tx_empty())
        ;
    outb(COM1_BASE + 0, (uint8_t)c);
}

void kputs(const char *s)
{
    while (*s)
        kputc(*s++);
}

void kputhex(uint64_t v)
{
    static const char digits[] = "0123456789abcdef";
    kputs("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        kputc(digits[(v >> shift) & 0xF]);
}

void kputdec(uint64_t v)
{
    char buf[21];
    int i = 0;
    if (v == 0) {
        kputc('0');
        return;
    }
    while (v > 0) {
        buf[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (i-- > 0)
        kputc(buf[i]);
}

void kprintf_kv(const char *key, uint64_t value)
{
    kputs("  ");
    kputs(key);
    kputs(" = ");
    kputdec(value);
    kputc('\n');
}

void kprintf_kh(const char *key, uint64_t value)
{
    kputs("  ");
    kputs(key);
    kputs(" = ");
    kputhex(value);
    kputc('\n');
}

void kpanic(const char *msg)
{
    kputs("\n[PANIC] ");
    kputs(msg);
    kputs("\n");
#ifdef WOS_TEST_EXIT
    /* Kode keluar berbeda dari sukses (0x10) agar CI dapat membedakan
     * panic dari boot normal. Host melihat (0x20 << 1) | 1 = 65. */
    __asm__ volatile("outb %0, %1" ::"a"((uint8_t)0x20), "Nd"((uint16_t)0x501));
#endif
    cpu_halt_forever();
}
