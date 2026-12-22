/*
 * WowokOS Next - unit test registry address space (N8.4.3.3, N8.4.3.4.4)
 *
 * HOST test. Yang dibuktikan: siklus hidup registry (FREE/LIVE/RETIRED),
 * penolakan handle basi/alias, lifecycle guard terhadap referensi task dan
 * process, klaim teardown, serta rollback saat validasi gagal.
 *
 * "Alamat fisik" di sini adalah alamat di arena statis - simulasi identity
 * map PML4[0]. Tidak ada CR3 dan tidak ada TLB di host; perilaku perangkat
 * keras dibuktikan di QEMU.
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
uint64_t task_test_irq_save(void)
{
    uint64_t f = (uint64_t)(g_if & 1);
    g_if = 0;
    return f;
}
void task_test_irq_restore(uint64_t flags)
{
    g_if = (int)(flags & 1u);
}

/* Stub: aspace_bind_task() memanggil ini; test_aspace tidak menautkan task.c.
 * N8.4.3.5.3.2: setter menerima handle, bukan alamat fisik. */
static uint32_t g_bind_slot;
static int g_bind_calls;

int task_set_aspace_root(wos_task_id_t id, const struct wos_aspace_s *a)
{
    (void)id;
    g_bind_calls++;
    if (a == 0)
        return 0;
    g_bind_slot = a->slot;
    return 1;
}

/* Pemindai referensi palsu: satu root per sisi, dapat dinyalakan/dimatikan. */
static uint64_t g_task_ref_root;
static int g_task_ref_on;
static uint64_t g_proc_ref_root;
static int g_proc_ref_on;

static int scan_task(uint64_t root)
{
    return (g_task_ref_on && g_task_ref_root == root) ? 1 : 0;
}

static int scan_proc(uint64_t root)
{
    return (g_proc_ref_on && g_proc_ref_root == root) ? 1 : 0;
}

/* ------------------------- root kernel sintetis ---------------------- */

static uint64_t g_kroot;
static uint64_t g_shared_low;
static uint64_t g_shared_high;

static void build_kernel_root(void)
{
    g_kroot = arena_alloc(0);
    g_shared_low = arena_alloc(0);
    g_shared_high = arena_alloc(0);
    uint64_t *l4 = (uint64_t *)(uintptr_t)g_kroot;
    l4[0] = g_shared_low | PTE_P | PTE_RW;
    l4[511] = g_shared_high | PTE_P | PTE_RW;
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
    g_bind_slot = 0;
    g_bind_calls = 0;
    g_task_ref_root = 0;
    g_task_ref_on = 0;
    g_proc_ref_root = 0;
    g_proc_ref_on = 0;

    aspace_test_reset();
    build_kernel_root();
    aspace_test_init(&g_al, g_kroot, g_kroot);
    aspace_set_ref_scanners(scan_task, scan_proc);
}

#define VA0 0x0000010000000000ULL

static uint64_t make_data_page(uint64_t marker)
{
    uint64_t p = arena_alloc(0);
    if (p != 0)
        *(uint64_t *)(uintptr_t)p = marker;
    return p;
}

static uint64_t root_of(const aspace_t *a)
{
    uint64_t r = 0;
    (void)aspace_root_of(a, &r);
    return r;
}

/* ------------- N8.4.3.5.2: metadata owner_pid di registry ------------- */

static void test_owner_metadata(void)
{
    env_reset();

    /* Slot baru selalu tanpa owner. */
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = 0;
    uint32_t gen = 0;
    uint8_t state = 0;
    wos_task_id_t owner = 0xFFFFFFFFFFFFFFFFull;
    CHECK_EQ(aspace_peek(a.slot, &root, &gen, &state, &owner), 1);
    CHECK_EQ(state, WOS_ASPACE_LIVE);
    CHECK_EQ(owner, 0);
    CHECK_EQ(gen, a.gen);
    CHECK(root != 0);

    /* Setelah destroy: FREE, root 0, owner 0. */
    CHECK_EQ(aspace_destroy(&a), 1);
    owner = 0xFFFFFFFFFFFFFFFFull;
    root = 0xDEAD;
    state = 0xFF;
    (void)aspace_peek(0, &root, &gen, &state, &owner);
    if (gen != 0 && state == WOS_ASPACE_FREE) {
        CHECK_EQ(root, 0);
        CHECK_EQ(owner, 0);
    }
    CHECK_EQ(aspace_peek(0, 0, 0, 0, 0), 0); /* tidak ada metadata tersisa */

    /* Handle kernel tidak pernah menjadi slot registry. */
    CHECK_EQ(aspace_kernel()->slot, WOS_ASPACE_SLOT_KERNEL);

    /* Slot di luar jangkauan ditolak. */
    CHECK_EQ(aspace_peek(WOS_ASPACE_MAX, 0, 0, 0, 0), 0);
}

/* ---------- N8.4.3.5.3.2: klaim kepemilikan oleh process ------------- */

static void test_claim_owner(void)
{
    env_reset();

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    wos_task_id_t pid = 0x0000000100000001ULL;

    /* Handle/owner tidak sah. */
    CHECK_EQ(aspace_claim_owner(0, pid, 0), 0);
    CHECK_EQ(aspace_claim_owner(&a, 0, 0), 0);

    /* Stale generation dan slot di luar rentang. */
    aspace_t stale = {a.slot, a.gen + 7u};
    CHECK_EQ(aspace_claim_owner(&stale, pid, 0), 0);
    aspace_t far = {WOS_ASPACE_MAX + 2u, 1};
    CHECK_EQ(aspace_claim_owner(&far, pid, 0), 0);

    /* Klaim pertama berhasil dan mengembalikan root otoritatif. */
    uint64_t got = 0;
    CHECK_EQ(aspace_claim_owner(&a, pid, &got), 1);
    CHECK_EQ(got, root);

    uint32_t gen = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0;
    CHECK_EQ(aspace_peek(a.slot, 0, &gen, &st, &ow), 1);
    CHECK_EQ(ow, pid);
    CHECK_EQ(st, WOS_ASPACE_LIVE);

    /* Klaim kedua (process lain maupun process sama) ditolak. */
    CHECK_EQ(aspace_claim_owner(&a, pid + 1u, 0), 0);
    CHECK_EQ(aspace_claim_owner(&a, pid, 0), 0);

    /* Address space yang dimiliki tidak dapat dihancurkan lewat API publik. */
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(aspace_is_valid(&a), 1);
    CHECK_EQ(page_used(root), 1);

    /* Pelepasan dengan PID salah ditolak. */
    CHECK_EQ(aspace_release_owner(&a, pid + 1u), 0);
    CHECK_EQ(aspace_release_owner(0, pid), 0);

    /* Pelepasan yang benar mengembalikan slot ke keadaan tanpa owner. */
    CHECK_EQ(aspace_release_owner(&a, pid), 1);
    CHECK_EQ(aspace_peek(a.slot, 0, 0, 0, &ow), 1);
    CHECK_EQ(ow, 0);

    /* Sekarang destroy publik berjalan lagi. */
    CHECK_EQ(aspace_destroy(&a), 1);
}

static void test_claim_rejects_kernel_root(void)
{
    env_reset();
    /* Slot LIVE yang root-nya sama dengan root kernel: tidak boleh dimiliki. */
    aspace_t k = {0, 1};
    (void)aspace_test_set_slot(0, g_kroot, 1, WOS_ASPACE_LIVE, 0);
    CHECK_EQ(aspace_claim_owner(&k, 0x0000000100000002ULL, 0), 0);

    uint32_t gen = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0xFFFF;
    (void)aspace_peek(0, 0, &gen, &st, &ow);
    CHECK_EQ(ow, 0);
}

/* ------------------------------ create ------------------------------- */

static void test_create_basic(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK(a.slot < WOS_ASPACE_MAX);
    CHECK(a.gen >= 1u);
    CHECK_EQ(g_live, live0 + 1);

    uint64_t root = root_of(&a);
    CHECK(root != 0);
    CHECK_EQ(root & 0xFFFULL, 0u);
    CHECK(root != g_kroot);

    const uint64_t *al4 = (const uint64_t *)(uintptr_t)root;
    const uint64_t *kl4 = (const uint64_t *)(uintptr_t)g_kroot;
    CHECK_EQ(al4[0], kl4[0]);
    CHECK_EQ(al4[511], kl4[511]);
    CHECK_EQ(al4[1], 0u);
    for (uint32_t i = 2; i < 511; i++)
        CHECK_EQ(al4[i], 0u);
    CHECK_EQ(aspace_private_tables(root), 1u);
    CHECK_EQ(aspace_is_valid(&a), 1);
}

static void test_create_multiple(void)
{
    env_reset();
    aspace_t a, b, c;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(aspace_create(&b), 1);
    CHECK_EQ(aspace_create(&c), 1);
    CHECK(a.slot != b.slot);
    CHECK(b.slot != c.slot);
    CHECK(a.slot != c.slot);
    CHECK(root_of(&a) != root_of(&b));
}

static void test_create_alloc_failure(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    memset(&a, 0xAA, sizeof(a));
    g_fail_alloc = 1;
    CHECK_EQ(aspace_create(&a), 0);
    CHECK_EQ(a.slot, WOS_ASPACE_SLOT_NONE);
    CHECK_EQ(g_live, live0);

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK(st.rejected >= 1);
}

/* --------------------------- handle safety --------------------------- */

static void test_generation_and_stale(void)
{
    env_reset();

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    aspace_t old = a;

    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(a.slot, WOS_ASPACE_SLOT_NONE);
    CHECK_EQ(aspace_root_of(&old, 0), 0); /* handle basi */
    CHECK_EQ(aspace_is_valid(&old), 0);
    CHECK_EQ(aspace_destroy(&old), 0);

    /* Slot yang sama dipakai lagi dengan generation baru. */
    aspace_t b;
    CHECK_EQ(aspace_create(&b), 1);
    CHECK_EQ(b.slot, old.slot);
    CHECK(b.gen != old.gen);
    CHECK_EQ(aspace_root_of(&old, 0), 0); /* generasi lama tetap basi */
    uint64_t rb = 0;
    CHECK_EQ(aspace_root_of(&b, &rb), 1);
    CHECK(rb != 0);
}

static void test_alias_rejected(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    aspace_t copy = a; /* salinan handle: identitas sama */

    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(aspace_destroy(&copy), 0); /* ditolak: slot sudah FREE */
    CHECK_EQ(g_live, live0);
    CHECK_EQ(g_double_free, 0);
    CHECK_EQ(g_bad_release, 0);
}

static void test_invalid_handle(void)
{
    env_reset();
    aspace_t z = {WOS_ASPACE_SLOT_NONE, 0};
    CHECK_EQ(aspace_destroy(&z), 0);
    CHECK_EQ(aspace_root_of(&z, 0), 0);
    CHECK_EQ(aspace_is_valid(&z), 0);

    aspace_t bogus = {WOS_ASPACE_MAX + 5u, 1};
    CHECK_EQ(aspace_destroy(&bogus), 0);
    CHECK_EQ(aspace_root_of(&bogus, 0), 0);

    CHECK_EQ(aspace_destroy(0), 0);
    CHECK_EQ(aspace_root_of(0, 0), 0);
}

static void test_kernel_handle(void)
{
    env_reset();
    const aspace_t *k = aspace_kernel();
    CHECK(k != 0);
    CHECK_EQ(k->slot, WOS_ASPACE_SLOT_KERNEL);
    CHECK_EQ(aspace_is_valid(k), 1);
    CHECK_EQ(root_of(k), g_kroot);
    CHECK_EQ(aspace_destroy((aspace_t *)k), 0); /* permanent */
    CHECK_EQ(aspace_is_valid(k), 1);
}

/* --------------------------- lifecycle guard ------------------------- */

static void test_task_reference_blocks(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    CHECK(root != 0);
    int live1 = g_live;

    /* Task memegang root: destroy harus ditolak, tidak ada yang dibebaskan. */
    g_task_ref_on = 1;
    g_task_ref_root = root;
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(g_live, live1);
    CHECK_EQ(page_used(root), 1);
    CHECK_EQ(aspace_is_valid(&a), 1); /* handle tetap sah */

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK(st.ref_blocked >= 1);

    /* Referensi dilepas: sekarang boleh. */
    g_task_ref_on = 0;
    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(g_live, live0);
}

static void test_process_reference_blocks(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);

    g_proc_ref_on = 1;
    g_proc_ref_root = root;
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(page_used(root), 1);

    g_proc_ref_on = 0;
    CHECK_EQ(aspace_destroy(&a), 1);
}

static void test_active_root_blocks(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);

    aspace_test_set_active(root);
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(page_used(root), 1);

    aspace_test_set_active(g_kroot);
    CHECK_EQ(aspace_destroy(&a), 1);
}

static void test_missing_scanners_reject(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);

    aspace_set_ref_scanners(0, 0);
    CHECK_EQ(aspace_destroy(&a), 0); /* tidak dapat membuktikan apa pun */
    CHECK_EQ(aspace_is_valid(&a), 1);

    aspace_set_ref_scanners(scan_task, scan_proc);
    CHECK_EQ(aspace_destroy(&a), 1);
}

/* ------------------------- klaim & teardown -------------------------- */

#define TEARDOWN_PID 0x0000000500000005ULL

static void test_claim_and_free_retired(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    CHECK_EQ(aspace_claim_owner(&a, TEARDOWN_PID, 0), 1);

    aspace_t h;
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root, &h), 1);
    CHECK_EQ(h.slot, a.slot);
    CHECK_EQ(h.gen, a.gen);

    /* RETIRED: handle eksternal tidak dapat menyelesaikan atau menghancurkan. */
    CHECK_EQ(aspace_root_of(&a, 0), 0);
    CHECK_EQ(aspace_is_valid(&a), 0);
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(page_used(root), 1);

    /* Hanya jalur teardown yang boleh membebaskan. */
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 1);
    CHECK_EQ(g_live, live0);
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 0); /* tidak dua kali */
    CHECK_EQ(g_double_free, 0);
}

static void test_free_retired_ref_blocks(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    CHECK_EQ(aspace_claim_owner(&a, TEARDOWN_PID, 0), 1);

    aspace_t h;
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root, &h), 1);
    int live1 = g_live;

    /* Referensi muncul lagi (mis. urutan lifecycle salah): jangan bebaskan. */
    g_task_ref_on = 1;
    g_task_ref_root = root;
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 0);
    CHECK_EQ(g_live, live1);
    CHECK_EQ(page_used(root), 1);

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK(st.retired_failed >= 1);

    /* Slot DIBIARKAN RETIRED: destroy publik juga tetap menolak. */
    CHECK_EQ(aspace_destroy(&a), 0);

    g_task_ref_on = 0;
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 1);
}

static void test_claim_requires_live(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    CHECK_EQ(aspace_claim_owner(&a, TEARDOWN_PID, 0), 1);

    aspace_t h;
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root, &h), 1);
    /* Klaim kedua untuk slot yang sama harus gagal (sudah RETIRED). */
    aspace_t h2;
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root, &h2), 0);
    CHECK_EQ(h2.slot, WOS_ASPACE_SLOT_NONE);

    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, 0, &h2), 0);
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 1);
}

/* N8.4.3.5.4.2: validasi klaim/free harus menolak tanpa menyentuh registry. */
static void test_teardown_validation(void)
{
    env_reset();
    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    CHECK_EQ(aspace_claim_owner(&a, TEARDOWN_PID, 0), 1);

    aspace_t h;
    /* PID salah, generation basi, root salah, slot di luar rentang. */
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID + 1u, root, &h), 0);
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen + 1u, TEARDOWN_PID, root, &h), 0);
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root ^ 0x1000u, &h), 0);
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, 0, root, &h), 0);
    CHECK_EQ(aspace_claim_teardown(WOS_ASPACE_MAX, a.gen, TEARDOWN_PID, root, &h), 0);
    CHECK_EQ(h.slot, WOS_ASPACE_SLOT_NONE);
    /* Registry tidak berubah setelah semua kegagalan di atas. */
    CHECK_EQ(aspace_is_valid(&a), 1);

    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root, &h), 1);
    int live1 = g_live;

    /* free dengan PID salah / nol tidak membebaskan satu halaman pun. */
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID + 1u), 0);
    CHECK_EQ(aspace_free_retired(&h, 0), 0);
    CHECK_EQ(g_live, live1);
    CHECK_EQ(page_used(root), 1);

    /* Generation basi pada free ditolak. */
    aspace_t stale = {h.slot, h.gen + 3u};
    CHECK_EQ(aspace_free_retired(&stale, TEARDOWN_PID), 0);
    CHECK_EQ(g_live, live1);

    /* Slot tetap RETIRED sampai pemilik yang benar membebaskan. */
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 1);
    CHECK_EQ(g_live, live1 - 1);
}

/* ---- N8.4.3.5.4.4: negative control claim & free-retired ------------- */

typedef struct {
    uint64_t root;
    uint32_t gen;
    uint8_t state;
    wos_task_id_t owner;
    int filled;
} nc_snap_t;

static void nc_snap(uint32_t slot, nc_snap_t *s)
{
    s->root = 0;
    s->gen = 0;
    s->state = 0;
    s->owner = 0;
    s->filled = aspace_peek(slot, &s->root, &s->gen, &s->state, &s->owner);
}

static int nc_same(const nc_snap_t *x, const nc_snap_t *y)
{
    return x->root == y->root && x->gen == y->gen && x->state == y->state &&
           x->owner == y->owner && x->filled == y->filled;
}

/* Tidak ada slot yang tertinggal RETIRED. */
static int nc_no_retired(void)
{
    for (uint32_t i = 0; i < WOS_ASPACE_MAX; i++) {
        uint32_t g = 0;
        uint8_t st = 0;
        (void)aspace_peek(i, 0, &g, &st, 0);
        if (st == WOS_ASPACE_RETIRED)
            return 0;
    }
    return 1;
}

/*
 * NC2 (handle salah), NC3 (PID salah), NC4 (expected root salah) pada
 * aspace_claim_teardown, dan NC5 (record/owner salah) pada
 * aspace_free_retired. Setiap penolakan harus membiarkan registry identik.
 */
static void test_nc_claim_free(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    CHECK_EQ(aspace_claim_owner(&a, TEARDOWN_PID, 0), 1);

    nc_snap_t before;
    nc_snap(a.slot, &before);
    CHECK_EQ(before.state, WOS_ASPACE_LIVE);
    CHECK_EQ(before.owner, TEARDOWN_PID);
    CHECK_EQ(before.root, root);

    aspace_t h;
    h.slot = WOS_ASPACE_SLOT_NONE;
    h.gen = 0;

    /* NC2: slot lain (FREE) dan generation salah. Snapshot KEDUA slot. */
    uint32_t other_slot = a.slot + 1u;
    CHECK(other_slot < WOS_ASPACE_MAX);
    nc_snap_t other_before, other_after;
    nc_snap(other_slot, &other_before);
    CHECK_EQ(other_before.state, WOS_ASPACE_FREE);
    CHECK_EQ(other_before.filled, 0);

    CHECK_EQ(aspace_claim_teardown(other_slot, a.gen, TEARDOWN_PID, root, &h), 0);
    CHECK_EQ(h.slot, WOS_ASPACE_SLOT_NONE);
    nc_snap_t after;
    nc_snap(a.slot, &after);
    CHECK(nc_same(&before, &after));
    nc_snap(other_slot, &other_after);
    CHECK(nc_same(&other_before, &other_after)); /* slot tujuan tidak tersentuh */

    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen + 1u, TEARDOWN_PID, root, &h), 0);
    nc_snap(a.slot, &after);
    CHECK(nc_same(&before, &after));

    /* NC3: PID salah (dan PID nol). */
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID + 1u, root, &h), 0);
    nc_snap(a.slot, &after);
    CHECK(nc_same(&before, &after));
    CHECK_EQ(after.owner, TEARDOWN_PID); /* ownership tidak berpindah */

    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, 0, root, &h), 0);
    nc_snap(a.slot, &after);
    CHECK(nc_same(&before, &after));

    /* NC4: expected root salah. */
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root ^ 0x1000u, &h), 0);
    nc_snap(a.slot, &after);
    CHECK(nc_same(&before, &after));
    CHECK_EQ(page_used(root), 1);
    CHECK_EQ(g_live, live0 + 1);
    CHECK(nc_no_retired() == 1);

    /* Operasi valid setelah negative control tetap berhasil. */
    CHECK_EQ(aspace_claim_teardown(a.slot, a.gen, TEARDOWN_PID, root, &h), 1);
    CHECK_EQ(h.slot, a.slot);
    CHECK_EQ(h.gen, a.gen);

    nc_snap_t retired;
    nc_snap(a.slot, &retired);
    CHECK_EQ(retired.state, WOS_ASPACE_RETIRED);
    CHECK_EQ(retired.owner, TEARDOWN_PID); /* owner dipertahankan */
    CHECK_EQ(retired.root, root);
    CHECK_EQ(g_live, live0 + 1);

    /* NC5: free-retired dengan owner salah, generation salah, slot salah. */
    int live1 = g_live;
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID + 1u), 0);
    CHECK_EQ(aspace_free_retired(&h, 0), 0);
    nc_snap(a.slot, &after);
    CHECK(nc_same(&retired, &after)); /* tetap RETIRED, owner tetap */
    CHECK_EQ(g_live, live1);
    CHECK_EQ(page_used(root), 1);

    aspace_t stale = {h.slot, h.gen + 3u};
    CHECK_EQ(aspace_free_retired(&stale, TEARDOWN_PID), 0);
    nc_snap(a.slot, &after);
    CHECK(nc_same(&retired, &after));
    CHECK_EQ(g_live, live1);

    aspace_t far = {WOS_ASPACE_MAX + 2u, h.gen};
    CHECK_EQ(aspace_free_retired(&far, TEARDOWN_PID), 0);
    CHECK_EQ(g_live, live1);

    /*
     * NC5b: record menunjuk slot VALID lain di dalam registry (LIVE, bukan
     * RETIRED). Slot tujuan harus tetap identik dan tidak ada halaman yang
     * dibebaskan.
     */
    aspace_t b;
    CHECK_EQ(aspace_create(&b), 1);
    CHECK_EQ(aspace_is_valid(&b), 1);
    int live2 = g_live;
    nc_snap_t b_before, b_after;
    nc_snap(b.slot, &b_before);
    CHECK_EQ(b_before.state, WOS_ASPACE_LIVE);

    aspace_t wrong = {b.slot, b.gen};
    CHECK_EQ(aspace_free_retired(&wrong, TEARDOWN_PID), 0);
    nc_snap(b.slot, &b_after);
    CHECK(nc_same(&b_before, &b_after));   /* slot tujuan identik */
    nc_snap(a.slot, &after);
    CHECK(nc_same(&retired, &after));      /* slot RETIRED asli identik */
    CHECK_EQ(g_live, live2);               /* tidak ada halaman dibebaskan */

    /* Record yang sah menyelesaikan reclamation; PMM kembali ke baseline. */
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 1);
    CHECK_EQ(aspace_destroy(&b), 1); /* b belum dimiliki: destroy sah */
    CHECK_EQ(g_live, live0);
    CHECK(nc_no_retired() == 1);
    CHECK_EQ(aspace_destroy(&a), 0); /* handle sudah tidak valid */

    /* Double free ditolak. */
    CHECK_EQ(aspace_free_retired(&h, TEARDOWN_PID), 0);
    CHECK_EQ(g_live, live0);
}

/* ---------------------------- rollback ------------------------------- *//* ---------------------------- rollback ------------------------------- */

static void test_destroy_rollback(void)
{
    env_reset();
    int live0 = g_live;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = root_of(&a);
    uint64_t *l4 = (uint64_t *)(uintptr_t)root;

    /* Struktur privat rusak: validasi subtree harus menolak. */
    l4[3] = PTE_P | 0x123ULL;
    int live1 = g_live;
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(g_live, live1);
    CHECK_EQ(page_used(root), 1);

    /* Rollback: handle kembali LIVE, generation tidak berubah. */
    CHECK_EQ(aspace_is_valid(&a), 1);
    CHECK_EQ(root_of(&a), root);
    CHECK_EQ(aspace_destroy(&a), 0); /* masih rusak */

    l4[3] = 0;
    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(g_live, live0);
}

/* ----------------------------- isolasi ------------------------------- */

static void test_mapping_isolation(void)
{
    env_reset();
    aspace_t a, b;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(aspace_create(&b), 1);
    uint64_t ra = root_of(&a);
    uint64_t rb = root_of(&b);
    CHECK(ra != rb);

    uint64_t data = make_data_page(0xCAFEBABEULL);
    static uint8_t snap_b[PAGE];
    memcpy(snap_b, (void *)(uintptr_t)rb, PAGE);

    uint64_t tables = 0;
    CHECK_EQ(paging_map4k_into(ra, VA0, data, PTE_P | PTE_RW, &g_al, &tables), 1);
    CHECK_EQ(tables, 3);
    CHECK_EQ(memcmp(snap_b, (void *)(uintptr_t)rb, PAGE), 0);

    uint64_t pa = 0;
    CHECK_EQ(paging_walk_root(ra, VA0, &pa, 0), 1);
    CHECK_EQ(pa, data);

    /* Destroy A tidak menyentuh tabel privat B maupun data. */
    int live1 = g_live;
    CHECK_EQ(aspace_destroy(&a), 1);
    CHECK_EQ(g_live, live1 - 4); /* root + 3 tabel */
    CHECK_EQ(page_used(data), 1);
    CHECK_EQ(page_used(rb), 1);
    CHECK_EQ(paging_walk_root(rb, VA0, 0, 0), 0);
}

/* ------------------------------ stress ------------------------------- */

static void test_stress_cycles(void)
{
    env_reset();
    int live0 = g_live;

    for (int i = 0; i < 32; i++) {
        aspace_t a;
        CHECK_EQ(aspace_create(&a), 1);
        uint64_t root = root_of(&a);
        uint64_t data = make_data_page((uint64_t)i);
        uint64_t t = 0;
        CHECK_EQ(paging_map4k_into(root, VA0, data, PTE_P | PTE_RW, &g_al, &t), 1);
        CHECK_EQ(aspace_destroy(&a), 1);
        arena_release(0, data);
    }
    CHECK_EQ(g_live, live0);
    CHECK_EQ(g_double_free, 0);
    CHECK_EQ(g_bad_release, 0);

    aspace_stats_t st;
    aspace_get_stats(&st);
    CHECK_EQ(st.created, 32u);
    CHECK_EQ(st.destroyed, 32u);
}

static void test_slot_exhaustion(void)
{
    env_reset();
    aspace_t h[WOS_ASPACE_MAX];
    for (uint32_t i = 0; i < WOS_ASPACE_MAX; i++)
        CHECK_EQ(aspace_create(&h[i]), 1);

    aspace_t extra;
    CHECK_EQ(aspace_create(&extra), 0); /* registry penuh */
    CHECK_EQ(extra.slot, WOS_ASPACE_SLOT_NONE);

    for (uint32_t i = 0; i < WOS_ASPACE_MAX; i++)
        CHECK_EQ(aspace_destroy(&h[i]), 1);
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
    test_create_basic();
    test_claim_owner();
    test_claim_rejects_kernel_root();
    test_owner_metadata();
    test_create_multiple();
    test_create_alloc_failure();
    test_generation_and_stale();
    test_alias_rejected();
    test_invalid_handle();
    test_kernel_handle();
    test_task_reference_blocks();
    test_process_reference_blocks();
    test_active_root_blocks();
    test_missing_scanners_reject();
    test_claim_and_free_retired();
    test_free_retired_ref_blocks();
    test_claim_requires_live();
    test_teardown_validation();
    test_nc_claim_free();
    test_destroy_rollback();
    test_mapping_isolation();
    test_stress_cycles();
    test_slot_exhaustion();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
