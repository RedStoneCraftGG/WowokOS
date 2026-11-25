#ifndef WOS_INPUT_H
#define WOS_INPUT_H

#include <stdint.h>

#include "wos/keyboard.h"

/*
 * Perekat antara controller i8042, decoder scancode, dan event queue (N6).
 * Tidak mengaktifkan interrupt: seluruh input diambil lewat polling.
 */

/* 1 bila keyboard siap dipakai; 0 bila controller/keyboard tidak ada. */
int input_init(void);

int input_ready(void);
int input_controller_present(void);

/* Scancode set yang benar-benar dipakai decoder (1, atau 2 dengan translation). */
uint8_t input_scancode_set(void);

/* Menguras output buffer controller dan mengisi queue. */
void input_poll(void);

/* 0 bila queue kosong. */
int input_get(kb_event_t *e);

uint32_t input_received(void);
uint32_t input_dropped(void);

#endif /* WOS_INPUT_H */
