/*
 * WowokOS Next - driver serial 16550 (N4)
 *
 * Base port berasal dari SPCR bila tersedia, jika tidak COM1 0x3F8.
 * Jalur MMIO disediakan agar kernel tidak mati pada platform yang
 * mengekspos UART lewat memory-mapped I/O.
 */
#include "wos/io.h"
#include "wos/serial.h"

#define UART_RBR 0u
#define UART_THR 0u
#define UART_DLL 0u
#define UART_IER 1u
#define UART_DLM 1u
#define UART_FCR 2u
#define UART_LCR 3u
#define UART_MCR 4u
#define UART_LSR 5u

#define LSR_THRE 0x20u

static uint8_t rd(const wos_uart_t *u, uint32_t off)
{
    if (u->mmio)
        return *(volatile uint8_t *)(u->base + off);
    return inb((uint16_t)(u->base + off));
}

static void wr(const wos_uart_t *u, uint32_t off, uint8_t v)
{
    if (u->mmio)
        *(volatile uint8_t *)(u->base + off) = v;
    else
        outb((uint16_t)(u->base + off), v);
}

void uart_init(wos_uart_t *u, uintptr_t base, int mmio, uint32_t baud)
{
    u->base = base;
    u->mmio = mmio;
    u->present = 0;
    if (base == 0)
        return;
    if (!mmio) {
        /* R6: port I/O 16-bit; seluruh register 0..5 harus muat. */
        if (base > 0xFFFFu || base > 0x10000u - 6u)
            return;
    } else {
        if (base > UINTPTR_MAX - 5u)
            return; /* overflow alamat register MMIO */
    }
    if (baud == 0 || baud > 115200)
        baud = 115200;

    uint32_t div = 115200u / baud;
    if (div == 0)
        div = 1;

    wr(u, UART_IER, 0x00);
    wr(u, UART_LCR, 0x80); /* DLAB */
    wr(u, UART_DLL, (uint8_t)(div & 0xFF));
    wr(u, UART_DLM, (uint8_t)((div >> 8) & 0xFF));
    wr(u, UART_LCR, 0x03); /* 8N1 */
    wr(u, UART_FCR, 0xC7);
    wr(u, UART_MCR, 0x0B);

    /* Uji keberadaan lewat loopback. Port yang tidak ada akan gagal. */
    wr(u, UART_MCR, 0x1B);
    wr(u, UART_THR, 0xAE);
    (void)rd(u, UART_LSR);
    uint8_t got = rd(u, UART_RBR);
    wr(u, UART_MCR, 0x0B);

    u->present = (got == 0xAE);
}

void uart_putc(wos_uart_t *u, char c)
{
    if (!u->present)
        return;
    for (int spin = 0; spin < 100000; spin++) {
        if (rd(u, UART_LSR) & LSR_THRE)
            break;
    }
    wr(u, UART_THR, (uint8_t)c);
}
