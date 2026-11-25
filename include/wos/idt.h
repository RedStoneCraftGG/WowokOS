#ifndef WOS_IDT_H
#define WOS_IDT_H

#include "wos/exception.h"

/* Memasang IDT 256 entri. Interrupt global TETAP nonaktif (IF=0). */
void idt_init(void);

/* Dipanggil dari isr_common; tidak pernah kembali. */
void exception_dispatch(wos_regs_t *r);

#endif /* WOS_IDT_H */
