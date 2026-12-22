/*
 * WowokOS Next - unit test parsing ACPI/SPCR (N4)
 *
 * Membangun tabel ACPI palsu di memori dan memverifikasi jalur:
 *   RSDP -> XSDT/RSDT -> SPCR -> konfigurasi UART
 * termasuk jalur gagal (checksum rusak, SPCR tidak ada).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <windows.h>

#include "wos/acpi.h"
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
            printf("  FAIL %s:%d  %s == %s (%llu != %llu)\n", __FILE__,  \
                   __LINE__, #a, #b, _a, _b);                           \
        }                                                               \
    } while (0)

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static void fix_checksum(uint8_t *p, uint32_t len)
{
    p[9] = 0;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + p[i]);
    p[9] = (uint8_t)(0 - sum);
}

/* Checksum RSDP: byte 8 untuk 20 byte pertama, byte 32 untuk extended. */
static void fix_rsdp_checksum(uint8_t *r, uint32_t len)
{
    r[8] = 0;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 20; i++)
        sum = (uint8_t)(sum + r[i]);
    r[8] = (uint8_t)(0 - sum);

    r[32] = 0;
    sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + r[i]);
    r[32] = (uint8_t)(0 - sum);
}

#define OFF_RSDP 0
#define OFF_XSDT 64
#define OFF_RSDT 128
#define OFF_SPCR 192
#define OFF_SPCR2 320
#define OFF_MADT 512
#define BUF_SIZE 1024

/*
 * Tabel ACPI harus berada di alamat yang muat 32 bit, karena RSDT memakai
 * entri 32-bit. Heap default Windows berada di atas 4 GiB, jadi buffer
 * dialokasikan pada alamat rendah yang eksplisit.
 */
static uint8_t *g_buf;

static int alloc_tables(void)
{
    void *p = VirtualAlloc((void *)(uintptr_t)0x10000000, BUF_SIZE,
                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (p == NULL)
        return 0;
    g_buf = (uint8_t *)p;
    memset(g_buf, 0, BUF_SIZE);
    return 1;
}

static uint64_t build_rsdp(uint8_t *buf, uint64_t xsdt, uint32_t rsdt, uint8_t rev)
{
    uint8_t *r = buf + OFF_RSDP;
    memcpy(r, "RSD PTR ", 8);
    r[15] = rev;
    put32(r + 16, rsdt);
    put32(r + 20, 36);
    put64(r + 24, xsdt);
    fix_rsdp_checksum(r, 36);
    return (uint64_t)(uintptr_t)r;
}

static uint64_t build_xsdt(uint8_t *buf, uint64_t entry)
{
    uint8_t *t = buf + OFF_XSDT;
    memcpy(t, "XSDT", 4);
    put32(t + 4, 36 + 8);
    t[8] = 1;
    put64(t + 36, entry);
    fix_checksum(t, 36 + 8);
    return (uint64_t)(uintptr_t)t;
}

static uint64_t build_rsdt(uint8_t *buf, uint32_t entry)
{
    uint8_t *t = buf + OFF_RSDT;
    memcpy(t, "RSDT", 4);
    put32(t + 4, 36 + 4);
    t[8] = 1;
    put32(t + 36, entry);
    fix_checksum(t, 36 + 4);
    return (uint64_t)(uintptr_t)t;
}

static uint64_t build_spcr(uint8_t *buf, int off, uint8_t space, uint64_t addr, uint8_t baud)
{
    uint8_t *t = buf + off;
    memset(t, 0, 68);
    memcpy(t, "SPCR", 4);
    put32(t + 4, 68);
    t[8] = 2;
    t[36] = 0x00; /* 16550 compatible */
    t[40] = space; /* 0 = memory, 1 = I/O port */
    t[41] = 8;
    t[42] = 0;
    t[43] = 1;
    put64(t + 44, addr);
    t[53] = 4;
    t[58] = baud;
    fix_checksum(t, 68);
    return (uint64_t)(uintptr_t)t;
}

static void test_spcr_io_port(void)
{
    printf("[SPCR via XSDT, I/O port]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 1, 0x3F8, 3);
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK_EQ(a.use_xsdt, 1);

    CHECK(acpi_find(&a, "SPCR") != NULL);
    CHECK(acpi_find(&a, "APIC") == NULL);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.base, 0x3F8);
    CHECK_EQ(s.mmio, 0);
    CHECK_EQ(s.baud, 115200);
}

static void test_spcr_mmio(void)
{
    printf("[SPCR memory-mapped]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 0, 0xFEDC0000, 6);
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.base, 0xFEDC0000);
    CHECK_EQ(s.mmio, 1);
    CHECK_EQ(s.baud, 921600);
}

static void test_rsdt_fallback(void)
{
    printf("[fallback RSDT saat rev 1]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t spcr = build_spcr(g_buf, OFF_SPCR2, 1, 0x2F8, 1);
    uint64_t rsdt = build_rsdt(g_buf, (uint32_t)spcr);
    uint64_t rsdp = build_rsdp(g_buf, 0, (uint32_t)rsdt, 1);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK_EQ(a.use_xsdt, 0);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.base, 0x2F8);
    CHECK_EQ(s.baud, 19200);
}

static void test_failures(void)
{
    printf("[jalur gagal]\n");
    memset(g_buf, 0, BUF_SIZE);

    /* SPCR tanpa checksum valid -> tidak boleh dikembalikan */
    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 1, 0x3F8, 3);
    g_buf[OFF_SPCR + 20] ^= 0xFF;
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK(acpi_find(&a, "SPCR") == NULL);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 0);

    /* RSDP dengan checksum rusak -> acpi_init menolak */
    g_buf[OFF_RSDP + 5] ^= 0xFF;
    CHECK_EQ(acpi_init(&a, (uint64_t)(uintptr_t)(g_buf + OFF_RSDP)), 0);

    /* pointer nol */
    CHECK_EQ(acpi_init(&a, 0), 0);
    CHECK(acpi_find(&a, "SPCR") == NULL);
}

static void test_no_spcr(void)
{
    printf("[XSDT valid tanpa SPCR]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t xsdt = build_xsdt(g_buf, 0);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 0);
    CHECK_EQ(s.base, 0);
}

/* --- MADT --- */

static uint64_t build_madt(uint8_t *buf, uint32_t *len_out)
{
    uint8_t *t = buf + OFF_MADT;
    memset(t, 0, 256);

    memcpy(t, "APIC", 4);
    t[8] = 4; /* revision */
    put32(t + 36, 0xFEE00000u); /* local APIC address */
    put32(t + 40, 1);           /* PCAT_COMPAT */

    uint32_t len = 44;

    /* dua Local APIC */
    t[len + 0] = 0; t[len + 1] = 8; t[len + 2] = 0; t[len + 3] = 0;
    put32(t + len + 4, 1);
    len += 8;
    t[len + 0] = 0; t[len + 1] = 8; t[len + 2] = 1; t[len + 3] = 2;
    put32(t + len + 4, 1);
    len += 8;

    /* satu I/O APIC */
    t[len + 0] = 1; t[len + 1] = 12; t[len + 2] = 0; t[len + 3] = 0;
    put32(t + len + 4, 0xFEC00000u);
    put32(t + len + 8, 0);
    len += 12;

    /* ISO: IRQ5 -> GSI5, active-high level (0x000D) */
    t[len + 0] = 2; t[len + 1] = 10; t[len + 2] = 0; t[len + 3] = 5;
    put32(t + len + 4, 5);
    put16(t + len + 8, 0x000D);
    len += 10;

    /* ISO: IRQ0 -> GSI2, default polarity/trigger */
    t[len + 0] = 2; t[len + 1] = 10; t[len + 2] = 0; t[len + 3] = 0;
    put32(t + len + 4, 2);
    put16(t + len + 8, 0);
    len += 10;

    /* entri tak dikenal (tipe 4) */
    t[len + 0] = 4; t[len + 1] = 6;
    len += 6;

    put32(t + 4, len);
    fix_checksum(t, len);
    if (len_out)
        *len_out = len;
    return (uint64_t)(uintptr_t)t;
}

/* R1/R2: builder MADT dengan jumlah entri arbitrer + trailing byte. */
static uint64_t build_madt_counts(uint8_t *buf, int n_lapic, int n_ioapic, int n_iso,
                                  int trailing, uint32_t *len_out)
{
    uint8_t *t = buf + OFF_MADT;
    memset(t, 0, 512);
    memcpy(t, "APIC", 4);
    t[8] = 4;
    put32(t + 36, 0xFEE00000u);
    put32(t + 40, 1);
    uint32_t len = 44;
    for (int i = 0; i < n_lapic; i++) {
        t[len + 0] = 0; t[len + 1] = 8; t[len + 2] = (uint8_t)i; t[len + 3] = (uint8_t)i;
        put32(t + len + 4, 1);
        len += 8;
    }
    for (int i = 0; i < n_ioapic; i++) {
        t[len + 0] = 1; t[len + 1] = 12; t[len + 2] = (uint8_t)i; t[len + 3] = 0;
        put32(t + len + 4, 0xFEC00000u + (uint32_t)i * 0x1000u);
        put32(t + len + 8, 0);
        len += 12;
    }
    for (int i = 0; i < n_iso; i++) {
        t[len + 0] = 2; t[len + 1] = 10; t[len + 2] = 0; t[len + 3] = (uint8_t)i;
        put32(t + len + 4, (uint32_t)i);
        put16(t + len + 8, 0);
        len += 10;
    }
    if (trailing) {
        t[len] = 0xAA; /* sisa 1 byte yang tidak membentuk header entri */
        len += 1;
    }
    put32(t + 4, len);
    fix_checksum(t, len);
    if (len_out)
        *len_out = len;
    return (uint64_t)(uintptr_t)t;
}

/* T1: trailing byte; T2-T4: kapasitas LAPIC/IOAPIC/ISO. */
static void test_madt_trailing_capacity(void)
{
    printf("[MADT trailing byte dan kapasitas]\n");
    uint32_t len = 0;
    madt_info_t m;

    /* T1: trailing 1 byte ditolak */
    uint64_t t = build_madt_counts(g_buf, 1, 1, 1, 1, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 0);
    /* trailing byte nol pun ditolak */
    uint8_t *raw = (uint8_t *)(uintptr_t)t;
    raw[len - 1] = 0;
    fix_checksum(raw, len);
    CHECK_EQ(madt_parse(&m, raw, len), 0);

    /* T2: 9 LAPIC > 8 ditolak; tepat 8 diterima */
    t = build_madt_counts(g_buf, 9, 0, 0, 0, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 0);
    t = build_madt_counts(g_buf, 8, 0, 0, 0, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 1);
    CHECK_EQ(m.lapic_count, 8);

    /* T3: 5 IOAPIC > 4 ditolak; tepat 4 diterima */
    t = build_madt_counts(g_buf, 0, 5, 0, 0, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 0);
    t = build_madt_counts(g_buf, 0, 4, 0, 0, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 1);
    CHECK_EQ(m.ioapic_count, 4);

    /* T4: 17 ISO > 16 ditolak; tepat 16 diterima */
    t = build_madt_counts(g_buf, 0, 0, 17, 0, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 0);
    t = build_madt_counts(g_buf, 0, 0, 16, 0, &len);
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 1);
    CHECK_EQ(m.iso_count, 16);
}

static void test_madt_ok(void)
{
    printf("[MADT valid]\n");
    uint32_t len = 0;
    uint64_t t = build_madt(g_buf, &len);

    madt_info_t m;
    CHECK_EQ(madt_parse(&m, (const void *)(uintptr_t)t, len), 1);
    CHECK_EQ(m.local_apic_address, 0xFEE00000u);
    CHECK_EQ(m.lapic_count, 2);
    CHECK_EQ(m.ioapic_count, 1);
    CHECK_EQ(m.iso_count, 2);
    CHECK_EQ(m.unknown_entries, 1);
    CHECK_EQ(m.address_overridden, 0);

    CHECK_EQ(m.lapic[0].processor_id, 0);
    CHECK_EQ(m.lapic[1].apic_id, 2);

    CHECK_EQ(m.ioapic[0].id, 0);
    CHECK_EQ(m.ioapic[0].address, 0xFEC00000u);
    CHECK_EQ(m.ioapic[0].gsi_base, 0);

    /* 0x000D: polarity = bit0..1 = 1 (active high), trigger = bit2..3 = 3 (level) */
    CHECK_EQ(m.iso[0].source, 5);
    CHECK_EQ(m.iso[0].gsi, 5);
    CHECK_EQ(m.iso[0].polarity, WOS_MADT_POLARITY_HIGH);
    CHECK_EQ(m.iso[0].trigger, WOS_MADT_TRIGGER_LEVEL);

    CHECK_EQ(m.iso[1].source, 0);
    CHECK_EQ(m.iso[1].gsi, 2);
    CHECK_EQ(m.iso[1].polarity, WOS_MADT_POLARITY_DEFAULT);
    CHECK_EQ(m.iso[1].trigger, WOS_MADT_TRIGGER_DEFAULT);
}

static void test_madt_failures(void)
{
    printf("[MADT jalur gagal]\n");
    uint32_t len = 0;
    uint64_t t = build_madt(g_buf, &len);
    uint8_t *raw = (uint8_t *)(uintptr_t)t;
    madt_info_t m;

    /* signature salah */
    raw[0] = 'X';
    CHECK_EQ(madt_parse(&m, raw, len), 0);
    raw[0] = 'A';

    /* checksum rusak */
    raw[20] ^= 0xFF;
    CHECK_EQ(madt_parse(&m, raw, len), 0);
    raw[20] ^= 0xFF;

    /* panjang header tidak cocok dengan panjang yang diberikan */
    CHECK_EQ(madt_parse(&m, raw, len - 4), 0);

    /* terlalu pendek */
    CHECK_EQ(madt_parse(&m, raw, 40), 0);

    /* NULL */
    CHECK_EQ(madt_parse(&m, 0, len), 0);

    /* sub-entri dengan panjang 0: tidak bisa dilangkahi */
    uint8_t *copy = raw + 256; /* area kosong di buffer yang sama */
    memcpy(copy, raw, len);
    copy[45] = 0; /* panjang entri pertama = 0 */
    fix_checksum(copy, len);
    CHECK_EQ(madt_parse(&m, copy, len), 0);

    /* sub-entri melewati akhir tabel */
    memcpy(copy, raw, len);
    copy[45] = 200; /* entri pertama mengaku 200 byte */
    fix_checksum(copy, len);
    CHECK_EQ(madt_parse(&m, copy, len), 0);

    /* tipe LAPIC tapi panjang 4 (kurang dari 8) */
    memcpy(copy, raw, len);
    copy[45] = 4;
    fix_checksum(copy, len);
    CHECK_EQ(madt_parse(&m, copy, len), 0);
}

static void test_madt_override(void)
{
    printf("[MADT Local APIC override]\n");
    uint32_t len = 0;
    uint64_t t = build_madt(g_buf, &len);
    uint8_t *raw = (uint8_t *)(uintptr_t)t;

    /* tambahkan entri tipe 5 (12 byte) sebelum checksum dihitung ulang */
    uint32_t off = 44;
    while (off + 2 <= len && raw[off + 1] >= 2)
        off += raw[off + 1];

    raw[off + 0] = 5;
    raw[off + 1] = 12;
    raw[off + 2] = 0;
    raw[off + 3] = 0;
    put64(raw + off + 4, 0xFEE01000ULL);
    len = off + 12;
    put32(raw + 4, len);
    fix_checksum(raw, len);

    madt_info_t m;
    CHECK_EQ(madt_parse(&m, raw, len), 1);
    CHECK_EQ(m.address_overridden, 1);
    CHECK_EQ(m.local_apic_address, 0xFEE01000u);

    /* override 64-bit di atas 4 GiB tidak boleh terpotong menjadi 32-bit */
    put64(raw + off + 4, 0x1FEE01000ULL);
    fix_checksum(raw, len);
    CHECK_EQ(madt_parse(&m, raw, len), 1);
    CHECK_EQ(m.address_overridden, 1);
    CHECK_EQ(m.local_apic_address, 0x1FEE01000ULL);
}


/* --- N8.4.4.1: validasi batas identity window, fallback XSDT->RSDT --- */

static void test_window_and_fallback(void)
{
    printf("[batas identity window dan fallback XSDT/RSDT]\n");
    memset(g_buf, 0, BUF_SIZE);

    /* RSDP di luar identity window (8 GiB): ditolak tanpa dereference */
    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, 0x200000000ULL), 0);
    CHECK_EQ(a.valid, 0);

    /* XSDT checksum rusak, RSDT valid -> fallback ke RSDT */
    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 0, 0xFEE00000ULL, 3);
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdt = build_rsdt(g_buf, (uint32_t)spcr);
    g_buf[OFF_XSDT + 9] ^= 0xFF; /* rusakkan checksum XSDT */
    uint64_t rsdp = build_rsdp(g_buf, xsdt, (uint32_t)rsdt, 2);
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK_EQ(a.use_xsdt, 0);
    CHECK_EQ(a.xsdt_phys, 0);
    CHECK(a.rsdt_phys != 0);
    CHECK(acpi_find(&a, "SPCR") != NULL);

    /* XSDT dan RSDT sama-sama rusak -> ACPI tidak tersedia */
    g_buf[OFF_RSDT + 9] ^= 0xFF;
    CHECK_EQ(acpi_init(&a, rsdp), 0);
    CHECK_EQ(a.valid, 0);

    /* XSDT payload bukan kelipatan 8 -> XSDT ditolak */
    memset(g_buf, 0, BUF_SIZE);
    spcr = build_spcr(g_buf, OFF_SPCR, 0, 0xFEE00000ULL, 3);
    xsdt = build_xsdt(g_buf, spcr);
    put32(g_buf + OFF_XSDT + 4, 36 + 12); /* bukan kelipatan 8 */
    g_buf[OFF_XSDT + 9] = 0;
    fix_checksum(g_buf + OFF_XSDT, 36 + 12);
    rsdp = build_rsdp(g_buf, xsdt, 0, 2);
    CHECK_EQ(acpi_init(&a, rsdp), 0);

    /* Length SDT melewati identity window -> ditolak */
    memset(g_buf, 0, BUF_SIZE);
    spcr = build_spcr(g_buf, OFF_SPCR, 0, 0xFEE00000ULL, 3);
    xsdt = build_xsdt(g_buf, spcr);
    put32(g_buf + OFF_XSDT + 4, 0xFFFFFFF0u); /* len raksasa */
    g_buf[OFF_XSDT + 9] = 0;
    fix_checksum(g_buf + OFF_XSDT, 36 + 8);
    rsdp = build_rsdp(g_buf, xsdt, 0, 2);
    CHECK_EQ(acpi_init(&a, rsdp), 0);

    /* Entri XSDT menunjuk alamat di luar window -> dilewati tanpa dereference */
    memset(g_buf, 0, BUF_SIZE);
    xsdt = build_xsdt(g_buf, 0x200000000ULL); /* 8 GiB */
    rsdp = build_rsdp(g_buf, xsdt, 0, 2);
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK(acpi_find(&a, "SPCR") == NULL);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test ACPI/SPCR\n\n");

    if (!alloc_tables()) {
        printf("  FAIL tidak dapat mengalokasikan tabel uji\n");
        return 1;
    }

    test_spcr_io_port();
    test_spcr_mmio();
    test_rsdt_fallback();
    test_failures();
    test_no_spcr();
    test_madt_ok();
    test_madt_trailing_capacity();
    test_madt_failures();
    test_madt_override();
    test_window_and_fallback();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
