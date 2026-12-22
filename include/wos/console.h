#ifndef WOS_CONSOLE_H
#define WOS_CONSOLE_H

#include <stdint.h>

#include "wos/acpi.h"
#include "wos/bootinfo.h"
#include "wos/terminal.h"

/* Serial awal di COM1 default, sebelum BootInfo dipercaya. */
void console_early_init(void);

/* Setelah BootInfo tervalidasi: parse kandidat SPCR (belum aktivasi UART) +
framebuffer + terminal. `acpi` dimiliki pemanggil (main); NULL bila ACPI
tidak tersedia. */
void console_platform_init(const wos_bootinfo_t *bi, const wos_acpi_t *acpi);

int console_has_serial(void);
int console_has_framebuffer(void);
uintptr_t console_serial_base(void);
int console_serial_from_spcr(void);
const wos_term_t *console_terminal(void);

void console_set_color(uint8_t fg, uint8_t bg);

/* Membersihkan layar terminal; serial hanya diberi pemisah. */
void console_clear(void);

void kputc(char c);
void kputs(const char *s);
void kputhex(uint64_t v);
void kputdec(uint64_t v);
void kprintf_kv(const char *key, uint64_t value);
void kprintf_kh(const char *key, uint64_t value);

#endif /* WOS_CONSOLE_H */
