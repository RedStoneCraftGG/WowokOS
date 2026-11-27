#ifndef WOS_IRQ_DISPATCH_H
#define WOS_IRQ_DISPATCH_H

#include <stdint.h>

#include "wos/exception.h"

/*
 * Dispatcher interrupt perangkat (N7.5d).
 *
 * Netral: tidak mengetahui timer maupun keyboard. Setiap modul mendaftarkan
 * handler untuk vektornya sendiri, dan handler itu PEMILIK EOI untuk interrupt
 * yang ia tangani — dispatcher tidak pernah mengirim EOI tambahan.
 *
 * Kebijakan yang dipegang di sini:
 *   - vektor spurious (0xFF): dihitung, TANPA EOI
 *   - vektor dengan handler: handler dipanggil, EOI menjadi tanggung jawabnya
 *   - vektor tanpa handler: stray, dihitung, EOI kedua controller
 *   - exception CPU (0..31) tidak pernah melewati jalur ini
 */

#define WOS_IRQ_MAX_VECTOR 256

typedef void (*wos_irq_handler_t)(const wos_regs_t *r);

/* Daftarkan/ganti handler. `fn` NULL melepas handler. */
int irq_attach(uint32_t vector, wos_irq_handler_t fn);

/*
 * Callback platform untuk jalur stray dan diagnostik. Dipisahkan sebagai
 * pointer fungsi supaya modul ini tidak bergantung pada APIC maupun port I/O
 * (dan dapat diuji di host).
 */
void irq_set_platform(void (*lapic_eoi)(void), void (*pic_eoi)(void),
                      uint32_t (*probe_in_service)(void));

void interrupt_dispatch(wos_regs_t *r);

/*
 * Konteks interrupt (N7.5f): bernilai 1 selama interrupt_dispatch() berjalan,
 * yaitu selama handler perangkat dieksekusi. IF=0 saja tidak cukup untuk
 * menyimpulkan konteks ini karena kode kernel normal juga dapat mematikan
 * interrupt. Exception CPU tidak melewati jalur ini.
 */
int irq_in_interrupt_context(void);

uint64_t irq_dispatch_spurious_count(void);
uint64_t irq_dispatch_stray_count(void);
uint32_t irq_dispatch_stray_vector(void);

#endif /* WOS_IRQ_DISPATCH_H */
