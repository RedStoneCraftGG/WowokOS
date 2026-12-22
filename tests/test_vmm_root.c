/*
 * WowokOS Next - unit test pemetaan berakar (N8.4.3.2)
 *
 * HOST test. Yang dibuktikan: primitif pemetaan yang menerima root eksplisit
 * hanya menyentuh root itu, memvalidasi masukannya, dan membersihkan subtree
 * bila alokasi gagal.
 *
 * "Root" di sini adalah alamat FISIK PML4 yang, pada host, berupa alamat di
 * arena statis - simulasi identity map PML4[0]. TIDAK ada CR3 dan TIDAK ada
 * TLB di host, sehingga test ini tidak membuktikan perilaku perangkat keras.
 * Itu dibuktikan di QEMU (vmm_demo_root).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"

#define PAGE 4096ULL
#define ARENA_PAGES 64

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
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

/* ---------------------------- arena fisik ---------------------------- */

static uint8_t g_arena[ARENA_PAGES * PAGE] __attribute__((aligned(4096)));
static uint8_t g_used[ARENA_PAGES];
static int g_live;
static int g_bad_release;
static int g_double_free;

/* Kontrol kegagalan alokasi: bila g_fail_after >= 0, hanya g_allocs_left
 * alokasi berikutnya yang berhasil. */
static int g_fail_after = -1;
static int g_allocs_left;

static void arena_reset(void)
{
    memset(g_used, 0, sizeof(g_used));
    g_live = 0;
    g_bad_release = 0;
    g_double_free = 0;
    g_fail_after = -1;
    g_allocs_left = 0;
    memset(g_arena, 0, sizeof(g_arena));
}

static uint64_t arena_alloc(void *ctx)
{
    (void)ctx;
    if (g_fail_after >= 0) {
        if (g_allocs_left == 0)
            return 0;
        g_allocs_left--;
    }
    for (int i = 0; i < ARENA_PAGES; i++) {
        if (!g_used[i]) {
            g_used[i] = 1;
            g_live++;
            return (uint64_t)(uintptr_t)(g_arena + (size_t)i * PAGE);
        }
    }
    return 0;
}

static void arena_release(void *ctx, uint64_t page)
{
    (void)ctx;
    uintptr_t base = (uintptr_t)g_arena;
    if (page < base || page - base >= (uintptr_t)sizeof(g_arena) ||
        ((page - base) % PAGE) != 0) {
        g_bad_release++;
        return;
    }
    size_t i = (size_t)((page - base) / PAGE);
    if (!g_used[i]) {
        g_double_free++;
        return;
    }
    g_used[i] = 0;
    g_live--;
}

static const paging_alloc_t g_al = {arena_alloc, arena_release, 0};

static uint64_t make_root(void)
{
    uint64_t r = arena_alloc(0);
    if (r != 0)
        memset((void *)(uintptr_t)r, 0, PAGE);
    return r;
}

static uint64_t make_page(uint64_t marker)
{
    uint64_t p = arena_alloc(0);
    if (p != 0) {
        memset((void *)(uintptr_t)p, 0, PAGE);
        *(uint64_t *)(uintptr_t)p = marker;
    }
    return p;
}

/* VA di PML4[2] (2^40), wilayah yang disediakan untuk user space nanti. */
#define VA0 0x0000010000000000ULL
#define VA1 (VA0 + PAGE)
#define VA2 (VA0 + 2 * PAGE)

/* ------------------------------ test -------------------------------- */

static void test_map_into_foreign_root(void)
{
    arena_reset();
    uint64_t root = make_root();
    uint64_t data = make_page(0x1122334455667788ULL);
    CHECK(root != 0 && data != 0);

    int live0 = g_live;
    uint64_t tables = 0;
    CHECK_EQ(paging_map4k_into(root, VA0, data, PTE_P | PTE_RW | PTE_NX, &g_al, &tables), 1);
    CHECK_EQ(tables, 3);              /* PDPT + PD + PT */
    CHECK_EQ(g_live, live0 + 3);      /* hanya halaman tabel baru */

    uint64_t pa = 0;
    uint64_t fl = 0;
    CHECK_EQ(paging_walk_root(root, VA0, &pa, &fl), 1);
    CHECK_EQ(pa, data);
    CHECK_EQ(fl & PTE_P, PTE_P);
    CHECK_EQ(fl & PTE_RW, PTE_RW);
    CHECK_EQ(fl & PTE_NX, PTE_NX);
    CHECK_EQ(fl & PTE_US, 0u);

    /* Halaman data benar-benar dapat dibaca lewat alamat fisiknya. */
    CHECK_EQ(*(uint64_t *)(uintptr_t)pa, 0x1122334455667788ULL);
}

static void test_active_root_untouched(void)
{
    arena_reset();
    /* "root aktif" disimulasikan sebagai root ketiga yang tidak boleh berubah. */
    uint64_t active = make_root();
    uint64_t other = make_root();
    uint64_t data = make_page(0xAA);
    CHECK(active != 0 && other != 0 && data != 0);

    static uint8_t snapshot[PAGE];
    memcpy(snapshot, (void *)(uintptr_t)active, PAGE);

    uint64_t tables = 0;
    CHECK_EQ(paging_map4k_into(other, VA0, data, PTE_P | PTE_RW, &g_al, &tables), 1);

    /* Root lain tidak tersentuh sedikit pun. */
    CHECK_EQ(memcmp(snapshot, (void *)(uintptr_t)active, PAGE), 0);
    uint64_t dummy = 0;
    CHECK_EQ(paging_walk_root(active, VA0, &dummy, 0), 0);

    /* Kontrol negatif: assertion di atas tidak hampa. Memetakan ke root
     * "aktif" MEMANG mengubahnya, jadi perbandingan memcmp punya gigi. */
    CHECK_EQ(paging_map4k_into(active, VA0, data, PTE_P | PTE_RW, &g_al, &tables), 1);
    CHECK(memcmp(snapshot, (void *)(uintptr_t)active, PAGE) != 0);
    CHECK_EQ(paging_walk_root(active, VA0, &dummy, 0), 1);
}

static void test_two_roots_isolated(void)
{
    arena_reset();
    uint64_t a = make_root();
    uint64_t b = make_root();
    uint64_t pa = make_page(0x1);
    uint64_t pb = make_page(0x2);
    CHECK(a != 0 && b != 0 && pa != 0 && pb != 0);

    uint64_t t = 0;
    CHECK_EQ(paging_map4k_into(a, VA0, pa, PTE_P | PTE_RW, &g_al, &t), 1);
    CHECK_EQ(paging_map4k_into(b, VA1, pb, PTE_P | PTE_RW, &g_al, &t), 1);

    uint64_t got = 0;
    CHECK_EQ(paging_walk_root(a, VA0, &got, 0), 1);
    CHECK_EQ(got, pa);
    CHECK_EQ(paging_walk_root(a, VA1, &got, 0), 0); /* VA1 bukan milik a */

    CHECK_EQ(paging_walk_root(b, VA1, &got, 0), 1);
    CHECK_EQ(got, pb);
    CHECK_EQ(paging_walk_root(b, VA0, &got, 0), 0); /* VA0 bukan milik b */

    /* Unmap pada a tidak mempengaruhi b. */
    CHECK_EQ(paging_unmap4k_into(a, VA0), 1);
    CHECK_EQ(paging_walk_root(b, VA1, &got, 0), 1);
    CHECK_EQ(got, pb);
}

static void test_invalid_inputs(void)
{
    arena_reset();
    uint64_t root = make_root();
    uint64_t data = make_page(0x55);
    uint64_t t = 0;

    /* Root tidak sah. */
    CHECK_EQ(paging_map4k_into(0, VA0, data, PTE_P, &g_al, &t), 0);
    CHECK_EQ(paging_map4k_into(root + 8, VA0, data, PTE_P, &g_al, &t), 0);

    /* Ketidakselarasan. */
    CHECK_EQ(paging_map4k_into(root, VA0 + 8, data, PTE_P, &g_al, &t), 0);
    CHECK_EQ(paging_map4k_into(root, VA0, data + 8, PTE_P, &g_al, &t), 0);

    /* VA tidak kanonik (bit 47..63 tidak seragam). */
    CHECK_EQ(paging_map4k_into(root, 0x0000800000000000ULL, data, PTE_P, &g_al, &t), 0);
    CHECK_EQ(paging_va_canonical(0x0000800000000000ULL), 0);
    CHECK_EQ(paging_va_canonical(0xFFFF800000000000ULL), 1);
    CHECK_EQ(paging_va_canonical(VA0), 1);

    /* Flags tidak sah. */
    CHECK_EQ(paging_map4k_into(root, VA0, data, 0, &g_al, &t), 0);          /* tanpa P */
    CHECK_EQ(paging_map4k_into(root, VA0, data, PTE_P | PTE_US, &g_al, &t), 0); /* user */

    /* Alokator tidak lengkap. */
    CHECK_EQ(paging_map4k_into(root, VA0, data, PTE_P, 0, &t), 0);

    /* Tidak ada yang terpublikasi dan tidak ada halaman bocor. */
    int live0 = g_live;
    CHECK_EQ(paging_walk_root(root, VA0, 0, 0), 0);
    CHECK_EQ(g_live, live0);
}

static void test_conflict_rejected(void)
{
    arena_reset();
    uint64_t root = make_root();
    uint64_t d1 = make_page(0x1);
    uint64_t d2 = make_page(0x2);
    uint64_t t = 0;

    CHECK_EQ(paging_map4k_into(root, VA0, d1, PTE_P | PTE_RW, &g_al, &t), 1);
    int live0 = g_live;

    /* Pemetaan kedua pada VA yang sama ditolak dan tidak menimpa. */
    CHECK_EQ(paging_map4k_into(root, VA0, d2, PTE_P | PTE_RW, &g_al, &t), 0);
    CHECK_EQ(g_live, live0);

    uint64_t got = 0;
    CHECK_EQ(paging_walk_root(root, VA0, &got, 0), 1);
    CHECK_EQ(got, d1);
}

static void test_alloc_failure_rolls_back(void)
{
    for (int allow = 0; allow <= 2; allow++) {
        arena_reset();
        uint64_t root = make_root();
        uint64_t data = make_page(0x77);
        CHECK(root != 0 && data != 0);

        int live0 = g_live;
        g_fail_after = 0;
        g_allocs_left = allow;

        uint64_t t = 0;
        CHECK_EQ(paging_map4k_into(root, VA0, data, PTE_P | PTE_RW, &g_al, &t), 0);
        CHECK_EQ(t, 0);

        /* Tidak ada subtree setengah jadi dan tidak ada halaman tabel bocor. */
        CHECK_EQ(paging_walk_root(root, VA0, 0, 0), 0);
        CHECK_EQ(*(uint64_t *)(uintptr_t)root, 0); /* entri PML4[2] kosong */
        CHECK_EQ(g_live, live0);
        CHECK_EQ(g_double_free, 0);
        CHECK_EQ(g_bad_release, 0);

        g_fail_after = -1;
    }
}

static void test_unmap(void)
{
    arena_reset();
    uint64_t root = make_root();
    uint64_t data = make_page(0x99);
    uint64_t t = 0;

    CHECK_EQ(paging_map4k_into(root, VA0, data, PTE_P | PTE_RW, &g_al, &t), 1);
    int live0 = g_live;

    CHECK_EQ(paging_unmap4k_into(root, VA0), 1);
    CHECK_EQ(paging_walk_root(root, VA0, 0, 0), 0);

    /* Tidak ada halaman yang dibebaskan: kepemilikan data/tabel tidak dapat
     * dibuktikan dari struktur page table. */
    CHECK_EQ(g_live, live0);
    CHECK_EQ(g_double_free, 0);

    /* Unmap kedua: tidak ada entri. */
    CHECK_EQ(paging_unmap4k_into(root, VA0), 0);

    /* VA yang tidak pernah dipetakan. */
    CHECK_EQ(paging_unmap4k_into(root, VA2), 0);

    /* Root tidak sah. */
    CHECK_EQ(paging_unmap4k_into(0, VA0), 0);
    CHECK_EQ(paging_unmap4k_into(root + 4, VA0), 0);
}

static void test_map_many_pages(void)
{
    arena_reset();
    uint64_t root = make_root();
    uint64_t d0 = make_page(0x1);
    uint64_t d1 = make_page(0x2);
    uint64_t d2 = make_page(0x3);
    uint64_t t = 0;

    CHECK_EQ(paging_map4k_into(root, VA0, d0, PTE_P | PTE_RW, &g_al, &t), 1);
    CHECK_EQ(t, 3);
    CHECK_EQ(paging_map4k_into(root, VA1, d1, PTE_P | PTE_RW, &g_al, &t), 1);
    CHECK_EQ(t, 0); /* PDPT/PD/PT sudah ada */
    CHECK_EQ(paging_map4k_into(root, VA2, d2, PTE_P | PTE_RW, &g_al, &t), 1);
    CHECK_EQ(t, 0);

    uint64_t got = 0;
    CHECK_EQ(paging_walk_root(root, VA0, &got, 0), 1);
    CHECK_EQ(got, d0);
    CHECK_EQ(paging_walk_root(root, VA1, &got, 0), 1);
    CHECK_EQ(got, d1);
    CHECK_EQ(paging_walk_root(root, VA2, &got, 0), 1);
    CHECK_EQ(got, d2);
}


/* Resolver identitas host: alamat fisik simulasi == pointer host. */
static int test_identity_resolve(void *ctx, uint64_t pa, void **out)
{
    (void)ctx;
    if (out == 0)
        return 0;
    *out = (void *)(uintptr_t)pa;
    return 1;
}

int main(void)
{
    paging_set_resolver(test_identity_resolve, 0);
    test_map_into_foreign_root();
    test_active_root_untouched();
    test_two_roots_isolated();
    test_invalid_inputs();
    test_conflict_rejected();
    test_alloc_failure_rolls_back();
    test_unmap();
    test_map_many_pages();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
