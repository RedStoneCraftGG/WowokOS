#ifndef WOS_SERIAL_H
#define WOS_SERIAL_H

#include <stdint.h>

typedef struct wos_uart {
    uintptr_t base;
    int mmio;    /* 1 = MMIO, 0 = port I/O */
    int present; /* hasil uji loopback */
} wos_uart_t;

/*
 * Menginisialisasi UART 16550-compatible. present = 0 bila port tidak
 * merespons uji loopback, sehingga kernel dapat melanjutkan tanpa serial.
 *
 * Catatan: jalur MMIO mengasumsikan register 8-bit dengan stride 1
 * (umum pada UART ACPI di x86). UART MMIO dengan stride 32-bit belum
 * didukung.
 */
void uart_init(wos_uart_t *u, uintptr_t base, int mmio, uint32_t baud);
void uart_putc(wos_uart_t *u, char c);

#endif /* WOS_SERIAL_H */
