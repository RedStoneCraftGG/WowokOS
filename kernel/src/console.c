/*
 * WowokOS Next - console multiplexer (N4)
 *
 * Satu API, dua sink: serial dan terminal framebuffer. Masing-masing
 * sink dapat absen tanpa menghentikan kernel:
 *   - tanpa GOP  -> hanya serial (mode headless)
 *   - tanpa UART -> hanya layar
 *   - tanpa keduanya -> kernel tetap boot, output dibuang
 */
#include "wos/acpi.h"
#include "wos/console.h"
#include "wos/framebuffer.h"
#include "wos/io.h"
#include "wos/serial.h"
#include "wos/terminal.h"

#define DEFAULT_COM1 0x3F8u

static wos_uart_t g_uart;
static wos_fb_t g_fb;
static wos_term_t g_term;

static int g_has_serial;
static int g_has_fb;
static int g_serial_from_spcr;

void console_early_init(void)
{
    uart_init(&g_uart, DEFAULT_COM1, 0, 115200);
    g_has_serial = g_uart.present;
    g_serial_from_spcr = 0;
}

void console_platform_init(const wos_bootinfo_t *bi)
{
    /* --- serial: SPCR bila ada, jika tidak COM1 --- */
    int serial_ok = 0;
    if (bi != NULL && (bi->flags & WOS_BI_FLAG_ACPI)) {
        wos_acpi_t acpi;
        if (acpi_init(&acpi, bi->rsdp_phys)) {
            wos_spcr_t spcr;
            acpi_read_spcr(&acpi, &spcr);
            if (spcr.present && spcr.base != 0) {
                uart_init(&g_uart, (uintptr_t)spcr.base, spcr.mmio, spcr.baud);
                if (g_uart.present) {
                    serial_ok = 1;
                    g_serial_from_spcr = 1;
                }
            }
        }
    }
    if (!serial_ok) {
        uart_init(&g_uart, DEFAULT_COM1, 0, 115200);
        g_has_serial = g_uart.present;
        g_serial_from_spcr = 0;
    } else {
        g_has_serial = 1;
    }

    /* --- framebuffer --- */
    g_has_fb = 0;
    if (bi != NULL && (bi->flags & WOS_BI_FLAG_FRAMEBUFFER) && bi->fb.virt_base != 0) {
        if (fb_init(&g_fb, (uint8_t *)(uintptr_t)bi->fb.virt_base, bi->fb.size, bi->fb.width,
                    bi->fb.height, bi->fb.pitch, bi->fb.pixel_format, bi->fb.red_mask,
                    bi->fb.green_mask, bi->fb.blue_mask)) {
            g_has_fb = term_init(&g_term, &g_fb, WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
        }
    }
}

int console_has_serial(void) { return g_has_serial; }
int console_has_framebuffer(void) { return g_has_fb; }
uintptr_t console_serial_base(void) { return g_uart.base; }
int console_serial_from_spcr(void) { return g_serial_from_spcr; }
const wos_term_t *console_terminal(void) { return &g_term; }

void console_set_color(uint8_t fg, uint8_t bg)
{
    if (g_has_fb)
        term_set_color(&g_term, fg, bg);
}

void kputc(char c)
{
    if (g_has_serial) {
        if (c == '\n')
            uart_putc(&g_uart, '\r');
        uart_putc(&g_uart, c);
    }
    if (g_has_fb)
        term_putc(&g_term, c);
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
    if (g_has_fb)
        term_set_color(&g_term, WOS_COLOR_WHITE, WOS_COLOR_RED);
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
