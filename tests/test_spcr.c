/*
 * WowokOS Next - unit test validasi & alur SPCR (N8.4.4.1 revisi R4-R6)
 *
 * Mencakup T7-T13: validasi interface/GAS (R6), pembulatan halaman MMIO
 * (T10/T11), gating aktivasi sebelum UC verified (T12), dan alur penuh
 * parse -> plan -> reserve (PMM nyata) -> map UC -> verify PTE -> activate
 * (T13) dengan backend paging/UART yang menegakkan urutan.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../kernel/src/mmio_plan.h"
#include "../kernel/src/spcr.h"
#include "wos/acpi.h"
#include "wos/pmm.h"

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

static void put64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (i * 8));
}

static void build_spcr(uint8_t *t, uint8_t iface, uint8_t space, uint8_t width,
                       uint8_t offset, uint8_t access, uint64_t addr, uint8_t baud)
{
    memset(t, 0, 68);
    t[0] = 'S'; t[1] = 'P'; t[2] = 'C'; t[3] = 'R';
    t[4] = 68;
    t[8] = 2;
    t[36] = iface;
    t[40] = space;
    t[41] = width;
    t[42] = offset;
    t[43] = access;
    put64(t + 44, addr);
    t[53] = 4;
    t[58] = baud;
}

/* T7/T8/T9: interface dan GAS. */
static void test_parse_validation(void)
{
    printf("[T7-T9 SPCR interface dan GAS]\n");
    uint8_t t[68];
    wos_spcr_t s;

    /* valid 16550 I/O port */
    build_spcr(t, 0x00, 1, 8, 0, 1, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 1);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.mmio, 0);
    CHECK_EQ(s.base, 0x3F8);
    CHECK_EQ(s.reg_len, 6);
    CHECK_EQ(s.page_len, 0);
    CHECK_EQ(s.baud, 115200);

    /* valid 16550 MMIO */
    build_spcr(t, 0x00, 0, 8, 0, 1, 0xFEDC0000, 6);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 1);
    CHECK_EQ(s.mmio, 1);
    CHECK_EQ(s.base, 0xFEDC0000);
    CHECK_EQ(s.page_base, 0xFEDC0000);
    CHECK_EQ(s.page_len, 4096);
    CHECK_EQ(s.baud, 921600);

    /* T7: interface tidak didukung (PL011 0x0C, 16450 subset 0x01) */
    build_spcr(t, 0x0C, 0, 8, 0, 1, 0xFEDC0000, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    CHECK_EQ(s.present, 0);
    build_spcr(t, 0x01, 1, 8, 0, 1, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);

    /* T8: GAS width/offset/access-size tidak valid */
    build_spcr(t, 0x00, 1, 32, 0, 1, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 1, 8, 4, 1, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 1, 8, 0, 2, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 1, 8, 0, 0, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    /* space ID tidak didukung */
    build_spcr(t, 0x00, 2, 8, 0, 1, 0x3F8, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    /* alamat nol */
    build_spcr(t, 0x00, 1, 8, 0, 1, 0, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);

    /* T9: System I/O melebihi ruang port 16-bit */
    build_spcr(t, 0x00, 1, 8, 0, 1, 0xFFFC, 3); /* +6 = 0x10002 */
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 1, 8, 0, 1, 0x10000, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 1, 8, 0, 1, 0x100000, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    /* batas tertinggi yang sah: 0xFFFA..0xFFFF */
    build_spcr(t, 0x00, 1, 8, 0, 1, 0xFFFA, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 1);
    CHECK_EQ(s.base, 0xFFFA);
}

/* T10/T11: pembulatan halaman dan lintas batas halaman. */
static void test_mmio_pages(void)
{
    printf("[T10/T11 pembulatan halaman SPCR MMIO]\n");
    uint8_t t[68];
    wos_spcr_t s;
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;
    spcr_flow_t f;

    /* T10: base tidak sejajar halaman */
    build_spcr(t, 0x00, 0, 8, 0, 1, 0xFEDC0800, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 1);
    CHECK_EQ(s.base, 0xFEDC0800);
    CHECK_EQ(s.page_base, 0xFEDC0000);
    CHECK_EQ(s.page_len, 4096);
    CHECK_EQ(spcr_flow_parse(&f, t, sizeof(t)), 1);
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(n, 1);
    CHECK_EQ(l[0].page, 0xFEDC0000);

    /* T11: register melintasi batas halaman (base 0x...FFC, span 6) */
    build_spcr(t, 0x00, 0, 8, 0, 1, 0xFEDC0FFC, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 1);
    CHECK_EQ(s.page_base, 0xFEDC0000);
    CHECK_EQ(s.page_len, 8192);
    n = 0;
    CHECK_EQ(spcr_flow_parse(&f, t, sizeof(t)), 1);
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(n, 2);
    CHECK_EQ(l[0].page, 0xFEDC0000);
    CHECK_EQ(l[1].page, 0xFEDC1000);

    /* halaman terakhir identity window: tidak boleh ada register di luar */
    build_spcr(t, 0x00, 0, 8, 0, 1, (8ULL << 30) - 4096, 3);
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 1);
    CHECK_EQ(s.page_base, (8ULL << 30) - 4096);
    CHECK_EQ(s.page_len, 4096);
    build_spcr(t, 0x00, 0, 8, 0, 1, (8ULL << 30) - 2, 3); /* register lewat window */
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 0, 8, 0, 1, 8ULL << 30, 3); /* base di luar identity window */
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
    build_spcr(t, 0x00, 0, 8, 0, 1, 0x300000000ULL, 3); /* 12 GiB, di luar window */
    CHECK_EQ(spcr_parse_table(t, sizeof(t), &s), 0);
}

/* --- fixture PMM nyata --- */

#define PMM_MAP_BYTES 262144 /* 1,048,576 halaman = 4 GiB */
static uint8_t g_map[PMM_MAP_BYTES];
static pmm_t g_pmm;

/* SPCR 0xFEDC0000..0xFEDC2000 ditandai USABLE (agar transisi FREE->RESERVED
 * terlihat di test flow); offer_table harus menolaknya karena overlap RAM. */
static const wos_memdesc_t g_mm_usable[] = {
    { 0x100000ULL, 0x1000000ULL, WOS_MEM_USABLE, 0 },
    { 0xFEDC0000ULL, 0x2000ULL, WOS_MEM_USABLE, 0 },
};

/* Memory map realistis: SPCR MMIO bukan RAM usable (reserved/MMIO). */
static const wos_memdesc_t g_mm_real[] = {
    { 0x100000ULL, 0x1000000ULL, WOS_MEM_USABLE, 0 },
    { 0xFE000000ULL, 0x1000000ULL, WOS_MEM_RESERVED, 0 },
};

static int pmm_setup(const wos_memdesc_t *mm, uint64_t count)
{
    memset(g_map, 0xAA, sizeof(g_map));
    memset(&g_pmm, 0, sizeof(g_pmm));
    return pmm_init(&g_pmm, mm, count, g_map, PMM_MAP_BYTES);
}

/* backend palsu: mensimulasikan peta UC + verifikasi PTE dan menegakkan
 * urutan map -> verify -> uart_init. */
typedef struct {
    int mapped;
    int verified;
    int map_calls;
    int verify_calls;
    int uart_calls;
    int fail_map;
    int fail_verify;
    int fail_uart;
    uint64_t last_page_base;
    uint64_t last_page_len;
    int order[16];
    int order_n;
} fake_t;

static void fake_order(fake_t *f, int v)
{
    if (f->order_n < 16)
        f->order[f->order_n++] = v;
}

static int fake_map_uc(void *ctx, uint64_t page_base, uint64_t page_len, uint64_t *va_out)
{
    fake_t *f = (fake_t *)ctx;
    fake_order(f, 1);
    f->map_calls++;
    f->last_page_base = page_base;
    f->last_page_len = page_len;
    if (f->fail_map)
        return 0;
    if (page_base + page_len < page_base)
        return 0;
    f->mapped = 1;
    if (va_out)
        *va_out = page_base;
    return 1;
}

static int fake_verify_uc(void *ctx, uint64_t page_base, uint64_t page_len)
{
    fake_t *f = (fake_t *)ctx;
    fake_order(f, 2);
    f->verify_calls++;
    if (!f->mapped || f->fail_verify)
        return 0;
    if (page_base != f->last_page_base || page_len != f->last_page_len)
        return 0;
    f->verified = 1;
    return 1;
}

static int fake_uart_init(void *ctx, uint64_t base, int mmio, uint32_t baud, int *present)
{
    fake_t *f = (fake_t *)ctx;
    fake_order(f, 3);
    (void)base;
    (void)mmio;
    (void)baud;
    if (mmio && !f->verified)
        return 0; /* aktivasi MMIO sebelum UC verified = pelanggaran */
    f->uart_calls++;
    if (f->fail_uart) {
        if (present)
            *present = 0;
        return 0;
    }
    if (present)
        *present = 1;
    return 1;
}

/* T12/T13 + integrasi: urutan reservasi -> map UC -> verify -> aktivasi. */
static void test_flow_integration(void)
{
    printf("[T12/T13 alur SPCR: plan -> reserve -> map UC -> verify -> activate]\n");
    uint8_t t[68];
    spcr_flow_t f;
    fake_t fk;
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;

    build_spcr(t, 0x00, 0, 8, 0, 1, 0xFEDC0FFC, 3); /* lintas 2 halaman */

    /* offer_table dengan memory map usable -> ditolak (R3: RAM tidak boleh MMIO) */
    CHECK_EQ(spcr_flow_offer_table(&f, t, sizeof(t), g_mm_usable, 2), 0);
    CHECK_EQ(f.state, SPCR_FLOW_NONE);

    /* offer_table dengan memory map realistis -> diterima */
    CHECK_EQ(spcr_flow_offer_table(&f, t, sizeof(t), g_mm_real, 2), 1);
    CHECK_EQ(f.state, SPCR_FLOW_PARSED);

    /* urutan yang salah ditolak */
    memset(&fk, 0, sizeof(fk));
    spcr_backend_t b = { fake_map_uc, fake_verify_uc, fake_uart_init, &fk };
    CHECK_EQ(spcr_flow_reserve(&f, &g_pmm), 0);          /* reserve sebelum plan */
    CHECK_EQ(spcr_flow_activate(&f, &b), 0);             /* activate sebelum map */
    CHECK_EQ(fk.uart_calls, 0);
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 0);               /* map sebelum reserve */

    CHECK_EQ(pmm_setup(g_mm_real, 2), 1);
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(f.state, SPCR_FLOW_PLANNED);
    CHECK_EQ(n, 2);
    CHECK_EQ(l[0].page, 0xFEDC0000);
    CHECK_EQ(l[1].page, 0xFEDC1000);

    /* T12: aktivasi sebelum pemetaan UC tidak boleh terjadi */
    CHECK_EQ(spcr_flow_activate(&f, &b), 0);
    CHECK_EQ(fk.uart_calls, 0);
    CHECK_EQ(fk.map_calls, 0);

    uint64_t free_before = g_pmm.free_pages;
    CHECK_EQ(spcr_flow_reserve(&f, &g_pmm), 1);
    CHECK_EQ(f.state, SPCR_FLOW_RESERVED);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);
    CHECK_EQ(g_pmm.free_pages, free_before); /* halaman memang reserved (bukan usable) */
    CHECK_EQ(pmm_state(&g_pmm, 0xFEDC0000ULL / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    CHECK_EQ(pmm_state(&g_pmm, 0xFEDC1000ULL / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    CHECK_EQ(g_pmm.usable_pages + g_pmm.reserved_pages, g_pmm.pages);
    CHECK_EQ(g_pmm.free_pages, g_pmm.usable_pages - g_pmm.allocated_pages);

    /* map gagal -> state tetap RESERVED, aktivasi tetap ditolak */
    fk.fail_map = 1;
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 0);
    CHECK_EQ(f.state, SPCR_FLOW_RESERVED);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);
    CHECK_EQ(spcr_flow_activate(&f, &b), 0);
    CHECK_EQ(fk.uart_calls, 0);

    /* verify gagal -> state tetap RESERVED, aktivasi ditolak */
    fk.fail_map = 0;
    fk.fail_verify = 1;
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 0);
    CHECK_EQ(f.state, SPCR_FLOW_RESERVED);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);
    CHECK_EQ(spcr_flow_activate(&f, &b), 0);
    CHECK_EQ(fk.uart_calls, 0);

    /* T13: map sukses + verify PTE sukses -> aktivasi diizinkan */
    fk.fail_verify = 0;
    fk.order_n = 0;
    fk.map_calls = 0;
    fk.verify_calls = 0;
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 1);
    CHECK_EQ(f.state, SPCR_FLOW_MAPPED_UC);
    CHECK_EQ(spcr_flow_uc_verified(&f), 1);
    CHECK_EQ(fk.mapped, 1);
    CHECK_EQ(fk.verified, 1);
    CHECK_EQ(fk.last_page_base, 0xFEDC0000ULL);
    CHECK_EQ(fk.last_page_len, 8192ULL);
    CHECK_EQ(fk.uart_calls, 0); /* belum aktif sebelum activate */

    CHECK_EQ(spcr_flow_activate(&f, &b), 1);
    CHECK_EQ(f.state, SPCR_FLOW_ACTIVE);
    CHECK_EQ(f.activated, 1);
    CHECK_EQ(fk.uart_calls, 1);
    /* urutan: map(1) -> verify(2) -> verify(2, sebelum uart) -> uart(3) */
    CHECK_EQ(fk.order_n, 4);
    CHECK_EQ(fk.order[0], 1);
    CHECK_EQ(fk.order[1], 2);
    CHECK_EQ(fk.order[2], 2);
    CHECK_EQ(fk.order[3], 3);

    /* uart loopback gagal -> bukan ACTIVE, COM1 tetap dipakai */
    CHECK_EQ(spcr_flow_offer_table(&f, t, sizeof(t), g_mm_real, 2), 1);
    CHECK_EQ(pmm_setup(g_mm_real, 2), 1);
    n = 0;
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(spcr_flow_reserve(&f, &g_pmm), 1);
    memset(&fk, 0, sizeof(fk));
    fk.fail_uart = 1;
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 1);
    CHECK_EQ(spcr_flow_activate(&f, &b), 0);
    CHECK_EQ(f.state, SPCR_FLOW_MAPPED_UC);
    CHECK_EQ(f.activated, 0);
    CHECK_EQ(fk.uart_calls, 1);
}

/* Pembuktian pmm_reserve pada halaman FREE (memakai memmap usable untuk
 * SPCR; offer_table tetap menolaknya, flow dipakai langsung untuk menguji
 * mekanisme reservasi). */
static void test_flow_reserve_marks_pages(void)
{
    printf("[flow reserve: FREE -> RESERVED, pmm_alloc tidak memberikannya]\n");
    uint8_t t[68];
    spcr_flow_t f;
    fake_t fk;
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;

    build_spcr(t, 0x00, 0, 8, 0, 1, 0xFEDC0000, 3);
    CHECK_EQ(spcr_flow_parse(&f, t, sizeof(t)), 1);
    CHECK_EQ(pmm_setup(g_mm_usable, 2), 1);
    CHECK_EQ(pmm_state(&g_pmm, 0xFEDC0000ULL / WOS_PAGE_SIZE), WOS_PMM_FREE);
    uint64_t free_before = g_pmm.free_pages;
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(n, 1);
    CHECK_EQ(spcr_flow_reserve(&f, &g_pmm), 1);
    CHECK_EQ(g_pmm.free_pages, free_before - 1);
    CHECK_EQ(pmm_state(&g_pmm, 0xFEDC0000ULL / WOS_PAGE_SIZE), WOS_PMM_RESERVED);
    CHECK_EQ(g_pmm.usable_pages + g_pmm.reserved_pages, g_pmm.pages);
    CHECK_EQ(g_pmm.free_pages, g_pmm.usable_pages - g_pmm.allocated_pages);

    /* habiskan seluruh halaman free; halaman SPCR tidak pernah diberikan */
    uint64_t a;
    int got_spcr = 0;
    while ((a = pmm_alloc(&g_pmm)) != 0) {
        if (a == 0xFEDC0000ULL)
            got_spcr = 1;
    }
    CHECK_EQ(got_spcr, 0);
    CHECK_EQ(g_pmm.free_pages, 0);

    memset(&fk, 0, sizeof(fk));
    spcr_backend_t b = { fake_map_uc, fake_verify_uc, fake_uart_init, &fk };
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 1);
    CHECK_EQ(spcr_flow_activate(&f, &b), 1);
}


/* ACPI-05: System I/O siap tanpa klaim verifikasi UC / PTE MMIO. */
static void test_system_io_state(void)
{
    printf("[ACPI-05 SPCR System I/O bukan UC verified]\n");
    uint8_t t[68];
    spcr_flow_t f;
    fake_t fk;
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;

    build_spcr(t, 0x00, 1, 8, 0, 1, 0x3F8, 3);
    CHECK_EQ(spcr_flow_parse(&f, t, sizeof(t)), 1);
    CHECK_EQ(f.spcr.mmio, 0);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);

    CHECK_EQ(pmm_setup(g_mm_real, 2), 1);
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(n, 0); /* port I/O tidak menambah halaman */
    CHECK_EQ(spcr_flow_reserve(&f, &g_pmm), 1);
    CHECK_EQ(f.state, SPCR_FLOW_RESERVED);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);

    memset(&fk, 0, sizeof(fk));
    spcr_backend_t b = { fake_map_uc, fake_verify_uc, fake_uart_init, &fk };

    /* aktivasi sebelum siap ditolak */
    CHECK_EQ(spcr_flow_activate(&f, &b), 0);
    CHECK_EQ(fk.uart_calls, 0);

    CHECK_EQ(spcr_flow_map_uc(&f, &b), 1);
    CHECK_EQ(f.state, SPCR_FLOW_IO_READY);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);
    CHECK_EQ(fk.map_calls, 0);    /* tidak ada pemetaan MMIO */
    CHECK_EQ(fk.verify_calls, 0); /* tidak ada verifikasi PTE */
    CHECK_EQ(fk.uart_calls, 0);

    CHECK_EQ(spcr_flow_activate(&f, &b), 1);
    CHECK_EQ(f.state, SPCR_FLOW_ACTIVE);
    CHECK_EQ(fk.uart_calls, 1);
    CHECK_EQ(fk.map_calls, 0);
    CHECK_EQ(fk.verify_calls, 0); /* aktivasi IO tidak mengklaim verify */
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);

    /* MMIO tetap: uc_verified hanya setelah verify berhasil */
    build_spcr(t, 0x00, 0, 8, 0, 1, 0xFEDC0000, 3);
    CHECK_EQ(spcr_flow_offer_table(&f, t, sizeof(t), g_mm_real, 2), 1);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);
    CHECK_EQ(pmm_setup(g_mm_real, 2), 1);
    n = 0;
    CHECK_EQ(spcr_flow_plan(&f, l, &n, WOS_MMIO_PAGE_CAP), 1);
    CHECK_EQ(spcr_flow_reserve(&f, &g_pmm), 1);
    CHECK_EQ(spcr_flow_uc_verified(&f), 0);
    memset(&fk, 0, sizeof(fk));
    CHECK_EQ(spcr_flow_map_uc(&f, &b), 1);
    CHECK_EQ(f.state, SPCR_FLOW_MAPPED_UC);
    CHECK_EQ(spcr_flow_uc_verified(&f), 1);
    CHECK(fk.verify_calls > 0);
}

int main(void)
{
    printf("WowokOS Next - unit test alur SPCR\n\n");
    test_parse_validation();
    test_mmio_pages();
    test_flow_integration();
    test_flow_reserve_marks_pages();
    test_system_io_state();
    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
