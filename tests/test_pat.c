/*
 * WowokOS Next - unit test decode IA32_PAT (N7.5b review)
 *
 * Memverifikasi bahwa kombinasi PCD=1 PWT=1 PAT=0 yang dipakai pemetaan MMIO
 * APIC benar-benar memilih entri UC, dan bahwa pemetaan lain (kernel, heap,
 * RAM, framebuffer) memilih tipe yang diharapkan.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/pat.h"
#include "wos/paging.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);     \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        long long _a = (long long)(a);                                  \
        long long _b = (long long)(b);                                  \
        if (_a == _b) {                                                 \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s == %s (%lld != %lld)\n",            \
                   __FILE__, __LINE__, #a, #b, _a, _b);                 \
        }                                                               \
    } while (0)

static void test_decode_default(void)
{
    printf("[decode nilai reset]\n");
    pat_table_t t;
    pat_decode(WOS_PAT_DEFAULT, &t);

    CHECK_EQ(t.msr, WOS_PAT_DEFAULT);
    /* 0x0007040600070406: WB, WT, UC-, UC, WB, WT, UC-, UC */
    CHECK_EQ(t.type[0], WOS_PAT_TYPE_WB);
    CHECK_EQ(t.type[1], WOS_PAT_TYPE_WT);
    CHECK_EQ(t.type[2], WOS_PAT_TYPE_UC_MINUS);
    CHECK_EQ(t.type[3], WOS_PAT_TYPE_UC);
    CHECK_EQ(t.type[4], WOS_PAT_TYPE_WB);
    CHECK_EQ(t.type[5], WOS_PAT_TYPE_WT);
    CHECK_EQ(t.type[6], WOS_PAT_TYPE_UC_MINUS);
    CHECK_EQ(t.type[7], WOS_PAT_TYPE_UC);
}

static void test_decode_edges(void)
{
    printf("[decode nilai ekstrem]\n");
    pat_table_t t;

    pat_decode(0, &t);
    for (int i = 0; i < WOS_PAT_ENTRIES; i++)
        CHECK_EQ(t.type[i], WOS_PAT_TYPE_UC);

    pat_decode(~0ULL, &t);
    for (int i = 0; i < WOS_PAT_ENTRIES; i++)
        CHECK_EQ(t.type[i], WOS_PAT_TYPE_UC_MINUS); /* hanya bit 0..2 dipakai */

    /* bit di atas 2 pada setiap byte diabaikan */
    pat_decode(0xFFFFFFFFFFFFFFFFULL, &t);
    CHECK_EQ(t.type[0], 7);

    /* argumen NULL tidak crash */
    pat_decode(WOS_PAT_DEFAULT, 0);
}

static void test_index(void)
{
    printf("[pemilihan indeks PAT]\n");
    /* indeks = PWT | (PCD<<1) | (PAT<<2) */
    CHECK_EQ(pat_index(0, 0, 0), 0);
    CHECK_EQ(pat_index(0, 0, 1), 1);
    CHECK_EQ(pat_index(0, 1, 0), 2);
    CHECK_EQ(pat_index(0, 1, 1), 3); /* MMIO APIC */
    CHECK_EQ(pat_index(1, 0, 0), 4);
    CHECK_EQ(pat_index(1, 1, 1), 7);

    /* nilai di luar 0/1 tetap diperlakukan sebagai bit */
    CHECK_EQ(pat_index(2, 2, 2), 0);
    CHECK_EQ(pat_index(3, 3, 3), 7);
}

static void test_lookup_default(void)
{
    printf("[tipe memori pada PAT default]\n");
    pat_table_t t;
    pat_decode(WOS_PAT_DEFAULT, &t);

    CHECK_EQ(pat_lookup(&t, 0, 0, 0), WOS_PAT_TYPE_WB);
    CHECK_EQ(pat_lookup(&t, 0, 0, 1), WOS_PAT_TYPE_WT);
    CHECK_EQ(pat_lookup(&t, 0, 1, 0), WOS_PAT_TYPE_UC_MINUS);
    CHECK_EQ(pat_lookup(&t, 0, 1, 1), WOS_PAT_TYPE_UC);

    CHECK_EQ(pat_lookup(0, 0, 0, 0), -1);
}

static void test_mmio_is_uc(void)
{
    printf("[MMIO harus UC]\n");
    pat_table_t t;
    pat_decode(WOS_PAT_DEFAULT, &t);
    CHECK_EQ(pat_mmio_is_uc(&t), 1);
    CHECK_EQ(pat_index(0, 1, 1), WOS_PAT_MMIO_INDEX);

    /* PAT yang membuat indeks 3 = WC: klaim UC tidak boleh dipertahankan */
    uint64_t bad = (WOS_PAT_DEFAULT & ~(0xFFULL << 24)) |
                   ((uint64_t)WOS_PAT_TYPE_WC << 24);
    pat_decode(bad, &t);
    CHECK_EQ(pat_lookup(&t, 0, 1, 1), WOS_PAT_TYPE_WC);
    CHECK_EQ(pat_mmio_is_uc(&t), 0);

    /* indeks 3 = WB juga bukan UC */
    bad = (WOS_PAT_DEFAULT & ~(0xFFULL << 24)) | ((uint64_t)WOS_PAT_TYPE_WB << 24);
    pat_decode(bad, &t);
    CHECK_EQ(pat_mmio_is_uc(&t), 0);

    CHECK_EQ(pat_mmio_is_uc(0), 0);
}

static void test_index_from_pte(void)
{
    printf("[indeks dari entri PTE]\n");
    /* halaman 4 KiB: PAT = bit 7, PCD = bit 4, PWT = bit 3 */
    CHECK_EQ(pat_index_from_pte(PTE_P, 0), 0);
    CHECK_EQ(pat_index_from_pte(PTE_P | PTE_PCD, 0), 2);
    CHECK_EQ(pat_index_from_pte(PTE_P | PTE_PCD | PTE_PWT, 0), 3);
    CHECK_EQ(pat_index_from_pte(PTE_P | PTE_PWT, 0), 1);
    CHECK_EQ(pat_index_from_pte(PTE_P | 0x80ULL, 0), 4); /* bit 7 = PAT */

    /* halaman 2 MiB: PAT = bit 12, bit 7 adalah PS (bukan PAT) */
    CHECK_EQ(pat_index_from_pte(PTE_P | PTE_PS, 1), 0);
    CHECK_EQ(pat_index_from_pte(PTE_P | PTE_PS | PTE_PCD, 1), 2);
    CHECK_EQ(pat_index_from_pte(PTE_P | PTE_PS | PTE_PAT_LARGE, 1), 4);

    /* tipe efektif */
    pat_table_t t;
    pat_decode(WOS_PAT_DEFAULT, &t);
    CHECK_EQ(pat_type_from_pte(&t, PTE_P | PTE_PCD | PTE_PWT, 0), WOS_PAT_TYPE_UC);
    CHECK_EQ(pat_type_from_pte(&t, PTE_P | PTE_PCD, 0), WOS_PAT_TYPE_UC_MINUS);
    CHECK_EQ(pat_type_from_pte(&t, PTE_P, 0), WOS_PAT_TYPE_WB);
    CHECK_EQ(pat_type_from_pte(&t, 0, 0), -1); /* tidak present */
    CHECK_EQ(pat_type_from_pte(0, PTE_P, 0), -1);
}

static void test_region_expectations(void)
{
    printf("[ekspektasi tipe per region]\n");
    pat_table_t t;
    pat_decode(WOS_PAT_DEFAULT, &t);

    /* kernel, heap, RAM: PCD=0 PWT=0 -> WB */
    CHECK_EQ(pat_type_from_pte(&t, PTE_P | PTE_RW | PTE_NX, 0), WOS_PAT_TYPE_WB);

    /* framebuffer saat ini: PCD saja -> UC- (bukan UC) */
    uint64_t fb = PTE_P | PTE_RW | PTE_PS | PTE_PCD | PTE_NX;
    CHECK_EQ(pat_type_from_pte(&t, fb, 1), WOS_PAT_TYPE_UC_MINUS);
    CHECK(pat_type_from_pte(&t, fb, 1) != WOS_PAT_TYPE_WB);

    /* MMIO APIC: PCD|PWT -> UC */
    uint64_t mmio = PTE_P | PTE_RW | PTE_PCD | PTE_PWT | PTE_NX;
    CHECK_EQ(pat_type_from_pte(&t, mmio, 0), WOS_PAT_TYPE_UC);
}

static void test_names(void)
{
    printf("[nama tipe]\n");
    for (int i = 0; i < 8; i++)
        CHECK(pat_type_name(i) != 0);
    CHECK(strcmp(pat_type_name(WOS_PAT_TYPE_UC), "UC") == 0);
    CHECK(strcmp(pat_type_name(WOS_PAT_TYPE_UC_MINUS), "UC-") == 0);
    CHECK(strcmp(pat_type_name(WOS_PAT_TYPE_WB), "WB") == 0);
    CHECK(strcmp(pat_type_name(WOS_PAT_TYPE_RESERVED2), "reserved") == 0);
    CHECK(pat_type_name(-1) != 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test IA32_PAT\n\n");

    test_decode_default();
    test_decode_edges();
    test_index();
    test_lookup_default();
    test_mmio_is_uc();
    test_index_from_pte();
    test_region_expectations();
    test_names();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
