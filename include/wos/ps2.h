#ifndef WOS_PS2_H
#define WOS_PS2_H

#include <stdint.h>

/*
 * Driver controller i8042 (N6).
 *
 * Semua penantian memakai timeout terbatas: perangkat UEFI tidak dijamin
 * punya i8042, dan port yang tidak ada akan mengembalikan 0xFF. Driver
 * tidak pernah menunggu tanpa batas.
 */

/* Mengembalikan 1 bila controller + keyboard port 1 siap dipakai. */
int ps2_init(void);

int ps2_present(void);

/* Membuang seluruh byte yang tertunda di output buffer. */
void ps2_flush(void);

/*
 * Mengambil satu byte dari port keyboard.
 * Mengembalikan 1 bila ada byte, 0 bila kosong. Byte dari AUX (mouse)
 * dibuang dan dilaporkan sebagai 0.
 */
int ps2_read(uint8_t *byte);

/* Mengirim byte ke keyboard dan menunggu ACK (0xFA). */
int ps2_kbd_write(uint8_t byte);

/* Mengatur scancode set keyboard. set = 1 atau 2. */
int ps2_kbd_set_scancode(uint8_t set);

/* Mengaktifkan scanning (perintah 0xF4). */
int ps2_kbd_enable(void);

/* Mengatur bit translation pada configuration byte controller. */
int ps2_set_translation(int on);

/*
 * Mengaktifkan/mematikan IRQ1 pada configuration byte controller.
 * IRQ12 selalu dipaksa nonaktif. Readback diverifikasi: bit IRQ1 sesuai
 * permintaan dan bit IRQ12 tetap 0. 1 bila berhasil dan konsisten.
 */
int ps2_set_irq1(int on);

/* Membaca kembali bit IRQ1/IRQ12 dari configuration byte controller. */
int ps2_get_irq_bits(int *irq1, int *irq12);

#endif /* WOS_PS2_H */
