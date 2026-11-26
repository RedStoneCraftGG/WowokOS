#ifndef WOS_INPUT_H
#define WOS_INPUT_H

#include <stdint.h>

#include "wos/apic_hw.h"
#include "wos/irqroute.h"
#include "wos/keyboard.h"

/*
 * Perekat antara controller i8042, decoder scancode, dan event queue
 * (N6, interrupt-driven sejak N7.5d).
 *
 * Dua mode, tidak pernah aktif bersamaan:
 *   polling    - kernel menguras output buffer sendiri (fallback)
 *   interrupt  - IRQ1 menguras buffer, kernel hanya membaca queue
 */

#define WOS_INPUT_MODE_POLL 0
#define WOS_INPUT_MODE_IRQ 1

/* 1 bila keyboard siap dipakai; 0 bila controller/keyboard tidak ada. */
int input_init(void);

/*
 * Mengaktifkan IRQ1. Semua prasyarat diperiksa di sini: route IRQ1 valid,
 * APIC siap, i8042 menanggapi, queue/decoder siap. Bila salah satu gagal,
 * IRQ1 dinonaktifkan lagi, redirection entry tetap dimask, dan input kembali
 * ke polling. 1 bila interrupt aktif.
 */
int input_irq1_activate(apic_state_t *apic, const irq_routing_t *rt);

int input_ready(void);
int input_controller_present(void);
int input_mode(void);
uint32_t input_irq_vector(void);

/* Statistik runtime; hanya berubah bila mode interrupt aktif. */
uint32_t input_irq_count(void);
uint32_t input_irq_eoi_count(void);
uint32_t input_irq_overrun(void);
uint32_t input_irq_mouse_dropped(void);
int input_lock_ok(void);

/*
 * Bit IRQ1/IRQ12 yang dibaca dari configuration byte SAAT AKTIVASI (selagi
 * redirection entry masih dimask). Tidak membaca controller lagi: setelah
 * IRQ1 di-unmask, respons perintah i8042 berbagi output buffer dengan
 * scancode dan akan direbut ISR.
 */
int input_irq_bits(int *irq1, int *irq12);

/* Scancode set yang benar-benar dipakai decoder (1, atau 2 dengan translation). */
uint8_t input_scancode_set(void);

/* Menguras output buffer controller (no-op dalam mode interrupt). */
void input_poll(void);

/* 0 bila queue kosong. Aman dipanggil saat interrupt aktif. */
int input_get(kb_event_t *e);

uint32_t input_received(void);
uint32_t input_dropped(void);

#endif /* WOS_INPUT_H */
