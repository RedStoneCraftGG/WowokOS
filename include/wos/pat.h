#ifndef WOS_PAT_H
#define WOS_PAT_H

#include <stdint.h>

/*
 * IA32_PAT (MSR 0x277) — N7.5b review.
 *
 * MSR berisi 8 entri 8-bit; hanya bit 0..2 setiap entri yang berarti.
 * Entri dipilih dari kombinasi tiga bit pada PTE:
 *
 *   indeks = PAT(bit 7 untuk 4 KiB, bit 12 untuk 2 MiB)
 *            | (PCD << 1) | (PWT << 2)
 *
 * Untuk halaman 4 KiB: indeks = PWT | (PCD<<1) | (PAT<<2).
 * Untuk halaman 2 MiB: bit PAT ada di bit 12, PCD/PWT sama.
 *
 * Murni: tidak membaca MSR sendiri, sehingga dapat diuji di host.
 */

#define WOS_PAT_MSR 0x277u
#define WOS_PAT_ENTRIES 8
#define WOS_PAT_DEFAULT 0x0007040600070406ULL

/* Encoding 3-bit tipe memori. 2 dan 3 reserved. */
#define WOS_PAT_TYPE_UC 0
#define WOS_PAT_TYPE_WC 1
#define WOS_PAT_TYPE_RESERVED2 2
#define WOS_PAT_TYPE_RESERVED3 3
#define WOS_PAT_TYPE_WT 4
#define WOS_PAT_TYPE_WP 5
#define WOS_PAT_TYPE_WB 6
#define WOS_PAT_TYPE_UC_MINUS 7

/* Indeks yang dipakai pemetaan MMIO kita: PAT=0, PCD=1, PWT=1. */
#define WOS_PAT_MMIO_INDEX 3

typedef struct {
    uint64_t msr;
    uint8_t type[WOS_PAT_ENTRIES];
} pat_table_t;

void pat_decode(uint64_t msr, pat_table_t *out);

/* "UC", "WC", "WT", "WP", "WB", "UC-", atau "reserved". */
const char *pat_type_name(int type);

/* indeks 0..7 dari tiga bit PTE. */
int pat_index(int pat_bit, int pcd, int pwt);

/* Tipe memori untuk kombinasi bit tersebut, -1 bila tabel NULL. */
int pat_lookup(const pat_table_t *t, int pat_bit, int pcd, int pwt);

/* Indeks dari entri PTE; `large_page` memilih bit PAT yang benar. */
int pat_index_from_pte(uint64_t pte, int large_page);

/* Tipe memori efektif untuk sebuah entri PTE, -1 bila tidak present. */
int pat_type_from_pte(const pat_table_t *t, uint64_t pte, int large_page);

/* 1 bila indeks MMIO (PAT=0, PCD=1, PWT=1) benar-benar UC. */
int pat_mmio_is_uc(const pat_table_t *t);

#endif /* WOS_PAT_H */
