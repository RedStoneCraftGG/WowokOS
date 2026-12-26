#ifndef WOS_CONSOLE_SPCR_H
#define WOS_CONSOLE_SPCR_H

/*
 * WowokOS Next - API internal SPCR pada console (N8.4.4.1 revisi R4/R5).
 *
 * Header internal (kernel/src). console.c memegang state flow SPCR dan UART
 * aktif; main.c memanggil plan/reserve sebelum alokasi PMM pertama dan
 * activate setelah CR3 final + verifikasi PTE UC.
 */
#include <stdint.h>

#include "mmio_plan.h"
#include "wos/acpi.h"
#include "wos/pmm.h"

int console_spcr_candidate(void);
int console_spcr_state(void);
int console_spcr_uc_verified(void);
const wos_spcr_t *console_spcr_info(void);

/* Test seam: parse tabel SPCR mentah lewat jalur validasi yang sama dengan
 * acpi_read_spcr + cek memory map. Tidak mengakses register UART. */
int console_spcr_offer_table(const uint8_t *t, uint32_t len,
                             const wos_memdesc_t *mm, uint64_t mm_count);

int console_spcr_plan_mmio(mmio_page_t *list, int *n, int cap);
int console_spcr_reserve(pmm_t *pmm);

/* Setelah CR3 final aktif: peta UC via vmm_map_mmio, verifikasi PTE UC,
 * lalu aktivasi UART SPCR. 0 = fallback COM1 (tidak ada akses register). */
int console_spcr_activate(pmm_t *pmm);

#endif /* WOS_CONSOLE_SPCR_H */
