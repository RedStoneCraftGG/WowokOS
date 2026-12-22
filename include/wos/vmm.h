#ifndef WOS_VMM_H
#define WOS_VMM_H

#include <stdint.h>

#include "wos/bootinfo.h"
#include "wos/pat.h"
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

/* N8.4.4.1: direct physical map di PML4[511] PDPT[0..7], 8 GiB. */
#define WOS_PHYS_MAP_BASE 0xFFFFFF8000000000ULL
#define WOS_PHYS_MAP_BYTES (8ULL << 30)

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

/*
 * --- Pemetaan berakar (N8.4.3.2) ---
 *
 * `root_phys` adalah ALAMAT FISIK PML4 (selaras 4096). Halaman tabel
 * diakses lewat identity map PML4[0]; parameter ini bukan pointer sembarang.
 *
 * Tidak satu pun fungsi di bawah menulis CR3. Invalidasi TLB hanya
 * dilakukan bila root yang disentuh adalah root AKTIF; root lain tidak
 * memiliki terjemahan di TLB perangkat keras ini.
 */
uint64_t vmm_active_root(void);

/* N8.4.4.1: pasang resolver identity (bootstrap) sebelum API paging dipakai.
 * Resolver physmap dipasang otomatis oleh vmm_switch() setelah CR3 berpindah. */
void vmm_resolver_bootstrap(void);

/* Memetakan rentang fisik eksplisit (flags ditentukan pemanggil). */
int vmm_map_phys_into(pmm_t *pmm, uint64_t root_phys, uint64_t va, uint64_t pa,
                      uint64_t bytes, uint64_t flags, uint64_t *pages_out,
                      uint64_t *tables_out);

/* Seperti vmm_map_range(), tetapi menargetkan root tertentu. */
int vmm_map_range_into(pmm_t *pmm, uint64_t root_phys, uint64_t va, uint64_t bytes,
                       uint64_t *pages_out, uint64_t *tables_out);

/* Menghapus pemetaan; tidak membebaskan halaman data maupun tabel. */
uint64_t vmm_unmap_into(uint64_t root_phys, uint64_t va, uint64_t pages);

int vmm_walk_root(uint64_t root_phys, uint64_t va, uint64_t *pa_out,
                  uint64_t *flags_out);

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

/* Nilai IA32_PAT yang dipakai kernel. Dengan -DWOS_FAULT_PAT_NONUC nilainya
 * disintesis (entri 3 dibuat bukan UC) TANPA menulis MSR, untuk menguji jalur
 * penolakan. MSR-nya sendiri tidak pernah diubah. */
uint64_t vmm_pat_read(void);

typedef struct {
    uint64_t pat_msr;
    pat_table_t pat;
    int pat_default;   /* sama dengan nilai reset 0x0007040600070406 */
    int pat_synthetic; /* nilai dari fault injection, MSR tidak diubah */

    /* Semua tipe di bawah adalah tipe yang DIPILIH PAT (atribut level
     * halaman). Tipe memori EFEKTIF juga mempertimbangkan MTRR, dan MTRR
     * belum dibaca maupun divalidasi — lihat `mtrr_audited`. */
    int mmio_index; /* indeks untuk PAT=0 PCD=1 PWT=1 */
    int mmio_type;
    int mmio_uc; /* tipe pilihan PAT = UC, bukan tipe efektif */

    int kernel_index;
    int kernel_type;
    int heap_index;
    int heap_type;
    int ram_index;
    int ram_type;
    int fb_index;
    int fb_type;
    int fb_ok;

    int mtrr_audited; /* selalu 0: MTRR belum dibaca/diverifikasi */
    int ok;
} vmm_cache_audit_t;

/*
 * Memeriksa tipe cache yang dipilih PAT untuk pemetaan yang sudah aktif:
 * kernel, heap, RAM identitas, dan framebuffer. Tidak mengubah apa pun dan
 * tidak membaca MTRR.
 */
int vmm_cache_audit(vmm_cache_audit_t *out, const wos_bootinfo_t *bi);
void vmm_cache_dump(const vmm_cache_audit_t *a);

void vmm_dump(const vmm_state_t *st);

#endif /* WOS_VMM_H */
