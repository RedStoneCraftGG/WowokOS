#ifndef WOS_VMM_H
#define WOS_VMM_H

#include <stdint.h>

#include "wos/bootinfo.h"
#include "wos/pmm.h"

/*
 * Kernel-owned paging + proteksi memori (N7.2, N7.3).
 *
 * Identity mapping 0..8 GiB dipertahankan, tetapi NX dan permission-nya
 * dibuat mencerminkan pemetaan higher-half untuk jendela image kernel,
 * sehingga alias pada alamat fisik tidak dapat dipakai untuk melewati
 * proteksi.
 */

#define WOS_VMM_KERNEL_VMA 0xFFFFFFFF80000000ULL
#define WOS_VMM_FB_VMA 0xFFFFFFFFA0000000ULL
#define WOS_VMM_IDENTITY_BYTES (8ULL << 30)

typedef struct vmm_state {
    uint64_t old_cr3;
    uint64_t new_cr3;
    uint64_t table_pages;  /* halaman page table baru */
    uint64_t kernel_pages; /* jendela 2 MiB image kernel */
    uint64_t fb_pages;
    uint64_t identity_bytes;
    int identity_kept;

    uint64_t loader_tables;
    uint64_t loader_table_addrs[16];
    int loader_tables_freed; /* selalu 0 pada N7.2/N7.3 */

    /* N7.3: keadaan proteksi yang benar-benar aktif */
    int nx_supported;
    int nx_active;
    int nx_enabled_now;
    int wp_active;
    int wp_enabled_now;
    uint64_t efer;
    uint64_t cr0;

    uint64_t text_pages;
    uint64_t rodata_pages;
    uint64_t data_pages;

    int switched;
} vmm_state_t;

/* Membangun page table baru. `nx_supported` berasal dari CPUID. */
int vmm_build(vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi, int nx_supported);

/* Mengaktifkan EFER.NXE (bila didukung) dan CR0.WP, lalu memverifikasi. */
int vmm_enable_protection(vmm_state_t *st);

int vmm_validate(const vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi);

void vmm_switch(vmm_state_t *st);

int vmm_post_check(const vmm_state_t *st, const wos_bootinfo_t *bi);

/* Baca sah dari .text dan .rodata; harus berhasil di bawah proteksi. */
int vmm_read_check(void);

/*
 * Memetakan rentang VA baru dengan halaman PMM, permission RW + NX.
 * Dipakai heap (N7.4). Gagal bila rentang sudah dipetakan atau memakai
 * halaman 2 MiB.
 */
int vmm_map_range(pmm_t *pmm, uint64_t va, uint64_t bytes, uint64_t *pages_out,
                  uint64_t *tables_out);

typedef struct {
    uint64_t pages;       /* halaman 4 KiB yang dipetakan/disesuaikan */
    uint64_t split_pages; /* halaman 2 MiB yang dipecah menjadi 4 KiB */
    uint64_t table_pages; /* page table baru dari PMM */
    int reused_table;     /* sudah 4 KiB sebelum pemanggilan */
} vmm_mmio_stat_t;

/*
 * Memetakan MMIO perangkat pada jendela identitas (VA == PA) dengan
 * permission perangkat: RW, NX, dan UC (PCD|PWT).
 *
 * Kalau jendela masih memakai halaman 2 MiB, halaman itu dipecah menjadi
 * 4 KiB dan SEMUA entri hasil pecahan mempertahankan atribut aslinya; hanya
 * halaman APIC yang diminta yang diubah menjadi UC. Dengan begitu tidak
 * pernah ada dua pemetaan berbeda cache type untuk alamat fisik yang sama.
 *
 * Gagal bila: rentang di luar jendela identitas, belum dipetakan, entri lama
 * menunjuk alamat fisik lain, atau PMM kehabisan halaman untuk page table.
 */
int vmm_map_mmio(pmm_t *pmm, uint64_t phys, uint64_t bytes, uint64_t *va_out,
                 vmm_mmio_stat_t *stat);

void vmm_dump(const vmm_state_t *st);

#endif /* WOS_VMM_H */
