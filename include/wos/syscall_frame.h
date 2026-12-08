#ifndef WOS_SYSCALL_FRAME_H
#define WOS_SYSCALL_FRAME_H

/*
 * WowokOS Next - konstanta frame syscall (N8.3.3.2).
 *
 * Berkas ini HANYA berisi #define tanpa tipe apa pun, sehingga dapat
 * di-`#include` baik oleh C (include/wos/syscall.h) maupun oleh stub
 * assembly yang diproses preprocessor (kernel/src/syscall_entry.S).
 * Tujuannya: satu sumber kebenaran untuk nilai yang dipakai bersama,
 * sehingga validasi di dispatcher dan instruksi di stub tidak dapat
 * menyimpang tanpa terlihat.
 *
 * Semua nilai adalah konstanta yang dibangun stub sendiri, bukan state
 * pemanggil. Karena itu dispatcher boleh memulihkannya saat frame rusak
 * (lihat sys_frame_repair di kernel/src/syscall.c).
 */

/* Ukuran total frame: 15 GPR + vector + error + rip/cs/rflags/rsp/ss. */
#define WOS_SYSCALL_FRAME_BYTES 176

/* Offset field yang dirujuk stub dan divalidasi dispatcher. */
#define WOS_SC_OFF_VECTOR 120
#define WOS_SC_OFF_ERROR 128
#define WOS_SC_OFF_RIP 136
#define WOS_SC_OFF_CS 144
#define WOS_SC_OFF_RFLAGS 152
#define WOS_SC_OFF_RSP 160
#define WOS_SC_OFF_SS 168

/*
 * Nilai yang harus dibawa frame yang sah.
 *   - VECTOR 0x80 adalah sentinel, di luar rentang perangkat 0x30..0x7F,
 *     sehingga tidak pernah tertukar dengan vektor IDT nyata.
 *   - CS 0x08 dan SS 0x10 adalah selector kernel di GDT (slot 1 dan 2).
 *   - RFLAGS bit 1 adalah bit arsitektural yang wajib 1.
 */
#define WOS_SYSCALL_VECTOR 0x80
#define WOS_SYSCALL_CS 0x08
#define WOS_SYSCALL_SS 0x10
#define WOS_RFLAGS_BIT1 0x2

#endif /* WOS_SYSCALL_FRAME_H */
