/*
 * WowokOS Next - unit test Physical Memory Manager (N7.1)
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/pmm.h"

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

/*
 * Peta uji:
 *   0x000000 .. 0x09F000  usable   (di bawah 1 MiB -> harus di-reserve)
 *   0x09F000 .. 0x0A0000  reserved
 *   0x100000 .. 0x200000  usable   256 halaman
 *   0x200000 .. 0x210000  kernel    16 halaman
 *   0x210000 .. 0x310000  usable   256 halaman
 *   0x310000 .. 0x320000  reserved  16 halaman
 */
static const wos_memdesc_t g_map[] = {
    { 0x000000, 0x09F000, WOS_MEM_USABLE, 0 },
    { 0x09F000, 0x001000, WOS_MEM_RESERVED, 0 },
    { 0x100000, 0x100000, WOS_MEM_USABLE, 0 },
    { 0x200000, 0x010000, WOS_MEM_KERNEL, 0 },
    { 0x210000, 0x100000, WOS_MEM_USABLE, 0 },
    { 0x310000, 0x010000, WOS_MEM_RESERVED, 0 },
};

#define MAP_COUNT (sizeof(g_map) / sizeof(g_map[0]))
#define TOTAL_PAGES (0x320000ULL / WOS_PAGE_SIZE) /* 800 */
#define USABLE_PAGES 512ULL
#define MAP_BYTES ((TOTAL_PAGES + 3) / 4)

static uint8_t g_bitmap[MAP_BYTES + 64];
static pmm_t g_pmm;

static void reset(void)
{
    memset(g_bitmap, 0xAA, sizeof(g_bitmap));
    memset(&g_pmm, 0, sizeof(g_pmm));
    CHECK(pmm_init(&g_pmm, g_map, MAP_COUNT, g_bitmap, MAP_BYTES));
}

static void test_init_and_stats(void)
{
    printf("[init dan statistik]\n");
    reset();

    CHECK_EQ(g_pmm.pages, TOTAL_PAGES);
    CHECK_EQ(g_pmm.usable_pages, USABLE_PAGES);
    CHECK_EQ(g_pmm.reserved_pages, TOTAL_PAGES - USABLE_PAGES);
    CHECK_EQ(g_pmm.allocated_pages, 0);
    CHECK_EQ(g_pmm.free_pages, USABLE_PAGES);
    CHECK_EQ(g_pmm.limit_bytes, TOTAL_PAGES * WOS_PAGE_SIZE);

    /* area rendah wajib reserved */
    CHECK_EQ(pmm_state(&g_pmm, 0), WOS_PMM_RESERVED);
    CHECK_EQ(pmm_state(&g_pmm, 0x9F000 / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    /* region kernel reserved */
    CHECK_EQ(pmm_state(&g_pmm, 0x200000 / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    /* usable pertama */
    CHECK_EQ(pmm_state(&g_pmm, 0x100000 / WOS_PAGE_SIZE), WOS_PMM_FREE);
}

static void test_alloc_alignment(void)
{
    printf("[alokasi dan alignment]\n");
    reset();

    uint64_t first = pmm_alloc(&g_pmm);
    CHECK_EQ(first, 0x100000);
    CHECK_EQ(first % WOS_PAGE_SIZE, 0);

    uint64_t second = pmm_alloc(&g_pmm);
    CHECK_EQ(second, 0x101000);
    CHECK_EQ(g_pmm.allocated_pages, 2);
    CHECK_EQ(g_pmm.free_pages, USABLE_PAGES - 2);

    CHECK_EQ(pmm_state(&g_pmm, first / WOS_PAGE_SIZE), WOS_PMM_ALLOCATED);
}

static void test_hole_skipped(void)
{
    printf("[lubang reserved dilewati]\n");
    reset();

    /* habiskan 256 halaman pertama (0x100000..0x200000) */
    for (int i = 0; i < 256; i++)
        CHECK(pmm_alloc(&g_pmm) != 0);

    /* halaman berikutnya harus melompati region kernel */
    CHECK_EQ(pmm_alloc(&g_pmm), 0x210000);
}

static void test_free_and_reuse(void)
{
    printf("[free dan pakai ulang]\n");
    reset();

    uint64_t a = pmm_alloc(&g_pmm);
    uint64_t b = pmm_alloc(&g_pmm);
    CHECK(a != 0 && b != 0 && a != b);

    CHECK_EQ(pmm_free(&g_pmm, a, 1), 0);
    CHECK_EQ(g_pmm.allocated_pages, 1);
    CHECK_EQ(pmm_state(&g_pmm, a / WOS_PAGE_SIZE), WOS_PMM_FREE);

    /* next-fit mengembalikan ke halaman yang baru dibebaskan */
    CHECK_EQ(pmm_alloc(&g_pmm), a);
    CHECK_EQ(g_pmm.allocated_pages, 2);
}

static void test_double_free(void)
{
    printf("[double-free]\n");
    reset();

    uint64_t a = pmm_alloc(&g_pmm);
    CHECK_EQ(pmm_free(&g_pmm, a, 1), 0);
    CHECK_EQ(pmm_free(&g_pmm, a, 1), -1);
    CHECK_EQ(g_pmm.allocated_pages, 0);
    CHECK_EQ(g_pmm.free_pages, USABLE_PAGES);

    /* membebaskan halaman reserved juga harus ditolak */
    CHECK_EQ(pmm_free(&g_pmm, 0x200000, 1), -1);
    CHECK_EQ(pmm_free(&g_pmm, 0, 1), -1);
    CHECK_EQ(pmm_free(&g_pmm, 0x100001, 1), -1);
    CHECK_EQ(pmm_free(&g_pmm, 0x100000, 0), -1);
}

static void test_exhaustion(void)
{
    printf("[exhaustion]\n");
    reset();

    uint64_t n = 0;
    uint64_t last = 0;
    while (1) {
        uint64_t a = pmm_alloc(&g_pmm);
        if (a == 0)
            break;
        if (last && a != last + WOS_PAGE_SIZE) {
            /* boleh melompat hanya pada batas region */
            if (!(last == 0x1FF000 && a == 0x210000))
                CHECK(0 && "alokasi tidak berurutan");
        }
        last = a;
        n++;
        if (n > USABLE_PAGES + 10)
            break;
    }
    CHECK_EQ(n, USABLE_PAGES);
    CHECK_EQ(g_pmm.free_pages, 0);
    CHECK_EQ(g_pmm.allocated_pages, USABLE_PAGES);
    CHECK_EQ(pmm_alloc(&g_pmm), 0);

    /* bebaskan satu lalu alokasi harus berhasil lagi */
    CHECK_EQ(pmm_free(&g_pmm, 0x100000, 1), 0);
    CHECK_EQ(pmm_alloc(&g_pmm), 0x100000);
}

static void test_contig(void)
{
    printf("[alokasi kontigu]\n");
    reset();

    uint64_t a = pmm_alloc_contig(&g_pmm, 4);
    CHECK_EQ(a, 0x100000);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(pmm_state(&g_pmm, a / WOS_PAGE_SIZE + (uint64_t)i), WOS_PMM_ALLOCATED);
    CHECK_EQ(g_pmm.allocated_pages, 4);

    /* kontigu tidak boleh melewati batas region */
    reset();
    for (int i = 0; i < 255; i++)
        pmm_alloc(&g_pmm);
    /* tersisa 1 halaman di region pertama -> 2 halaman kontigu harus
     * melompat ke region kedua (0x210000) */
    uint64_t c = pmm_alloc_contig(&g_pmm, 2);
    CHECK_EQ(c, 0x210000);

    /* permintaan melebihi free harus gagal tanpa efek samping */
    uint64_t before = g_pmm.allocated_pages;
    CHECK_EQ(pmm_alloc_contig(&g_pmm, USABLE_PAGES + 1), 0);
    CHECK_EQ(g_pmm.allocated_pages, before);
}

static void test_stats_consistency(void)
{
    printf("[konsistensi statistik]\n");
    reset();

    for (int i = 0; i < 100; i++)
        CHECK(pmm_alloc(&g_pmm) != 0);
    CHECK_EQ(g_pmm.usable_pages + g_pmm.reserved_pages, g_pmm.pages);
    CHECK_EQ(g_pmm.allocated_pages + g_pmm.free_pages, g_pmm.usable_pages);

    for (int i = 0; i < 100; i++)
        ;
    /* bebaskan 40 halaman pertama yang tadi dialokasikan */
    for (int i = 0; i < 40; i++)
        CHECK_EQ(pmm_free(&g_pmm, 0x100000 + (uint64_t)i * WOS_PAGE_SIZE, 1), 0);
    CHECK_EQ(g_pmm.allocated_pages, 60);
    CHECK_EQ(g_pmm.allocated_pages + g_pmm.free_pages, g_pmm.usable_pages);
}

static void test_init_edges(void)
{
    printf("[kondisi batas init]\n");
    pmm_t p;

    CHECK_EQ(pmm_init(&p, g_map, MAP_COUNT, 0, 0), 0);
    CHECK_EQ(pmm_init(&p, 0, 0, g_bitmap, MAP_BYTES), 0);

    /* bitmap terlalu kecil: jumlah halaman dipotong, bukan overflow */
    uint8_t tiny[8]; /* 32 halaman */
    CHECK_EQ(pmm_init(&p, g_map, MAP_COUNT, tiny, sizeof(tiny)), 1);
    CHECK_EQ(p.pages, 32u);
    CHECK_EQ(p.usable_pages, 0u); /* 32 halaman pertama semuanya < 1 MiB */
    CHECK_EQ(pmm_alloc(&p), 0);
}


/* --- N8.4.4.1: pmm_reserve dan descriptor overflow --- */

static void check_invariants(void)
{
    CHECK_EQ(g_pmm.usable_pages + g_pmm.reserved_pages, g_pmm.pages);
    CHECK_EQ(g_pmm.free_pages, g_pmm.usable_pages - g_pmm.allocated_pages);
}

static void test_reserve_basic(void)
{
    printf("[pmm_reserve dasar]\n");
    reset();
    uint64_t free0 = g_pmm.free_pages, usable0 = g_pmm.usable_pages;
    uint64_t res0 = g_pmm.reserved_pages;

    CHECK_EQ(pmm_reserve(&g_pmm, 0x100000, WOS_PAGE_SIZE), 1);
    CHECK_EQ(pmm_state(&g_pmm, 0x100000 / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    CHECK_EQ(g_pmm.free_pages, free0 - 1);
    CHECK_EQ(g_pmm.usable_pages, usable0 - 1);
    CHECK_EQ(g_pmm.reserved_pages, res0 + 1);
    check_invariants();

    /* multi-halaman */
    CHECK_EQ(pmm_reserve(&g_pmm, 0x101000, 4 * WOS_PAGE_SIZE), 1);
    CHECK_EQ(g_pmm.free_pages, free0 - 5);
    check_invariants();

    /* pmm_alloc tidak pernah mengembalikan halaman yang direservasi */
    for (int i = 0; i < 32; i++) {
        uint64_t a = pmm_alloc(&g_pmm);
        CHECK(a != 0);
        if (a >= 0x100000 && a < 0x105000)
            CHECK(0);
    }
}

static void test_reserve_idempotent(void)
{
    printf("[pmm_reserve idempoten]\n");
    reset();
    CHECK_EQ(pmm_reserve(&g_pmm, 0x100000, 2 * WOS_PAGE_SIZE), 1);
    uint64_t free1 = g_pmm.free_pages, usable1 = g_pmm.usable_pages;
    uint64_t res1 = g_pmm.reserved_pages;
    CHECK_EQ(pmm_reserve(&g_pmm, 0x100000, 2 * WOS_PAGE_SIZE), 1);
    CHECK_EQ(g_pmm.free_pages, free1);
    CHECK_EQ(g_pmm.usable_pages, usable1);
    CHECK_EQ(g_pmm.reserved_pages, res1);
    check_invariants();
}

static void test_reserve_overlap_states(void)
{
    printf("[pmm_reserve overlap FREE/RESERVED]\n");
    reset();
    /* 0x09F000 reserved; 0x0A0000.. belum dicakup; 0x100000 free */
    CHECK_EQ(pmm_reserve(&g_pmm, 0x100000, 2 * WOS_PAGE_SIZE), 1);
    /* rentang campuran: 1 halaman sudah RESERVED + 1 FREE */
    uint64_t free0 = g_pmm.free_pages;
    CHECK_EQ(pmm_reserve(&g_pmm, 0x101000, 2 * WOS_PAGE_SIZE), 1);
    CHECK_EQ(g_pmm.free_pages, free0 - 1);
    check_invariants();
}

static void test_reserve_rejects_allocated(void)
{
    printf("[pmm_reserve menolak ALLOCATED]\n");
    reset();
    /* sisakan wilayah 0x210000.. bebas agar tetangga halaman juga FREE */
    CHECK_EQ(pmm_reserve(&g_pmm, 0x100000, 0x110000), 1);
    uint64_t a0 = pmm_alloc(&g_pmm);
    uint64_t a1 = pmm_alloc(&g_pmm);
    uint64_t a2 = pmm_alloc(&g_pmm);
    CHECK_EQ(a0, 0x210000ULL);
    CHECK_EQ(a1, 0x211000ULL);
    CHECK_EQ(a2, 0x212000ULL);
    uint64_t free0 = g_pmm.free_pages, usable0 = g_pmm.usable_pages;
    uint64_t res0 = g_pmm.reserved_pages;

    /* ALLOCATED di awal, tengah, akhir rentang */
    CHECK_EQ(pmm_reserve(&g_pmm, a0, 3 * WOS_PAGE_SIZE), 0);
    CHECK_EQ(pmm_reserve(&g_pmm, a1, WOS_PAGE_SIZE), 0);
    CHECK_EQ(pmm_reserve(&g_pmm, a2, WOS_PAGE_SIZE), 0);
    CHECK_EQ(g_pmm.free_pages, free0);
    CHECK_EQ(g_pmm.usable_pages, usable0);
    CHECK_EQ(g_pmm.reserved_pages, res0);
    CHECK_EQ(pmm_state(&g_pmm, a0 / WOS_PAGE_SIZE), WOS_PMM_ALLOCATED);
    CHECK_EQ(pmm_state(&g_pmm, 0x213000 / WOS_PAGE_SIZE), WOS_PMM_FREE);
    check_invariants();

    /* campuran ALLOCATED + FREE: tidak boleh ada mutasi parsial */
    CHECK_EQ(pmm_reserve(&g_pmm, a2, 2 * WOS_PAGE_SIZE), 0);
    CHECK_EQ(g_pmm.free_pages, free0);
    CHECK_EQ(pmm_state(&g_pmm, 0x213000 / WOS_PAGE_SIZE), WOS_PMM_FREE);
    check_invariants();
}

static void test_reserve_overflow_and_rounding(void)
{
    printf("[pmm_reserve overflow dan pembulatan]\n");
    reset();
    uint64_t free0 = g_pmm.free_pages;
    CHECK_EQ(pmm_reserve(&g_pmm, 0xFFFFFFFFFFFFF000ULL, 0x2000), 0);
    CHECK_EQ(g_pmm.free_pages, free0);

    /* tidak selaras: dibulatkan keluar ke 2 halaman */
    CHECK_EQ(pmm_reserve(&g_pmm, 0x100800, 0x1000), 1);
    CHECK_EQ(pmm_state(&g_pmm, 0x100000 / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    CHECK_EQ(pmm_state(&g_pmm, 0x101000 / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    CHECK_EQ(g_pmm.free_pages, free0 - 2);

    /* melewati p->pages: dipotong, tidak menulis di luar bitmap */
    uint64_t free1 = g_pmm.free_pages;
    CHECK_EQ(pmm_reserve(&g_pmm, g_pmm.pages * WOS_PAGE_SIZE - WOS_PAGE_SIZE, 4 * WOS_PAGE_SIZE), 1);
    CHECK_EQ(g_pmm.free_pages, free1); /* halaman terakhir sudah reserved */
    check_invariants();
}

static void test_descriptor_overflow(void)
{
    printf("[descriptor overflow dan invalid_desc]\n");
    static const wos_memdesc_t bad[] = {
        { 0x100000, 0x100000, WOS_MEM_USABLE, 0 },
        { 0xFFFFFFFFFFFFF000ULL, 0x2000, WOS_MEM_USABLE, 0 }, /* base+length overflow */
        { 0x210000, 0x100000, WOS_MEM_USABLE, 0 },
    };
    memset(g_bitmap, 0xAA, sizeof(g_bitmap));
    memset(&g_pmm, 0, sizeof(g_pmm));
    CHECK(pmm_init(&g_pmm, bad, 3, g_bitmap, MAP_BYTES));
    CHECK_EQ(g_pmm.invalid_desc, 1);
    CHECK_EQ(g_pmm.pages, 0x310000ULL / WOS_PAGE_SIZE);
    /* halaman yang tidak terkait descriptor valid tetap RESERVED */
    CHECK_EQ(pmm_state(&g_pmm, 0x220000 / WOS_PAGE_SIZE), WOS_PMM_FREE);
    CHECK_EQ(pmm_state(&g_pmm, 0x310000 / WOS_PAGE_SIZE - 1), WOS_PMM_FREE);
    CHECK_EQ(pmm_state(&g_pmm, 0x100000 / WOS_PAGE_SIZE - 1), WOS_PMM_RESERVED);
    check_invariants();
}

static void test_pages_round_up(void)
{
    printf("[pmm_init pembulatan pages ke atas]\n");
    static const wos_memdesc_t m[] = {
        { 0x100000, 0x1500, WOS_MEM_USABLE, 0 }, /* limit 0x101500 -> 0x102 halaman */
    };
    memset(g_bitmap, 0xAA, sizeof(g_bitmap));
    memset(&g_pmm, 0, sizeof(g_pmm));
    CHECK(pmm_init(&g_pmm, m, 1, g_bitmap, MAP_BYTES));
    CHECK_EQ(g_pmm.pages, 0x102ULL);
    CHECK_EQ(g_pmm.limit_bytes, 0x102ULL * WOS_PAGE_SIZE);
    CHECK_EQ(pmm_state(&g_pmm, 0x101), WOS_PMM_FREE);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test PMM\n\n");

    test_init_and_stats();
    test_alloc_alignment();
    test_hole_skipped();
    test_free_and_reuse();
    test_double_free();
    test_exhaustion();
    test_contig();
    test_stats_consistency();
    test_init_edges();
    test_reserve_basic();
    test_reserve_idempotent();
    test_reserve_overlap_states();
    test_reserve_rejects_allocated();
    test_reserve_overflow_and_rounding();
    test_descriptor_overflow();
    test_pages_round_up();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
