#ifndef WOS_MMIO_PLAN_H
#define WOS_MMIO_PLAN_H

/*
 * WowokOS Next - rencana reservasi halaman MMIO (N8.4.4.1).
 *
 * Header internal: dipakai main.c dan unit test host. Bukan API publik.
 *
 * Mengumpulkan halaman fisik MMIO yang harus direservasi di bitmap PMM
 * sebelum alokasi PMM pertama (LAPIC efektif/MSR/MADT, seluruh IOAPIC
 * valid dari MADT, rentang SPCR MMIO). Halaman yang tidak valid (nol,
 * tidak selaras, < 1 MiB, atau di luar identity window 8 GiB) diabaikan.
 * Kapasitas penuh adalah kegagalan eksplisit (return 0), bukan abaikan.
 */
#include <stdint.h>

#include "wos/apic.h"
#include "wos/bootinfo.h"
#include "wos/madt.h"

/* Maksimum sumber: 4 IOAPIC + 2 halaman SPCR + 3 kandidat LAPIC = 9. */
#define WOS_MMIO_PAGE_CAP 16

typedef struct {
    uint64_t page;
} mmio_page_t;

/* 1 = ditambahkan / duplikat / diabaikan (tidak valid); 0 = kapasitas penuh. */
int mmio_add_page(mmio_page_t *list, int *n, int cap, uint64_t addr);

/* Menambahkan seluruh halaman yang dicakup [base, base+len). */
int mmio_add_range(mmio_page_t *list, int *n, int cap, uint64_t base, uint64_t len);

/*
 * N8.4.4.1 revisi (R3): validasi rentang perangkat/MMIO [addr, addr+len)
 * terhadap memory map. Menolak nol, overflow, di luar identity window, dan
 * tumpang tindih dengan RAM WOS_MEM_USABLE. `mm` NULL melewati cek memory map.
 */
int mmio_range_valid(uint64_t addr, uint64_t len, const wos_memdesc_t *mm,
                     uint64_t mm_count);

/* Kandidat LAPIC independen: MSR (bila tidak ada bit reserved), MADT, dan
 * alamat efektif dari apic_platform_check (bila status OK). Kandidat yang
 * tumpang tindih RAM usable atau tidak valid tidak dimasukkan. */
int mmio_collect_lapic(mmio_page_t *list, int *n, int cap, uint64_t apic_msr,
                       uint64_t addr_mask, const apic_platform_result_t *pr,
                       const madt_info_t *madt, const wos_memdesc_t *mm,
                       uint64_t mm_count);

/* Seluruh alamat IOAPIC valid dari MADT; tanpa MADT tidak ada tebakan.
 * Kandidat yang tumpang tindih RAM usable atau tidak valid dilewati. */
int mmio_collect_ioapic(mmio_page_t *list, int *n, int cap, const madt_info_t *madt,
                        const wos_memdesc_t *mm, uint64_t mm_count);

#endif /* WOS_MMIO_PLAN_H */
