/*
 * WowokOS Next - unit test Local APIC / I/O APIC / routing (N7.5b)
 *
 * Memakai fake register LAPIC dan fake I/O APIC (selector/window) sehingga
 * seluruh logika dapat diuji tanpa MMIO dan tanpa QEMU.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/apic.h"
#include "wos/irq.h"
#include "wos/irqroute.h"
#include "wos/madt.h"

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

/* --- fake LAPIC: array register 4 KiB --- */

typedef struct {
    uint32_t regs[1024];
    int corrupt_mask; /* read menghapus bit mask (readback tidak jujur) */
    int no_device;    /* semua read = 0xFFFFFFFF */
} fake_lapic_t;

static uint32_t fake_lapic_read(void *ctx, uint32_t off)
{
    fake_lapic_t *f = (fake_lapic_t *)ctx;
    if (f->no_device)
        return 0xFFFFFFFFu;
    if ((off & 3u) != 0 || off >= 4096u)
        return 0xFFFFFFFFu;
    uint32_t v = f->regs[off >> 2];
    if (f->corrupt_mask && off >= WOS_LAPIC_LVT_BASE)
        v &= ~WOS_LAPIC_LVT_MASK;
    return v;
}

static void fake_lapic_write(void *ctx, uint32_t off, uint32_t value)
{
    fake_lapic_t *f = (fake_lapic_t *)ctx;
    if ((off & 3u) != 0 || off >= 4096u)
        return;
    f->regs[off >> 2] = value;
}

/* --- fake I/O APIC: array register per index --- */

typedef struct {
    uint32_t regs[256];
    int corrupt_mask;
    int unstable_ver; /* pembacaan VER kedua berbeda */
    uint32_t ver_reads;
} fake_ioapic_t;

static uint32_t fake_ioapic_read(void *ctx, uint8_t idx)
{
    fake_ioapic_t *f = (fake_ioapic_t *)ctx;
    if (idx == WOS_IOAPIC_REG_VER && f->unstable_ver) {
        f->ver_reads++;
        return f->regs[idx] + f->ver_reads;
    }
    uint32_t v = f->regs[idx];
    if (f->corrupt_mask && idx >= WOS_IOAPIC_REG_REDTBL)
        v &= ~WOS_IOAPIC_REDIR_MASK;
    return v;
}

static void fake_ioapic_write(void *ctx, uint8_t idx, uint32_t value)
{
    fake_ioapic_t *f = (fake_ioapic_t *)ctx;
    f->regs[idx] = value;
}

/* --- platform check --- */

static void test_platform_check(void)
{
    printf("[platform check]\n");
    apic_platform_result_t r;

    /* CPUID tanpa APIC */
    apic_platform_check(0, 1, 0xFEE00900ULL, 36, 1, 0xFEE00000u, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_NO_CPUID);

    /* MSR tidak tersedia (CPUID MSR/APIC tidak mendukung) */
    apic_platform_check(1, 0, 0, 36, 1, 0xFEE00000u, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_MSR_UNAVAILABLE);

    /* MAXPHYADDR malformed */
    apic_platform_check(1, 1, 0xFEE00900ULL, 0, 0, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_MAXPHYADDR);
    apic_platform_check(1, 1, 0xFEE00900ULL, 35, 0, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_MAXPHYADDR);
    apic_platform_check(1, 1, 0xFEE00900ULL, 53, 0, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_MAXPHYADDR);

    /* bit reserved aktif (bit 9) -> ditolak, bukan dimask diam-diam */
    apic_platform_check(1, 1, 0xFEE00000ULL | (1ULL << 9) | (1ULL << 11), 36, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_MSR_RESERVED);
    /* bit di atas MAXPHYADDR juga reserved */
    apic_platform_check(1, 1, (1ULL << 40) | (1ULL << 11), 36, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_MSR_RESERVED);

    /* kombinasi EN/EXTD */
    apic_platform_check(1, 1, 0xFEE00000ULL, 36, 1, 0, 0, &r);              /* EN=0 EXTD=0 */
    CHECK_EQ(r.status, WOS_APIC_DISABLED);
    apic_platform_check(1, 1, 0xFEE00000ULL | (1ULL << 10), 36, 1, 0, 0, &r); /* EN=0 EXTD=1 */
    CHECK_EQ(r.status, WOS_APIC_BAD_MODE);
    apic_platform_check(1, 1, 0xFEE00000ULL | (1ULL << 10) | (1ULL << 11), 36, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_X2APIC);

    /* BSP boleh 1, tidak memengaruhi alamat */
    apic_platform_check(1, 1, 0xFEE00900ULL | (1ULL << 8), 36, 1, 0xFEE00000u, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.phys, 0xFEE00000ULL);

    /* MAXPHYADDR 36: 4 GiB dan 5 GiB valid, 64 GiB tidak */
    apic_platform_check(1, 1, 0x100000000ULL | (1ULL << 11), 36, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.phys, 0x100000000ULL);
    apic_platform_check(1, 1, 0x140000000ULL | (1ULL << 11), 36, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.phys, 0x140000000ULL);
    /* 64 GiB hanya bisa datang dari override MADT (bit 36 di MSR reserved) */
    apic_platform_check(1, 1, 0xFEE00900ULL, 36, 1, 0x1000000000ULL, 1, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_ADDRESS);

    /* MAXPHYADDR 52: 5 GiB valid, 8 GiB ditolak identity window */
    apic_platform_check(1, 1, 0x140000000ULL | (1ULL << 11), 52, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    apic_platform_check(1, 1, 0x200000000ULL | (1ULL << 11), 52, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_ADDRESS);

    /* alamat tidak selaras hanya bisa datang dari override MADT */
    apic_platform_check(1, 1, 0xFEE00900ULL, 36, 1, 0xFEE00800u, 1, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_ADDRESS);

    /* alamat nol */
    apic_platform_check(1, 1, 0x00000800ULL, 36, 1, 0, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_ADDRESS);

    /* valid */
    apic_platform_check(1, 1, 0xFEE00900ULL, 36, 1, 0xFEE00000u, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.phys, 0xFEE00000ULL);
    CHECK_EQ(r.madt_mismatch, 0);
    CHECK_EQ(r.used_override, 0);

    /* MADT berbeda dengan MSR: dilaporkan, MSR tetap dipakai */
    apic_platform_check(1, 1, 0xFEE00900ULL, 36, 1, 0xFEE01000u, 0, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.madt_mismatch, 1);
    CHECK_EQ(r.phys, 0xFEE00000ULL);

    /* Local APIC Address Override menang */
    apic_platform_check(1, 1, 0xFEE00900ULL, 36, 1, 0xFEE01000u, 1, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.used_override, 1);
    CHECK_EQ(r.phys, 0xFEE01000ULL);

    /* override 64-bit tidak dipotong: nilai di atas 4 GiB ditolak eksplisit */
    apic_platform_check(1, 1, 0xFEE00900ULL, 52, 1, 0x140000000ULL, 1, &r);
    CHECK_EQ(r.status, WOS_APIC_OK);
    CHECK_EQ(r.phys, 0x140000000ULL);
    apic_platform_check(1, 1, 0xFEE00900ULL, 36, 1, 0x1000000000ULL, 1, &r);
    CHECK_EQ(r.status, WOS_APIC_BAD_ADDRESS);

    /* nama status tidak pernah NULL */
    for (int s = 0; s <= 8; s++)
        CHECK(apic_status_name((apic_status_t)s) != NULL);
}

static void test_ioapic_addr(void)
{
    printf("[validasi alamat I/O APIC]\n");
    CHECK_EQ(apic_ioapic_addr_valid(0), 0);
    CHECK_EQ(apic_ioapic_addr_valid(0x1000), 0);
    CHECK_EQ(apic_ioapic_addr_valid(0xFEC00001u), 0);
    CHECK_EQ(apic_ioapic_addr_valid(0xFEC00000u), 1);
    CHECK_EQ(apic_ioapic_addr_valid(0xFFFFF000u), 1);
    CHECK_EQ(apic_ioapic_addr_valid(0xFFFFF800u), 0);
}

static void test_madt_validate(void)
{
    printf("[validasi MADT]\n");
    const char *why = NULL;
    madt_info_t m;
    memset(&m, 0, sizeof(m));

    CHECK_EQ(apic_madt_validate(0, &why), 0);
    CHECK_EQ(apic_madt_validate(&m, &why), 0); /* tanpa LAPIC */

    m.lapic_count = 1;
    CHECK_EQ(apic_madt_validate(&m, &why), 0); /* tanpa I/O APIC */

    m.ioapic_count = 1;
    CHECK_EQ(apic_madt_validate(&m, &why), 1);
    CHECK(strcmp(why, "ok") == 0);
}

/* --- LAPIC --- */

static void setup_lapic(fake_lapic_t *f, uint32_t version, uint32_t id)
{
    memset(f, 0, sizeof(*f));
    f->regs[WOS_LAPIC_ID >> 2] = id;
    f->regs[WOS_LAPIC_VERSION >> 2] = version;
}

static void test_lapic_ok(void)
{
    printf("[LAPIC init]\n");
    fake_lapic_t f;
    setup_lapic(&f, 0x00050014u, 0x0F000000u);

    lapic_io_t io = { &f, fake_lapic_read, fake_lapic_write };
    lapic_state_t st;
    CHECK_EQ(lapic_init(&st, &io), 1);
    CHECK_EQ(st.apic_id, 0x0F);
    CHECK_EQ(st.version, 0x14);
    CHECK_EQ(st.max_lvt, 5);
    CHECK_EQ(st.lvt_masked, 6);
    CHECK_EQ(st.ready, 1);

    /* APIC TIDAK diaktifkan: bit enable harus 0 */
    CHECK_EQ(st.enabled, 0);
    CHECK_EQ(st.svr & WOS_LAPIC_SVR_ENABLE, 0);
    CHECK_EQ(st.svr & 0xFFu, WOS_VEC_SPURIOUS);
    CHECK_EQ(st.tpr, 0xFF);

    /* seluruh LVT benar-benar dimask di perangkat */
    for (uint32_t i = 0; i <= 5; i++) {
        uint32_t off = WOS_LAPIC_LVT_BASE + i * WOS_LAPIC_LVT_STRIDE;
        CHECK(f.regs[off >> 2] & WOS_LAPIC_LVT_MASK);
        CHECK_EQ(f.regs[off >> 2] & 0xFFu, WOS_VEC_SPURIOUS);
    }

    /* jalur aktifkan tersedia terpisah dan bekerja bila diminta (N7.5c) */
    CHECK_EQ(lapic_enable(&st, &io), 1);
    CHECK_EQ(st.enabled, 1);
    CHECK(f.regs[WOS_LAPIC_SVR >> 2] & WOS_LAPIC_SVR_ENABLE);
}

static void test_lapic_fail(void)
{
    printf("[LAPIC jalur gagal]\n");
    fake_lapic_t f;
    lapic_io_t io = { &f, fake_lapic_read, fake_lapic_write };
    lapic_state_t st;

    /* MMIO tidak menanggapi */
    setup_lapic(&f, 0, 0);
    f.no_device = 1;
    CHECK_EQ(lapic_init(&st, &io), 0);

    /* versi 0 */
    setup_lapic(&f, 0x00050000u, 0);
    CHECK_EQ(lapic_init(&st, &io), 0);

    /* versi di luar rentang xAPIC */
    setup_lapic(&f, 0x00050099u, 0);
    CHECK_EQ(lapic_init(&st, &io), 0);

    /* max LVT terlalu kecil (butuh minimal 5) */
    setup_lapic(&f, 0x00020014u, 0);
    CHECK_EQ(lapic_init(&st, &io), 0);

    /* readback mask tidak jujur */
    setup_lapic(&f, 0x00050014u, 0);
    f.corrupt_mask = 1;
    CHECK_EQ(lapic_init(&st, &io), 0);

    /* argumen tidak lengkap */
    CHECK_EQ(lapic_init(0, &io), 0);
    CHECK_EQ(lapic_init(&st, 0), 0);
}

/* --- I/O APIC --- */

static void test_ioapic_ok(void)
{
    printf("[I/O APIC init]\n");
    fake_ioapic_t f;
    memset(&f, 0, sizeof(f));
    f.regs[WOS_IOAPIC_REG_ID] = 0x02000000u;  /* id 2 */
    f.regs[WOS_IOAPIC_REG_VER] = 0x00170011u; /* versi 0x11, 24 entry */

    ioapic_io_t io = { &f, fake_ioapic_read, fake_ioapic_write };
    ioapic_state_t st;
    CHECK_EQ(ioapic_init(&st, &io, 16), 1);
    CHECK_EQ(st.id, 2);
    CHECK_EQ(st.version, 0x11);
    CHECK_EQ(st.redir_count, 24);
    CHECK_EQ(st.masked_count, 24);
    CHECK_EQ(st.gsi_base, 16);
    CHECK_EQ(st.ready, 1);

    for (uint32_t i = 0; i < 24; i++) {
        uint8_t lo = (uint8_t)(WOS_IOAPIC_REG_REDTBL + i * 2);
        uint8_t hi = (uint8_t)(lo + 1);
        CHECK(f.regs[lo] & WOS_IOAPIC_REDIR_MASK);
        CHECK_EQ(f.regs[lo] & 0xFFu, WOS_VEC_SPURIOUS);
        CHECK_EQ(f.regs[hi], 0);
    }
}

static void test_ioapic_fail(void)
{
    printf("[I/O APIC jalur gagal]\n");
    fake_ioapic_t f;
    ioapic_io_t io = { &f, fake_ioapic_read, fake_ioapic_write };
    ioapic_state_t st;

    /* tidak ada perangkat */
    memset(&f, 0, sizeof(f));
    f.regs[WOS_IOAPIC_REG_ID] = 0xFFFFFFFFu;
    f.regs[WOS_IOAPIC_REG_VER] = 0xFFFFFFFFu;
    CHECK_EQ(ioapic_init(&st, &io, 0), 0);

    /* versi tidak dikenal */
    memset(&f, 0, sizeof(f));
    f.regs[WOS_IOAPIC_REG_VER] = 0x00170000u;
    CHECK_EQ(ioapic_init(&st, &io, 0), 0);

    /* jumlah redirection entry melebihi batas wajar */
    memset(&f, 0, sizeof(f));
    f.regs[WOS_IOAPIC_REG_VER] = 0x00FF0011u;
    CHECK_EQ(ioapic_init(&st, &io, 0), 0);

    /* selector/window tidak stabil */
    memset(&f, 0, sizeof(f));
    f.regs[WOS_IOAPIC_REG_VER] = 0x00170011u;
    f.unstable_ver = 1;
    CHECK_EQ(ioapic_init(&st, &io, 0), 0);

    /* readback mask tidak jujur */
    memset(&f, 0, sizeof(f));
    f.regs[WOS_IOAPIC_REG_VER] = 0x00170011u;
    f.corrupt_mask = 1;
    CHECK_EQ(ioapic_init(&st, &io, 0), 0);

    CHECK_EQ(ioapic_init(0, &io, 0), 0);
    CHECK_EQ(ioapic_init(&st, 0, 0), 0);
}

/* --- routing --- */

static void setup_qemu_madt(madt_info_t *m)
{
    memset(m, 0, sizeof(*m));
    m->local_apic_address = 0xFEE00000u;
    m->lapic_count = 1;
    m->lapic[0].processor_id = 0;
    m->lapic[0].apic_id = 0;
    m->lapic[0].flags = 1;

    m->ioapic_count = 1;
    m->ioapic[0].id = 0;
    m->ioapic[0].address = 0xFEC00000u;
    m->ioapic[0].gsi_base = 0;

    /* seperti QEMU q35: IRQ0 -> GSI2, IRQ5/9/10/11 level active-high */
    m->iso_count = 5;
    m->iso[0].source = 0;
    m->iso[0].gsi = 2;
    m->iso[0].polarity = WOS_MADT_POLARITY_DEFAULT;
    m->iso[0].trigger = WOS_MADT_TRIGGER_DEFAULT;

    uint8_t src[4] = { 5, 9, 10, 11 };
    for (int i = 0; i < 4; i++) {
        m->iso[1 + i].source = src[i];
        m->iso[1 + i].gsi = src[i];
        m->iso[1 + i].polarity = WOS_MADT_POLARITY_HIGH;
        m->iso[1 + i].trigger = WOS_MADT_TRIGGER_LEVEL;
    }
}

static void setup_ioapic(ioapic_state_t *io, uint32_t gsi_base, uint32_t count)
{
    memset(io, 0, sizeof(*io));
    io->present = 1;
    io->ready = 1;
    io->gsi_base = gsi_base;
    io->redir_count = count;
    io->masked_count = count;
}

static void test_routing_qemu(void)
{
    printf("[routing: profil QEMU]\n");
    madt_info_t m;
    setup_qemu_madt(&m);
    ioapic_state_t io[1];
    setup_ioapic(&io[0], 0, 24);

    irq_routing_t rt;
    CHECK_EQ(irq_routing_build(&rt, &m, io, 1, WOS_VEC_DEV_BASE), 1);
    CHECK_EQ(rt.valid_count, 15); /* 16 IRQ minus kaskade */
    CHECK_EQ(rt.cascade_count, 1);
    CHECK_EQ(rt.no_gsi_count, 0);
    CHECK_EQ(irq_routing_conflicts(&rt), 0);

    /* IRQ0 di-override ke GSI2, bukan GSI0 */
    CHECK_EQ(rt.route[0].gsi, 2);
    CHECK_EQ(rt.route[0].vector, 0x30);
    CHECK_EQ(rt.route[0].redir, 2);
    CHECK_EQ(rt.route[0].status, WOS_IRQ_ROUTE_OK);

    /* IRQ1 tanpa ISO -> GSI1 */
    CHECK_EQ(rt.route[1].gsi, 1);
    CHECK_EQ(rt.route[1].vector, 0x31);
    CHECK_EQ(rt.route[1].redir, 1);

    /* IRQ2 kaskade */
    CHECK_EQ(rt.route[2].status, WOS_IRQ_ROUTE_CASCADE);

    /* IRQ5 punya ISO dengan polarity/trigger eksplisit */
    CHECK_EQ(rt.route[5].gsi, 5);
    CHECK_EQ(rt.route[5].polarity, WOS_MADT_POLARITY_HIGH);
    CHECK_EQ(rt.route[5].trigger, WOS_MADT_TRIGGER_LEVEL);
    CHECK_EQ(rt.route[5].redir, 5);

    /* IRQ9 tanpa ISO di tabel uji ini -> identitas */
    CHECK_EQ(rt.route[9].gsi, 9);
    CHECK_EQ(rt.route[9].status, WOS_IRQ_ROUTE_OK);

    /* vektor unik dan berada di rentang perangkat */
    for (int i = 0; i < WOS_IRQ_ROUTE_MAX; i++) {
        if (rt.route[i].status != WOS_IRQ_ROUTE_OK)
            continue;
        CHECK(rt.route[i].vector >= WOS_VEC_DEV_BASE);
        CHECK(rt.route[i].vector <= WOS_VEC_DEV_END);
        for (int j = i + 1; j < WOS_IRQ_ROUTE_MAX; j++) {
            if (rt.route[j].status != WOS_IRQ_ROUTE_OK)
                continue;
            CHECK(rt.route[i].vector != rt.route[j].vector);
            CHECK(rt.route[i].gsi != rt.route[j].gsi);
        }
    }
}

static void test_routing_gsi_range(void)
{
    printf("[routing: GSI di luar rentang]\n");
    madt_info_t m;
    memset(&m, 0, sizeof(m));
    m.lapic_count = 1;
    m.ioapic_count = 1;
    m.iso_count = 1;
    m.iso[0].source = 3;
    m.iso[0].gsi = 20; /* hanya IRQ3 punya GSI valid */
    m.iso[0].polarity = WOS_MADT_POLARITY_DEFAULT;
    m.iso[0].trigger = WOS_MADT_TRIGGER_DEFAULT;

    ioapic_state_t io[1];
    setup_ioapic(&io[0], 16, 8); /* GSI 16..23 */

    irq_routing_t rt;
    irq_routing_build(&rt, &m, io, 1, WOS_VEC_DEV_BASE);
    CHECK_EQ(rt.valid_count, 1);
    CHECK_EQ(rt.route[3].status, WOS_IRQ_ROUTE_OK);
    CHECK_EQ(rt.route[3].gsi, 20);
    CHECK_EQ(rt.route[3].redir, 4);
    CHECK_EQ(rt.route[0].status, WOS_IRQ_ROUTE_NO_GSI);
    CHECK_EQ(rt.no_gsi_count, 14); /* 16 - IRQ2 kaskade - IRQ3 valid */
}

static void test_routing_conflict(void)
{
    printf("[routing: konflik GSI]\n");
    madt_info_t m;
    memset(&m, 0, sizeof(m));
    m.lapic_count = 1;
    m.ioapic_count = 1;
    m.iso_count = 1;
    m.iso[0].source = 5;
    m.iso[0].gsi = 4; /* bentrok dengan IRQ4 yang tanpa ISO */
    m.iso[0].polarity = WOS_MADT_POLARITY_DEFAULT;
    m.iso[0].trigger = WOS_MADT_TRIGGER_DEFAULT;

    ioapic_state_t io[1];
    setup_ioapic(&io[0], 0, 24);

    irq_routing_t rt;
    irq_routing_build(&rt, &m, io, 1, WOS_VEC_DEV_BASE);
    CHECK_EQ(rt.route[4].status, WOS_IRQ_ROUTE_OK);
    CHECK_EQ(rt.route[5].status, WOS_IRQ_ROUTE_GSI_CONFLICT);
    CHECK_EQ(rt.gsi_conflicts, 1);
    CHECK_EQ(irq_routing_conflicts(&rt), 1);
    CHECK_EQ(rt.valid_count, 14); /* 16 - kaskade - konflik */
}

static void test_routing_vector_range(void)
{
    printf("[routing: batas rentang vektor]\n");
    madt_info_t m;
    setup_qemu_madt(&m);
    ioapic_state_t io[1];
    setup_ioapic(&io[0], 0, 24);

    irq_routing_t rt;
    /* basis 0x7E: IRQ0/1 masih di rentang, IRQ3 dan seterusnya melewati 0x7F */
    irq_routing_build(&rt, &m, io, 1, 0x7Eu);
    CHECK_EQ(rt.route[0].vector, 0x7E);
    CHECK_EQ(rt.route[0].status, WOS_IRQ_ROUTE_OK);
    CHECK_EQ(rt.route[1].vector, 0x7F);
    CHECK_EQ(rt.route[1].status, WOS_IRQ_ROUTE_OK);
    CHECK_EQ(rt.route[2].status, WOS_IRQ_ROUTE_CASCADE);
    CHECK_EQ(rt.route[3].status, WOS_IRQ_ROUTE_VECTOR_CONFLICT);
    CHECK(rt.vector_conflicts >= 13);
}

static void test_routing_no_ioapic(void)
{
    printf("[routing: tanpa I/O APIC]\n");
    madt_info_t m;
    setup_qemu_madt(&m);

    irq_routing_t rt;
    irq_routing_build(&rt, &m, 0, 0, WOS_VEC_DEV_BASE);
    CHECK_EQ(rt.valid_count, 0);
    CHECK_EQ(rt.cascade_count, 1);
    CHECK_EQ(rt.no_gsi_count, 15);

    /* argumen NULL tidak boleh crash */
    CHECK_EQ(irq_routing_build(0, &m, 0, 0, WOS_VEC_DEV_BASE), 0);
}

static void test_redir_encoding(void)
{
    printf("[encoding redirection I/O APIC]\n");

    /* IRQ1 di QEMU: default/default, diprogram masked dulu. */
    uint32_t lo = ioapic_redir_low(0x31, WOS_MADT_POLARITY_DEFAULT,
                                   WOS_MADT_TRIGGER_DEFAULT, 1);
    CHECK_EQ(lo & 0xFFu, 0x31);
    CHECK_EQ(lo & (1u << 16), 1u << 16); /* masked */
    CHECK_EQ(lo & (1u << 13), 0);        /* active high */
    CHECK_EQ(lo & (1u << 15), 0);        /* edge */
    CHECK_EQ(lo & 0x0700u, 0);           /* delivery mode fixed */
    CHECK_EQ(lo & 0x0800u, 0);           /* destination mode physical */

    /* unmask hanya mengubah bit 16 */
    uint32_t lo2 = ioapic_redir_low(0x31, WOS_MADT_POLARITY_DEFAULT,
                                    WOS_MADT_TRIGGER_DEFAULT, 0);
    CHECK_EQ(lo2, lo & ~(1u << 16));

    /* active-low level */
    lo = ioapic_redir_low(0x40, WOS_MADT_POLARITY_LOW, WOS_MADT_TRIGGER_LEVEL, 0);
    CHECK_EQ(lo & (1u << 13), 1u << 13);
    CHECK_EQ(lo & (1u << 15), 1u << 15);

    /* active-high edge */
    lo = ioapic_redir_low(0x40, WOS_MADT_POLARITY_HIGH, WOS_MADT_TRIGGER_EDGE, 0);
    CHECK_EQ(lo & (1u << 13), 0);
    CHECK_EQ(lo & (1u << 15), 0);

    /* destination APIC ID di bit 24..31 */
    CHECK_EQ(ioapic_redir_high(0), 0);
    CHECK_EQ(ioapic_redir_high(3), 3u << 24);
    CHECK_EQ(ioapic_redir_high(0x1FFu), 0xFFu << 24);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test APIC / routing\n\n");

    test_platform_check();
    test_ioapic_addr();
    test_madt_validate();
    test_lapic_ok();
    test_lapic_fail();
    test_ioapic_ok();
    test_ioapic_fail();
    test_redir_encoding();
    test_routing_qemu();
    test_routing_gsi_range();
    test_routing_conflict();
    test_routing_vector_range();
    test_routing_no_ioapic();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
