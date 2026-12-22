/*
 * WowokOS Next - unit test guard VMM (N8.4.3.6)
 *
 * Menguji vmm_slot_forbidden / vmm_va_range_ok / vmm_pa_range_ok:
 *   - root kernel bebas memakai PML4[0] dan PML4[511]
 *   - root privat SELALU ditolak di PML4[511]
 *   - root privat ditolak di PML4[0] selama child-table masih shared
 *   - root privat boleh PML4[0] setelah slot itu benar-benar privat
 *   - range non-kanonik / lintas canonical hole / overflow / tidak sejajar ditolak
 *
 * Host-only. Tidak ada tabel yang ditulis oleh guard; fixture hanya
 * menyiapkan halaman PML4 sintetis di arena statis.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../kernel/src/vmm_guard.h"
#include "wos/paging.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (cond)                                                            \
            g_pass++;                                                        \
        else {                                                               \
            g_fail++;                                                        \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b) CHECK((unsigned long long)(a) == (unsigned long long)(b))

#define GUARD_PAGES 16
static uint64_t g_arena[GUARD_PAGES][512] __attribute__((aligned(4096)));
static int g_used;

static uint64_t g_kroot;
static uint64_t g_private;     /* l4[0] dan l4[511] disalin dari kernel */
static uint64_t g_priv_after;  /* l4[0] == 0, l4[511] disalin */
static uint64_t g_priv_odd;    /* l4[511] berbeda dari kernel (hard-rule) */

static uint64_t take_page(void)
{
    if (g_used >= GUARD_PAGES)
        return 0;
    uint64_t p = (uint64_t)(uintptr_t)g_arena[g_used];
    memset(g_arena[g_used], 0, sizeof(g_arena[g_used]));
    g_used++;
    return p;
}

static void build_fixture(void)
{
    g_used = 0;
    g_kroot = take_page();
    uint64_t shared0 = take_page();
    uint64_t shared511 = take_page();
    g_private = take_page();
    g_priv_after = take_page();
    g_priv_odd = take_page();

    uint64_t *kl4 = (uint64_t *)(uintptr_t)g_kroot;
    kl4[0] = shared0 | PTE_P | PTE_RW;
    kl4[511] = shared511 | PTE_P | PTE_RW;

    uint64_t *pl4 = (uint64_t *)(uintptr_t)g_private;
    pl4[0] = kl4[0];
    pl4[511] = kl4[511];

    uint64_t *al4 = (uint64_t *)(uintptr_t)g_priv_after;
    al4[0] = 0; /* identitas sudah dilepas: slot 0 privat */
    al4[511] = kl4[511];

    uint64_t *ol4 = (uint64_t *)(uintptr_t)g_priv_odd;
    ol4[0] = kl4[0];
    ol4[511] = take_page() | PTE_P | PTE_RW; /* tabel berbeda dari kernel */
}

/* VA di PML4[idx] */
static uint64_t va_at(uint32_t idx)
{
    return ((uint64_t)idx << 39) | 0x100000ULL;
}

static void test_slot_policy(void)
{
    printf("[G1 kebijakan slot shared]\n");
    build_fixture();

    /* Root kernel bebas. */
    CHECK_EQ(vmm_slot_forbidden(g_kroot, g_kroot, 0), 0);
    CHECK_EQ(vmm_slot_forbidden(g_kroot, g_kroot, 511), 0);
    CHECK_EQ(vmm_slot_forbidden(g_kroot, g_kroot, 2), 0);

    /* Root privat: 511 SELALU ditolak. */
    CHECK_EQ(vmm_slot_forbidden(g_private, g_kroot, 511), 1);
    CHECK_EQ(vmm_slot_forbidden(g_priv_odd, g_kroot, 511), 1); /* walau child beda */

    /* Root privat: 0 ditolak selama child shared. */
    CHECK_EQ(vmm_slot_forbidden(g_private, g_kroot, 0), 1);
    CHECK_EQ(vmm_child_shared(g_private, g_kroot, 0), 1);

    /* Root privat: 0 boleh setelah slot benar-benar privat. */
    CHECK_EQ(vmm_child_shared(g_priv_after, g_kroot, 0), 0);
    CHECK_EQ(vmm_slot_forbidden(g_priv_after, g_kroot, 0), 0);

    /* Slot privat biasa 1..510 selalu boleh. */
    CHECK_EQ(vmm_slot_forbidden(g_private, g_kroot, 1), 0);
    CHECK_EQ(vmm_slot_forbidden(g_private, g_kroot, 2), 0);
    CHECK_EQ(vmm_slot_forbidden(g_private, g_kroot, 510), 0);

    /* Konservatif bila kernel root belum diketahui. */
    CHECK_EQ(vmm_slot_forbidden(g_private, 0, 0), 1);
    CHECK_EQ(vmm_slot_forbidden(g_private, 0, 511), 1);
}

static void test_range_basic(void)
{
    printf("[G2 range valid dan batas PML4]\n");
    build_fixture();

    /* Normal di slot privat. */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, va_at(2), 4096), 1);
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, va_at(2), 4096 * 8), 1);

    /* Lintas batas indeks 254 -> 255 (keduanya privat, low half). */
    uint64_t last254 = ((uint64_t)254 << 39) | (((uint64_t)1 << 39) - 4096);
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, last254, 4096 * 2), 1);

    /* Halaman terakhir low half lalu masuk ke canonical hole -> ditolak. */
    uint64_t last255 = ((uint64_t)255 << 39) | (((uint64_t)1 << 39) - 4096);
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, last255, 4096 * 2), 0);

    /* Lintas batas 0 -> 1 ditolak (slot 0 shared). */
    uint64_t last0 = (((uint64_t)1 << 39) - 4096);
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, last0, 4096 * 2), 0);

    /* Root kernel boleh di 0 dan 511 (VA high half kanonik). */
    CHECK_EQ(vmm_va_range_ok(g_kroot, g_kroot, 0, 4096), 1);
    CHECK_EQ(vmm_va_range_ok(g_kroot, g_kroot, 0xFFFFFF8000100000ULL, 4096), 1);
    /* Root privat tetap ditolak di 511 walau VA-nya kanonik. */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, 0xFFFFFF8000100000ULL, 4096), 0);

    /* Root privat di slot 0 setelah privat. */
    CHECK_EQ(vmm_va_range_ok(g_priv_after, g_kroot, 0, 4096), 1);
}

static void test_range_invalid(void)
{
    printf("[G3 range tidak sah]\n");
    build_fixture();

    uint64_t v = va_at(2);
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, v, 0), 0);            /* bytes 0 */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, v, 100), 0);          /* tak sejajar */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, v + 8, 4096), 0);     /* VA tak sejajar */

    /* Overflow VA. */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, 0xFFFFFFFFFFFFF000ULL, 8192), 0);

    /* Non-kanonik pada endpoint pertama. */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, 0x0000800000000000ULL, 4096), 0);

    /* Lintas canonical hole: last non-kanonik. */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, 0x00007FFFFFFFFFF000ULL, 0x2000), 0);

    /* Kedua endpoint kanonik tetapi beda half -> ditolak oleh cek half,
     * termasuk untuk root kernel yang bebas di semua indeks. */
    CHECK_EQ(vmm_va_range_ok(g_private, g_kroot, 0x0000000000001000ULL,
                             0xFFFF800000000000ULL), 0);
    CHECK_EQ(vmm_va_range_ok(g_kroot, g_kroot, 0x0000000000001000ULL,
                             0xFFFF800000000000ULL), 0);
}

static void test_pa_range(void)
{
    printf("[G4 range fisik]\n");
    CHECK_EQ(vmm_pa_range_ok(0x1000, 4096), 1);
    CHECK_EQ(vmm_pa_range_ok(0x1000, 4096 * 4), 1);
    CHECK_EQ(vmm_pa_range_ok(0x1000, 0), 0);
    CHECK_EQ(vmm_pa_range_ok(0x1000, 100), 0);
    CHECK_EQ(vmm_pa_range_ok(0x1008, 4096), 0);
    CHECK_EQ(vmm_pa_range_ok(0xFFFFFFFFFFFFF000ULL, 8192), 0); /* overflow */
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
    test_slot_policy();
    test_range_basic();
    test_range_invalid();
    test_pa_range();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
