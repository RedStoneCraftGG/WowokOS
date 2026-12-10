/*
 * WowokOS Next - unit test address space (N8.4.3.3)
 *
 * HOST test. Yang dibuktikan: pembuatan transaksional, isolasi tabel privat,
 * penghancuran yang hanya membebaskan halaman tabel milik address space itu,
 * dan penolakan root kernel/aktif.
 *
 * "Alamat fisik" di sini adalah alamat di arena statis - simulasi identity
 * map PML4[0]. Tidak ada CR3 dan tidak ada TLB di host; perilaku perangkat
 * keras dibuktikan di QEMU (aspace_demo).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/aspace.h"
#include "wos/paging.h"

#define PAGE 4096ULL
#define ARENA_PAGES 128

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
static int g_fail_alloc;
static int g_double_free;
static int g_bad_release;

static int idx_of(uint64_t page)
{
    uintptr_t base = (uintptr_t)g_arena;
    if (page < base || page - base >= (uintptr_t)sizeof(g_arena))
        return -1;
    if (((page - base) % PAGE) != 0)
        return -1;
    return (int)((page - base) / PAGE);
}

static uint64_t arena_alloc(void *ctx)
{
    (void)ctx;
    if (g_fail_alloc)
        return 0;
    for (int i = 0; i < ARENA_PAGES; i++) {
        if (!g_used[i]) {
            g_used[i] = 1;
            g_live++;
            memset(g_arena + (size_t)i * PAGE, 0, PAGE);
            return (uint64_t)(uintptr_t)(g_arena + (size_t)i * PAGE);
        }
    }
    return 0;
}

static void arena_release(void *ctx, uint64_t page)
{
    (void)ctx;
    int i = idx_of(page);
    if (i < 0) {
        g_bad_release++;
        return;
    }
    if (!g_used[i]) {
        g_double_free++;
        return;
    }
    g_used[i] = 0;
    g_live--;
}

static const paging_alloc_t g_al = {arena_alloc, arena_release, 0};

static int page_used(uint64_t page)
{
    int i = idx_of(page);
    return (i >= 0) ? (int)g_used[i] : 0;
}

/* IRQ shim untuk modul aspace. */
static int g_if = 1;
uint64_t aspace_test_irq_save(void)
{
    uint64_t f = (uint64_t)(g_if & 1);
    g_if = 0;
    return f;
}
void aspace_test_irq_restore(uint64_t flags)
{
    g_if = (int)(flags & 1u);
}

/* ------------------------- root kernel sintetis ---------------------- */

static uint64_t g_kroot;
static uint64_t g_shared_low;  /* PDPT identity */
static uint64_t g_shared_high; /* PDPT kernel */

static void build_kernel_root(void)
{
    g_kroot = arena_alloc(0);
    g_shared_low = arena_alloc(0);
    g_shared_high = arena_alloc(0);
    uint64_t *l4 = (uint64_t *)(uintptr_t)g_kroot;
    l4[0] = g_shared_low | PTE_P | PTE_RW;
    l4[511] = g_shared_high | PTE_P | PTE_RW;
    /* Isi sesuatu di subtree bersama supaya "tidak dibebaskan" dapat diuji. */
    uint64_t *pdpt = (uint64_t *)(uintptr_t)g_shared_high;
    pdpt[510] = arena_alloc(0) | PTE_P | PTE_RW;
}

static void env_reset(void)
{
    memset(g_used, 0, sizeof(g_used));
    g_live = 0;
    g_fail_alloc = 0;
    g_double_free = 0;
    g_bad_release = 0;
    g_if = 1;
    aspace_test_reset();
    build_kernel_root();
    aspace_test_init(&g_al, g_kroot, g_kroot);
}

#define VA0 0x0000010000000000ULL
#define VA1 (VA0 + PAGE)

static uint64_t make_data_page(uint64_t marker)
{
    uint64_t p = arena_alloc(0);
    if (p != 0)
        *(uint64_t *)(uintptr_t)p = marker;
    return p;
}

/* ------------------------------ create ------------------------------- */

static void test_create_basic(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(a.valid, 1u);
    CHECK_EQ(a.permanent, 0u);
    CHECK(a.root_phys != 0);
    CHECK_EQ(a.root_phys & 0xFFFULL, 0u);
    CHECK(a.root_phys != g_kroot);
    CHECK_EQ(g_live, live0 + 1); /* hanya satu halaman root */

    const uint64_t *al4 = (const uint64_t *)(uintptr_t)a.root_phys;
    const uint64_t *kl4 = (const uint64_t *)(uintptr_t)g_kroot;
    CHECK_EQ(al4[0], kl4[0]);   /* subtree bersama: referensi yang sama */
    CHECK_EQ(al4[511], kl4[511]);
    CHECK_EQ(al4[1], 0u);       /* PML4[1] dicadangkan */
    for (uint32_t i = 2; i < 511; i++)
        CHECK_EQ(al4[i], 0u);   /* privat mulai kosong */
    CHECK_EQ(al4[0] & PTE_US, 0u);
    CHECK_EQ(al4[511] & PTE_US, 0u);

    CHECK_EQ(aspace_is_valid(&a), 1);
    CHECK_EQ(aspace_private_tables(a.root_phys), 1u); /* root saja */
}

static void test_create_multiple(void)
{
    env_reset();
    aspace_t a, b, c;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(aspace_create(&b), 1);
    CHECK_EQ(aspace_create(&c), 1);
    CHECK(a.root_phys != b.root_phys);
    CHECK(b.root_phys != c.root_phys);
    CHECK(a.root_phys != c.root_phys);
    CHECK(a.root_phys != g_kroot && b.root_phys != g_kroot);

    /* Setiap root menyalin entri bersama yang sama. */
    const uint64_t *al4 = (const uint64_t *)(uintptr_t)a.root_phys;
    const uint64_t *bl4 = (const uint64_t *)(uintptr_t)b.root_phys;
    CHECK_EQ(al4[0], bl4[0]);
    CHECK_EQ(al4[511], bl4[511]);
}

static void test_create_alloc_failure(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    memset(&a, 0xAA, sizeof(a)); /* pastikan di-reset, bukan dibiarkan */
    g_fail_alloc = 1;
    CHECK_EQ(aspace_create(&a), 0);
    CHECK_EQ(a.valid, 0u);
    CHECK_EQ(a.root_phys, 0u);
    CHECK_EQ(g_live, live0); /* tidak ada kebocoran */
    CHECK_EQ(aspace_is_valid(&a), 0);

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK(st.rejected >= 1);
}

/* ----------------------------- isolasi ------------------------------- */

static void test_isolation(void)
{
    env_reset();
    aspace_t a, b;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(aspace_create(&b), 1);

    uint64_t data = make_data_page(0xCAFEBABEULL);
    CHECK(data != 0);

    static uint8_t snap_b[PAGE];
    static uint8_t snap_k[PAGE];
    memcpy(snap_b, (void *)(uintptr_t)b.root_phys, PAGE);
    memcpy(snap_k, (void *)(uintptr_t)g_kroot, PAGE);

    uint64_t tables = 0;
    CHECK_EQ(paging_map4k_into(a.root_phys, VA0, data, PTE_P | PTE_RW, &g_al, &tables), 1);
    CHECK_EQ(tables, 3);

    /* B dan root kernel tidak tersentuh. */
    CHECK_EQ(memcmp(snap_b, (void *)(uintptr_t)b.root_phys, PAGE), 0);
    CHECK_EQ(memcmp(snap_k, (void *)(uintptr_t)g_kroot, PAGE), 0);
    CHECK_EQ(paging_walk_root(b.root_phys, VA0, 0, 0), 0);
    CHECK_EQ(paging_walk_root(g_kroot, VA0, 0, 0), 0);

    uint64_t pa = 0;
    CHECK_EQ(paging_walk_root(a.root_phys, VA0, &pa, 0), 1);
    CHECK_EQ(pa, data);

    /* Entri bersama tetap identik di kedua root. */
    const uint64_t *al4 = (const uint64_t *)(uintptr_t)a.root_phys;
    const uint64_t *bl4 = (const uint64_t *)(uintptr_t)b.root_phys;
    CHECK_EQ(al4[0], bl4[0]);
    CHECK_EQ(al4[511], bl4[511]);
}

/* --------------------------- penghancuran ---------------------------- */

static void test_destroy_inactive(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);

    uint64_t data = make_data_page(0x1234ULL);
    uint64_t tables = 0;
    CHECK_EQ(paging_map4k_into(a.root_phys, VA0, data, PTE_P | PTE_RW, &g_al, &tables), 1);
    CHECK_EQ(tables, 3);
    CHECK_EQ(aspace_private_tables(a.root_phys), 4u); /* root+pdpt+pd+pt */

    int live_mapped = g_live;
    CHECK_EQ(live_mapped, live0 + 1 + 3 + 1); /* root, tabel, data */

    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(a.valid, 0u);
    CHECK_EQ(a.root_phys, 0u);

    /* Root, PDPT, PD, PT dikembalikan; halaman data TIDAK. */
    CHECK_EQ(g_live, live0 + 1);
    CHECK_EQ(page_used(data), 1);

    /* Subtree bersama masih hidup dan masih dipakai root kernel. */
    CHECK_EQ(page_used(g_shared_low), 1);
    CHECK_EQ(page_used(g_shared_high), 1);
    CHECK_EQ(aspace_kernel()->valid, 1u);
    CHECK_EQ(aspace_is_valid(aspace_kernel()), 1);

    CHECK_EQ(g_double_free, 0);
    CHECK_EQ(g_bad_release, 0);

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK_EQ(st.destroyed, 1u);
    CHECK_EQ(st.tables_freed, 4u); /* root + 3 tabel */
}

static void test_destroy_rejections(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);

    /* Root kernel tidak boleh dihancurkan. */
    aspace_t k = *aspace_kernel();
    CHECK_EQ(aspace_destroy(&k), 0);
    CHECK_EQ(aspace_kernel()->valid, 1u);
    CHECK_EQ(page_used(g_kroot), 1);

    /* Root aktif tidak boleh dihancurkan. */
    aspace_test_set_active(a.root_phys);
    int live0 = g_live;
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(a.valid, 1u);
    CHECK_EQ(g_live, live0);

    /* Setelah tidak aktif lagi, boleh. */
    aspace_test_set_active(g_kroot);
    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(a.valid, 0u);

    /* Penghancuran ganda ditolak. */
    CHECK_EQ(aspace_destroy(&a), 0);

    /* Objek tidak valid / asing. */
    aspace_t z;
    memset(&z, 0, sizeof(z));
    CHECK_EQ(aspace_destroy(&z), 0);
    CHECK_EQ(aspace_destroy(0), 0);

    aspace_t bogus;
    bogus.root_phys = 0x12345678ULL; /* tidak selaras */
    bogus.valid = 1;
    bogus.permanent = 0;
    CHECK_EQ(aspace_destroy(&bogus), 0);

    /* Klaim permanent dengan root lain ditolak. */
    aspace_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.root_phys = g_shared_low;
    fake.valid = 1;
    fake.permanent = 1;
    CHECK_EQ(aspace_destroy(&fake), 0);
    CHECK_EQ(page_used(g_shared_low), 1);
}

static void test_destroy_malformed(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t *l4 = (uint64_t *)(uintptr_t)a.root_phys;

    /* Entri privat dengan alamat tidak selaras: malformed. */
    l4[3] = PTE_P | 0x123ULL;

    int live1 = g_live;
    CHECK_EQ(aspace_destroy(&a), 0);   /* gagal, bukan membebaskan asal-asalan */
    CHECK_EQ(a.valid, 1u);             /* objek tetap seperti semula */
    CHECK_EQ(g_live, live1);           /* tidak ada halaman dibebaskan */
    CHECK_EQ(page_used(g_shared_low), 1);
    CHECK_EQ(page_used(g_shared_high), 1);

    /* Perbaiki, lalu penghancuran berhasil. */
    l4[3] = 0;
    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(g_live, live0);
}

static void test_destroy_malformed_reserved_slot(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);

    /* PML4[1] dicadangkan; mengisinya adalah struktur tidak sah. */
    uint64_t *l4 = (uint64_t *)(uintptr_t)a.root_phys;
    l4[1] = g_shared_low | PTE_P | PTE_RW;

    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(page_used(g_shared_low), 1); /* subtree bersama tidak disentuh */

    l4[1] = 0;
    CHECK_EQ(aspace_destroy(&a), 1);
}

static void test_destroy_many_private_tables(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);

    /* Beberapa VA di PDPT/PD berbeda -> beberapa tabel privat. */
    uint64_t d[4];
    for (int i = 0; i < 4; i++) {
        d[i] = make_data_page((uint64_t)(i + 1));
        uint64_t t = 0;
        uint64_t va = VA0 + (uint64_t)i * 0x200000ULL; /* PD entry berbeda */
        CHECK_EQ(paging_map4k_into(a.root_phys, va, d[i], PTE_P | PTE_RW, &g_al, &t), 1);
    }
    /* 1 root + 1 PDPT + 1 PD + 4 PT */
    CHECK_EQ(aspace_private_tables(a.root_phys), 7u);

    CHECK_EQ(aspace_destroy(&a), 1);
    /* Hanya 4 halaman data yang tersisa di atas baseline. */
    CHECK_EQ(g_live, live0 + 4);
    for (int i = 0; i < 4; i++)
        CHECK_EQ(page_used(d[i]), 1);
    CHECK_EQ(g_double_free, 0);
}

static void test_stress_create_destroy(void)
{
    env_reset();
    int live0 = g_live;

    for (int i = 0; i < 32; i++) {
        aspace_t a;
        CHECK_EQ(aspace_create(&a), 1);
        uint64_t data = make_data_page((uint64_t)i);
        uint64_t t = 0;
        CHECK_EQ(paging_map4k_into(a.root_phys, VA0, data, PTE_P | PTE_RW, &g_al, &t), 1);
        CHECK_EQ(aspace_destroy(&a), 1);
        (void)arena_release(0, data); /* data milik test, bukan aspace */
    }
    CHECK_EQ(g_live, live0);
    CHECK_EQ(g_double_free, 0);
    CHECK_EQ(g_bad_release, 0);

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK_EQ(st.created, 32u);
    CHECK_EQ(st.destroyed, 32u);
}

/* ------------------------- kontrol negatif --------------------------- */

/*
 * Bukti bahwa "halaman data tidak dibebaskan" bukan assertion hampa:
 * membebaskannya secara manual memang menurunkan hitungan halaman hidup.
 */
static void test_negative_data_page_would_be_freed(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t data = make_data_page(0x55);
    uint64_t t = 0;
    CHECK_EQ(paging_map4k_into(a.root_phys, VA0, data, PTE_P | PTE_RW, &g_al, &t), 1);

    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(page_used(data), 1); /* masih hidup */

    int live0 = g_live;
    arena_release(0, data);       /* bila aspace salah membebaskan, ini akan... */
    CHECK_EQ(g_live, live0 - 1);  /* ...membuat hitungan turun lebih awal */
    CHECK_EQ(g_double_free, 0);
}

/*
 * Bukti bahwa subtree bersama tidak dibebaskan: halaman PDPT bersama tetap
 * ditandai terpakai setelah destroy, dan root kernel masih dapat ditelusuri.
 */
static void test_negative_shared_tables_survive(void)
{
    env_reset();
    aspace_t a, b;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(aspace_create(&b), 1);
    CHECK_EQ(aspace_destroy(&a), 1);

    CHECK_EQ(page_used(g_shared_low), 1);
    CHECK_EQ(page_used(g_shared_high), 1);

    /* Root lain masih memakai tabel bersama yang sama. */
    const uint64_t *bl4 = (const uint64_t *)(uintptr_t)b.root_phys;
    CHECK_EQ(bl4[0] & PTE_ADDR_MASK, g_shared_low);
    CHECK_EQ(bl4[511] & PTE_ADDR_MASK, g_shared_high);
    CHECK_EQ(aspace_destroy(&b), 1);
    CHECK_EQ(page_used(g_shared_low), 1);
}

int main(void)
{
    test_create_basic();
    test_create_multiple();
    test_create_alloc_failure();
    test_isolation();
    test_destroy_inactive();
    test_destroy_rejections();
    test_destroy_malformed();
    test_destroy_malformed_reserved_slot();
    test_destroy_many_private_tables();
    test_stress_create_destroy();
    test_negative_data_page_would_be_freed();
    test_negative_shared_tables_survive();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
