/*
 * WowokOS Next - unit test walker page table (N7.2)
 *
 * Membangun tabel 4-level palsu di memori host lalu memverifikasi
 * paging_walk dan paging_collect_tables. Entri berisi pointer memori biasa;
 * di kernel entri berisi alamat fisik yang identik dengan virtual selama
 * identity mapping aktif, sehingga kode yang sama berlaku.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
        unsigned long long _a = (unsigned long long)(a);                \
        unsigned long long _b = (unsigned long long)(b);                \
        if (_a == _b) {                                                 \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s == %s (0x%llx != 0x%llx)\n",        \
                   __FILE__, __LINE__, #a, #b, _a, _b);                 \
        }                                                               \
    } while (0)

static uint64_t g_pml4[512] __attribute__((aligned(4096)));
static uint64_t g_pdpt_low[512] __attribute__((aligned(4096)));
static uint64_t g_pd_low[512] __attribute__((aligned(4096)));
static uint64_t g_pt[512] __attribute__((aligned(4096)));
static uint64_t g_pt2[512] __attribute__((aligned(4096)));
static uint64_t g_pdpt_high[512] __attribute__((aligned(4096)));
static uint64_t g_pd_high[512] __attribute__((aligned(4096)));

static uint64_t ptr(const void *p)
{
    return (uint64_t)(uintptr_t)p;
}

static void build_tables(void)
{
    memset(g_pml4, 0, sizeof(g_pml4));
    memset(g_pdpt_low, 0, sizeof(g_pdpt_low));
    memset(g_pd_low, 0, sizeof(g_pd_low));
    memset(g_pt, 0, sizeof(g_pt));
    memset(g_pt2, 0, sizeof(g_pt2));
    memset(g_pdpt_high, 0, sizeof(g_pdpt_high));
    memset(g_pd_high, 0, sizeof(g_pd_high));

    /* Identity 0..2 MiB lewat satu 2 MiB page */
    g_pml4[0] = ptr(g_pdpt_low) | PTE_P | PTE_RW;
    g_pdpt_low[0] = ptr(g_pd_low) | PTE_P | PTE_RW;
    g_pd_low[0] = 0x00000000ULL | PTE_P | PTE_RW | PTE_PS;

    /* VA 0x200000..0x201000 lewat 4 KiB page -> 0x300000 */
    g_pd_low[1] = ptr(g_pt) | PTE_P | PTE_RW;
    g_pt[0] = 0x300000ULL | PTE_P | PTE_RW;

    /* Higher-half: 0xFFFFFFFF80000000 -> 0x200000 (2 MiB page) */
    g_pml4[PML4_INDEX(0xFFFFFFFF80000000ULL)] = ptr(g_pdpt_high) | PTE_P | PTE_RW;
    g_pdpt_high[PDPT_INDEX(0xFFFFFFFF80000000ULL)] = ptr(g_pd_high) | PTE_P | PTE_RW;
    g_pd_high[0] = 0x200000ULL | PTE_P | PTE_RW | PTE_PS;
}

static void test_indices(void)
{
    printf("[indeks]\n");
    CHECK_EQ(PML4_INDEX(0xFFFFFFFF80000000ULL), 511);
    CHECK_EQ(PDPT_INDEX(0xFFFFFFFF80000000ULL), 510);
    CHECK_EQ(PD_INDEX(0xFFFFFFFF80000000ULL), 0);
    CHECK_EQ(PD_INDEX(0xFFFFFFFFA0000000ULL), 256);
    CHECK_EQ(PT_INDEX(0x1234), 1);
}

static void test_walk_2m(void)
{
    printf("[walk halaman 2 MiB]\n");
    CHECK_EQ(paging_walk(g_pml4, 0x00000000ULL), 0x00000000ULL);
    CHECK_EQ(paging_walk(g_pml4, 0x00123456ULL), 0x00123456ULL);
    CHECK_EQ(paging_walk(g_pml4, 0x001FFFFFULL), 0x001FFFFFULL);
    CHECK_EQ(paging_walk(g_pml4, 0xFFFFFFFF80000000ULL), 0x200000ULL);
    /* 2 MiB page: offset VA 0x123456 ditambahkan ke basis fisik 0x200000 */
    CHECK_EQ(paging_walk(g_pml4, 0xFFFFFFFF80123456ULL), 0x323456ULL);
}

static void test_walk_4k(void)
{
    printf("[walk halaman 4 KiB]\n");
    CHECK_EQ(paging_walk(g_pml4, 0x200000ULL), 0x300000ULL);
    CHECK_EQ(paging_walk(g_pml4, 0x200FFFULL), 0x300FFFULL);
    /* halaman berikutnya belum dipetakan */
    CHECK_EQ(paging_walk(g_pml4, 0x201000ULL), 0);
}

static void test_walk_missing(void)
{
    printf("[pemetaan yang tidak ada]\n");
    /* PDPT[1] tidak ada */
    CHECK_EQ(paging_walk(g_pml4, 0x40000000ULL), 0);
    /* PML4[1] tidak ada */
    CHECK_EQ(paging_walk(g_pml4, 0x8000000000ULL), 0);
    /* VA yang sengaja tidak dipetakan di higher-half */
    CHECK_EQ(paging_walk(g_pml4, 0xFFFFFFFF90000000ULL), 0);
    /* root NULL */
    CHECK_EQ(paging_walk(0, 0x1000ULL), 0);
}

static void test_collect(void)
{
    printf("[collect page table]\n");
    uint64_t out[16];
    uint64_t n = paging_collect_tables(g_pml4, out, 16);
    /* pml4, pdpt_low, pd_low, pt, pdpt_high, pd_high */
    CHECK_EQ(n, 6);

    int has_pml4 = 0, has_pt = 0;
    for (uint64_t i = 0; i < n && i < 16; i++) {
        if (out[i] == ptr(g_pml4))
            has_pml4 = 1;
        if (out[i] == ptr(g_pt))
            has_pt = 1;
    }
    CHECK(has_pml4);
    CHECK(has_pt);

    /* kapasitas lebih kecil: jumlah tetap dilaporkan, penulisan dibatasi */
    uint64_t small[2];
    CHECK_EQ(paging_collect_tables(g_pml4, small, 2), 6);

    /* root NULL */
    CHECK_EQ(paging_collect_tables(0, out, 16), 0);
}

static void test_dedupe(void)
{
    printf("[dedupe tabel yang dipakai ulang]\n");
    build_tables();
    /* dua entri PDPT menunjuk page directory yang sama */
    g_pdpt_low[1] = ptr(g_pd_low) | PTE_P | PTE_RW;
    uint64_t out[16];
    uint64_t n = paging_collect_tables(g_pml4, out, 16);
    CHECK_EQ(n, 6); /* tetap 6, bukan 7 */
}

static void test_flags_policy(void)
{
    printf("[kebijakan permission]\n");
    const uint64_t text = 0xFFFFFFFF80000000ULL;
    const uint64_t rodata = 0xFFFFFFFF80001000ULL;
    const uint64_t data = 0xFFFFFFFF80002000ULL;
    const uint64_t end = 0xFFFFFFFF80003000ULL;

    /* .text: present, read-only, executable */
    uint64_t f = paging_kernel_flags(text, text, rodata, data, end, 1);
    CHECK_EQ(f & PTE_P, PTE_P);
    CHECK_EQ(f & PTE_RW, 0);
    CHECK_EQ(f & PTE_NX, 0);

    /* .rodata: present, read-only, NX */
    f = paging_kernel_flags(rodata, text, rodata, data, end, 1);
    CHECK_EQ(f & PTE_P, PTE_P);
    CHECK_EQ(f & PTE_RW, 0);
    CHECK_EQ(f & PTE_NX, PTE_NX);

    /* .data/.bss: present, writable, NX */
    f = paging_kernel_flags(data, text, rodata, data, end, 1);
    CHECK_EQ(f & PTE_RW, PTE_RW);
    CHECK_EQ(f & PTE_NX, PTE_NX);

    /* di luar image: writable, NX */
    f = paging_kernel_flags(end + 0x1000, text, rodata, data, end, 1);
    CHECK_EQ(f & PTE_RW, PTE_RW);
    CHECK_EQ(f & PTE_NX, PTE_NX);

    /* tanpa dukungan NX: tidak boleh ada bit NX sama sekali */
    for (uint64_t va = text; va < end; va += 0x1000) {
        f = paging_kernel_flags(va, text, rodata, data, end, 0);
        CHECK_EQ(f & PTE_NX, 0);
    }
}

static void test_walk_entry(void)
{
    printf("[walk entry permission]\n");
    build_tables();

    /* 2 MiB page identity: flag RW|PS terlihat */
    uint64_t e = paging_walk_entry(g_pml4, 0x1000);
    CHECK_EQ(e & PTE_P, PTE_P);
    CHECK_EQ(e & PTE_PS, PTE_PS);

    /* 4 KiB page: entri leaf dari page table */
    e = paging_walk_entry(g_pml4, 0x200000);
    CHECK_EQ(e & PTE_ADDR_MASK, 0x300000ULL);
    CHECK_EQ(e & PTE_PS, 0);

    /* tidak dipetakan */
    CHECK_EQ(paging_walk_entry(g_pml4, 0x40000000ULL), 0);
    CHECK_EQ(paging_walk_entry(0, 0x1000), 0);

    /* NX pada halaman 2 MiB terbaca */
    g_pd_low[2] = 0x400000ULL | PTE_P | PTE_RW | PTE_PS | PTE_NX;
    e = paging_walk_entry(g_pml4, 0x400000ULL);
    CHECK_EQ(e & PTE_NX, PTE_NX);
    g_pd_low[2] = 0;
}

static void test_split_large(void)
{
    printf("[pecah halaman 2 MiB]\n");
    build_tables();

    /* index 2 = halaman 2 MiB pada 0x400000 */
    g_pd_low[2] = 0x400000ULL | PTE_P | PTE_RW | PTE_PS | PTE_NX;
    memset(g_pt2, 0, sizeof(g_pt2));

    CHECK_EQ(paging_split_large(g_pd_low, 2, g_pt2), 1);
    /* atribut dipertahankan, PS dibuang, alamat bertambah 4 KiB per entri */
    CHECK_EQ(g_pt2[0], 0x400000ULL | PTE_P | PTE_RW | PTE_NX);
    CHECK_EQ(g_pt2[1], 0x401000ULL | PTE_P | PTE_RW | PTE_NX);
    CHECK_EQ(g_pt2[511], 0x5FF000ULL | PTE_P | PTE_RW | PTE_NX);
    CHECK_EQ(g_pt2[0] & PTE_PS, 0);

    /* seluruh 512 entri terisi: tidak ada lubang di region itu */
    int present = 0;
    for (int i = 0; i < 512; i++)
        if (g_pt2[i] & PTE_P)
            present++;
    CHECK_EQ(present, 512);

    /* entri yang bukan 2 MiB ditolak */
    CHECK_EQ(paging_split_large(g_pd_low, 1, g_pt2), 0);
    /* entri kosong ditolak */
    CHECK_EQ(paging_split_large(g_pd_low, 5, g_pt2), 0);
    /* argumen NULL ditolak */
    CHECK_EQ(paging_split_large(0, 0, g_pt2), 0);
    CHECK_EQ(paging_split_large(g_pd_low, 2, 0), 0);

    /* PAT halaman besar tidak dapat dipindahkan ke entri 4 KiB -> ditolak */
    g_pd_low[4] = 0x800000ULL | PTE_P | PTE_RW | PTE_PS | PTE_PAT_LARGE;
    CHECK_EQ(paging_split_large(g_pd_low, 4, g_pt2), 0);
    g_pd_low[4] = 0;
}

static void test_mmio_flags(void)
{
    printf("[atribut halaman MMIO]\n");
    uint64_t f = paging_mmio_flags(1);
    CHECK_EQ(f & PTE_P, PTE_P);
    CHECK_EQ(f & PTE_RW, PTE_RW);
    CHECK_EQ(f & PTE_PCD, PTE_PCD);
    CHECK_EQ(f & PTE_PWT, PTE_PWT);
    CHECK_EQ(f & PTE_NX, PTE_NX);
    CHECK_EQ(f & PTE_PS, 0);

    f = paging_mmio_flags(0);
    CHECK_EQ(f & PTE_NX, 0);
    CHECK_EQ(f & (PTE_PCD | PTE_PWT), PTE_PCD | PTE_PWT);

    /* deteksi entri leaf yang menunjuk alamat fisik lain */
    CHECK_EQ(paging_leaf_mismatch(0, 0x1000), 0);
    CHECK_EQ(paging_leaf_mismatch(0x1000ULL | PTE_P, 0x1000), 0);
    CHECK_EQ(paging_leaf_mismatch(0x2000ULL | PTE_P, 0x1000), 1);
}

static void test_mmio_identity_window(void)
{
    printf("[MMIO pada jendela identitas]\n");
    build_tables();

    /* halaman 2 MiB identitas 0x600000..0x7FFFFF */
    g_pd_low[3] = 0x600000ULL | PTE_P | PTE_RW | PTE_PS | PTE_NX;
    memset(g_pt2, 0, sizeof(g_pt2));
    CHECK_EQ(paging_split_large(g_pd_low, 3, g_pt2), 1);

    /* hanya satu halaman yang diubah menjadi UC */
    uint64_t va = 0x600000ULL + 0x3000ULL;
    uint64_t idx = PT_INDEX(va);
    g_pt2[idx] = va | paging_mmio_flags(1);

    /* halaman lain tetap RW+NX tanpa PCD: atribut cache tidak bocor */
    int plain = 0;
    for (int i = 0; i < 512; i++) {
        if ((uint64_t)i == idx)
            continue;
        if ((g_pt2[i] & PTE_PCD) == 0 && (g_pt2[i] & PTE_NX))
            plain++;
    }
    CHECK_EQ(plain, 511);

    /* alamat fisik itu hanya punya SATU pemetaan di tabel ini */
    int hits = 0;
    for (int i = 0; i < 512; i++)
        if ((g_pt2[i] & PTE_ADDR_MASK) == (va & PTE_ADDR_MASK))
            hits++;
    CHECK_EQ(hits, 1);

    /* setelah entri PD diganti PT, walker melihat entri 4 KiB */
    g_pd_low[3] = ptr(g_pt2) | PTE_P | PTE_RW;
    uint64_t e = paging_walk_entry(g_pml4, va);
    CHECK_EQ(e & PTE_PS, 0);
    CHECK_EQ(e & (PTE_PCD | PTE_PWT), PTE_PCD | PTE_PWT);
    CHECK_EQ(e & PTE_ADDR_MASK, va);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test page table\n\n");

    build_tables();
    test_indices();
    test_walk_2m();
    test_walk_4k();
    test_walk_missing();
    test_collect();
    test_dedupe();
    test_flags_policy();
    test_walk_entry();
    test_split_large();
    test_mmio_flags();
    test_mmio_identity_window();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
