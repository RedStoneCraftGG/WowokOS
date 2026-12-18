#ifndef WOS_VMM_GUARD_H
#define WOS_VMM_GUARD_H

/*
 * WowokOS Next - guard pemetaan VMM (N8.4.3.6).
 *
 * Header internal: dipakai vmm.c dan unit test host. Bukan API publik.
 *
 * Guard ini melindungi SUBTREE BERSAMA (PML4[0] identity dan PML4[511]
 * kernel) dari modifikasi lewat root privat. Ia TIDAK memvalidasi
 * kepemilikan root - root_phys tetap mentah; validasi ownership hanya ada
 * di lapisan aspace_* (handle).
 */
#include <stdint.h>

/* Apakah slot idx pada root menunjuk tabel fisik yang sama dengan kernel root? */
int vmm_child_shared(uint64_t root, uint64_t kernel_root, uint32_t idx);

/*
 * Apakah slot idx terlarang untuk root ini?
 *   root kernel        : tidak pernah terlarang
 *   root privat, idx511: SELALU terlarang (hard rule, setengah kernel)
 *   root privat, idx0  : terlarang selama child-table masih shared
 */
int vmm_slot_forbidden(uint64_t root, uint64_t kernel_root, uint32_t idx);

/* Validasi VA + seluruh indeks PML4 yang dilewati; tidak menyentuh tabel. */
int vmm_va_range_ok(uint64_t root, uint64_t kernel_root, uint64_t va,
                    uint64_t bytes);

/* Validasi alignment dan overflow rentang fisik. */
int vmm_pa_range_ok(uint64_t pa, uint64_t bytes);

#endif /* WOS_VMM_GUARD_H */
