#ifndef WOS_PMM_H
#define WOS_PMM_H

#include <stdint.h>

#include "wos/bootinfo.h"

/*
 * Physical Memory Manager (N7.1).
 *
 * Bitmap 2 bit per halaman:
 *   0 = bebas, 1 = reserved, 2 = dialokasikan
 * Dua bit dipakai agar double-free dapat dideteksi: free hanya sah bila
 * status halaman benar-benar ALLOCATED.
 *
 * Hanya entri WOS_MEM_USABLE yang dapat dialokasikan. WOS_MEM_LOADER
 * sengaja diperlakukan sebagai reserved karena page table loader masih
 * dipakai sampai migrasi CR3 di N7.2.
 *
 * Batas yang dikelola 8 GiB, sama dengan jendela identitas loader.
 * RAM di atas 8 GiB belum didukung dan tidak diklaim.
 */
#define WOS_PAGE_SIZE 4096ULL
#define WOS_PMM_MAX_BYTES (8ULL << 30)
#define WOS_PMM_MAX_PAGES (WOS_PMM_MAX_BYTES / WOS_PAGE_SIZE)
#define WOS_PMM_MAP_BYTES ((WOS_PMM_MAX_PAGES + 3) / 4)

/* Halaman di bawah 1 MiB tidak pernah diberikan: IVT/BDA dan area firmware. */
#define WOS_PMM_LOW_RESERVE 0x100000ULL

#define WOS_PMM_FREE 0
#define WOS_PMM_RESERVED 1
#define WOS_PMM_ALLOCATED 2

typedef struct pmm {
    uint64_t pages;           /* halaman yang dicakup bitmap */
    uint64_t usable_pages;    /* halaman yang boleh dialokasikan */
    uint64_t reserved_pages;  /* pages - usable */
    uint64_t allocated_pages; /* sedang dialokasikan */
    uint64_t free_pages;      /* usable - allocated */
    uint64_t limit_bytes;     /* batas alamat yang dikelola */
    uint64_t next_hint;       /* titik awal pencarian berikutnya */
    uint64_t invalid_desc;    /* descriptor memory map yang dilewati (overflow) */
    uint8_t *map;
    uint64_t map_bytes;
} pmm_t;

/* 1 bila berhasil. `map` harus mampu menampung (pages+3)/4 byte. */
int pmm_init(pmm_t *p, const wos_memdesc_t *desc, uint64_t count, uint8_t *map,
             uint64_t map_bytes);

/* Alamat fisik halaman pertama, 0 bila gagal. Selalu selaras 4096. */
uint64_t pmm_alloc(pmm_t *p);
uint64_t pmm_alloc_contig(pmm_t *p, uint64_t pages);

/* 0 bila berhasil, -1 bila alamat tidak sah / bukan milik allocator. */
int pmm_free(pmm_t *p, uint64_t addr, uint64_t pages);

int pmm_state(const pmm_t *p, uint64_t pfn);

/*
 * N8.4.4.1: menandai rentang [base, base+length) sebagai RESERVED secara
 * atomik dua tahap. Semua halaman divalidasi lebih dulu; bila ada halaman
 * ALLOCATED atau state tidak valid, tidak ada perubahan sama sekali.
 * Idempoten: halaman yang sudah RESERVED tidak dihitung ulang.
 * 1 = berhasil, 0 = ditolak.
 */
int pmm_reserve(pmm_t *p, uint64_t base, uint64_t length);

#endif /* WOS_PMM_H */
