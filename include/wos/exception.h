#ifndef WOS_EXCEPTION_H
#define WOS_EXCEPTION_H

#include <stdint.h>

/*
 * Frame yang disusun oleh isr_common (lihat kernel/src/isr.S).
 * Urutan field HARUS sama dengan urutan push pada assembly.
 *
 * rsp dan ss hanya diisi CPU bila terjadi perpindahan privilege.
 * Pada exception ring 0 keduanya tidak ada di stack, sehingga dump
 * menghitung RSP dari alamat frame.
 */
typedef struct wos_regs {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector;
    uint64_t error;
    uint64_t rip, cs, rflags;
    uint64_t rsp, ss;
} wos_regs_t;

typedef void (*wos_out_fn)(const char *s);

const char *exception_name(uint64_t vector);
int exception_has_error_code(uint64_t vector);

/*
 * Mencetak dump exception lewat sink `out`. Tidak memakai heap dan tidak
 * memanggil console, sehingga dapat diuji di host (tests/test_exception.c).
 */
void exception_dump(const wos_regs_t *r, uint64_t cr2, uint64_t cr3, wos_out_fn out);

#endif /* WOS_EXCEPTION_H */
