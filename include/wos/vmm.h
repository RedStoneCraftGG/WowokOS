#ifndef WOS_VMM_H
#define WOS_VMM_H

#include <stdint.h>

#include "wos/bootinfo.h"
#include "wos/pmm.h"

/*
 * Kernel-owned paging (N7.2).
 *
 * Kernel membangun page table sendiri dari halaman PMM, lalu memigrasikan
 * CR3. Identity mapping 0..8 GiB SENGAJA dipertahankan pada migrasi pertama
 * agar BootInfo, memory map, dan ACPI (yang masih diakses lewat alamat
 * fisik) tetap dapat dibaca, dan agar halaman page table baru sendiri tetap
 * dapat ditulis. Penghapusan identity mapping adalah pekerjaan tahap
 * berikutnya.
 */

#define WOS_VMM_KERNEL_VMA 0xFFFFFFFF80000000ULL
#define WOS_VMM_FB_VMA 0xFFFFFFFFA0000000ULL
#define WOS_VMM_IDENTITY_BYTES (8ULL << 30)

typedef struct vmm_state {
    uint64_t old_cr3;
    uint64_t new_cr3;
    uint64_t table_pages;   /* halaman page table baru yang dialokasikan */
    uint64_t kernel_pages;  /* halaman 2 MiB untuk image kernel */
    uint64_t fb_pages;      /* halaman 2 MiB untuk framebuffer */
    uint64_t identity_bytes;
    int identity_kept;

    uint64_t loader_tables; /* jumlah halaman page table milik loader */
    uint64_t loader_table_addrs[16];
    int loader_tables_freed; /* selalu 0 pada N7.2 */

    int switched;
} vmm_state_t;

/* Membangun page table baru. 1 = berhasil. */
int vmm_build(vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi);

/* Memeriksa page table baru SEBELUM CR3 dipindahkan. 1 = valid. */
int vmm_validate(const vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi);

/* Memindahkan CR3 ke page table kernel. */
void vmm_switch(vmm_state_t *st);

/* Memeriksa akses setelah migrasi. 1 = seluruh akses berhasil. */
int vmm_post_check(const vmm_state_t *st, const wos_bootinfo_t *bi);

void vmm_dump(const vmm_state_t *st);

#endif /* WOS_VMM_H */
