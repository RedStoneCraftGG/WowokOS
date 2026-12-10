#ifndef WOS_ASPACE_H
#define WOS_ASPACE_H

#include <stdint.h>

#include "wos/paging.h"
#include "wos/pmm.h"

/*
 * WowokOS Next - address space (N8.4.3.3).
 *
 * Model kepemilikan, dinyatakan eksplisit (tidak disimpulkan dari isi entri
 * page table):
 *
 *   1. Halaman root PML4        -> milik address space ini.
 *   2. Subtree bersama          -> milik address space kernel:
 *        PML4[0]   identity 0..8 GiB (termasuk LAPIC/IOAPIC MMIO)
 *        PML4[511] image kernel + heap + framebuffer
 *      Dibagikan dengan MENYALIN NILAI ENTRI, bukan deep copy, sehingga
 *      tabel di bawahnya tidak pernah dimiliki address space privat.
 *   3. Halaman tabel privat     -> milik address space ini
 *        PML4[2..510]; PML4[1] dicadangkan dan wajib kosong.
 *   4. Halaman data fisik       -> TIDAK dimiliki address space ini.
 *      Leaf entry hanya menyimpan referensi; membebaskannya butuh kepemilikan
 *      eksplisit yang belum ada di milestone ini.
 *
 * Tidak ada CR3 yang ditulis di sini. Address space aktif tidak pernah
 * diubah, dan root yang sedang aktif tidak boleh dihancurkan.
 */

#define WOS_ASPACE_PML4_SHARED_LOW 0u
#define WOS_ASPACE_PML4_RESERVED 1u
#define WOS_ASPACE_PML4_SHARED_HIGH 511u

typedef struct {
    uint64_t root_phys; /* alamat fisik PML4, selaras 4096 */
    uint32_t valid;     /* 1 = boleh dipakai/dihancurkan */
    uint32_t permanent; /* 1 = address space kernel, tidak boleh dihancurkan */
} aspace_t;

typedef struct {
    uint64_t created;
    uint64_t destroyed;
    uint64_t rejected;      /* create/destroy ditolak */
    uint64_t tables_freed;  /* halaman tabel privat yang dikembalikan */
} aspace_stats_t;

/*
 * Inisialisasi sekali. Menyimpan PMM dan mencatat root kernel dari CR3 saat
 * ini. Harus dipanggil setelah CR3 kernel terpasang (setelah vmm_switch).
 */
void aspace_init(pmm_t *pmm);

/* Root PML4 address space kernel; 0 bila belum diinisialisasi. */
uint64_t aspace_kernel_root(void);

/* Deskriptor address space kernel (permanent, tidak boleh dihancurkan). */
const aspace_t *aspace_kernel(void);

/*
 * Membuat address space baru: satu halaman PML4 dari PMM, seluruhnya
 * dinolkan, lalu PML4[0] dan PML4[511] disalin dari root kernel.
 * Transaksional: bila gagal, halaman yang sudah dialokasikan dikembalikan
 * dan *out di-reset ke keadaan tidak valid.
 * 1 = berhasil.
 */
int aspace_create(aspace_t *out);

/*
 * Menghancurkan address space: membebaskan halaman tabel privat dan halaman
 * root. Menolak address space kernel, root yang sedang aktif, objek tidak
 * valid, dan penghancuran ganda.
 *
 * Validasi seluruh subtree privat dilakukan LEBIH DULU; bila ada struktur
 * yang tidak didukung, tidak ada satu halaman pun yang dibebaskan.
 * 1 = berhasil.
 */
int aspace_destroy(aspace_t *a);

/* 1 bila objek menunjuk address space yang sah. */
int aspace_is_valid(const aspace_t *a);

/* Jumlah halaman tabel privat (root + PDPT + PD + PT) di bawah root ini. */
uint32_t aspace_private_tables(uint64_t root_phys);

void aspace_get_stats(aspace_stats_t *out);

#ifdef WOS_HOST_TEST
/* Host tidak dapat mengeksekusi `mov %cr3`; alokator dan root disuntikkan. */
void aspace_test_init(const paging_alloc_t *al, uint64_t kernel_root,
                      uint64_t active_root);
void aspace_test_set_active(uint64_t active_root);
void aspace_test_reset(void);
#endif

#endif /* WOS_ASPACE_H */
