#ifndef WOS_IRQ_H
#define WOS_IRQ_H

#include <stdint.h>

/*
 * Fondasi interrupt (N7.5a).
 *
 * Rentang vektor — tidak bertabrakan dengan exception CPU:
 *   0x00..0x1F  exception CPU (lihat exception.c)
 *   0x20..0x2F  IRQ0..15 lewat PIC 8259 (fallback legacy)
 *   0x30..0x7F  vektor perangkat lewat I/O APIC (N7.5b)
 *   0xFF        vektor spurious LAPIC
 *
 * Pada tahap ini interrupt global TETAP nonaktif: tidak ada `sti`, PIC
 * di-remap lalu seluruh IRQ di-mask.
 */

#define WOS_VEC_EXCEPTION_END 0x1F
#define WOS_VEC_PIC_BASE 0x20
#define WOS_VEC_PIC_END 0x2F
#define WOS_VEC_DEV_BASE 0x30
#define WOS_VEC_DEV_END 0x7F
#define WOS_VEC_TIMER 0x40 /* LAPIC timer, di luar rentang routing ISA */
#define WOS_VEC_SPURIOUS 0xFF

void irq_init(void);

int irq_pic_masked(void);
int irq_pic_vector_base(void);

/* Mengirim EOI untuk vektor yang berasal dari PIC. */
void irq_eoi(uint32_t vector);

/* Spurious interrupt: dihitung, TIDAK mengirim EOI. */
void irq_spurious(uint32_t vector);

uint64_t irq_eoi_count(void);
uint64_t irq_spurious_count(void);

/* RFLAGS.IF yang sebenarnya, dibaca dari register — bukan konstanta. */
int irq_interrupts_enabled(void);

int irq_selftest(void);
void irq_dump(void);

#endif /* WOS_IRQ_H */
