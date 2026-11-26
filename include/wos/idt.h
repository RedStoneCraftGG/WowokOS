#ifndef WOS_IDT_H
#define WOS_IDT_H

#include "wos/exception.h"

/* Memasang IDT 256 entri. Interrupt global TETAP nonaktif (IF=0). */
void idt_init(void);

/* Dipanggil dari isr_common; tidak pernah kembali. */
void exception_dispatch(wos_regs_t *r);

/*
 * Mengganti handler satu vektor pada IDT yang sudah aktif (N7.5c).
 * Entri lain tidak berubah. Interrupt gate DPL0, IF=0 saat masuk.
 */
void idt_set_handler(uint32_t vector, void (*handler)(void));

#endif /* WOS_IDT_H */
