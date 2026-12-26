#ifndef WOS_APIC_H
#define WOS_APIC_H

#include <stdint.h>

#include "wos/madt.h"

/*
 * Local APIC (xAPIC) dan I/O APIC — N7.5b.
 *
 * Seluruh logika di sini bekerja lewat akses register abstrak (`lapic_io_t`,
 * `ioapic_io_t`) sehingga dapat diuji di host tanpa MMIO sungguhan.
 *
 * Pada N7.5b:
 *   - Local APIC TIDAK diaktifkan secara software (SVR.EN = 0).
 *   - Semua LVT dimask dan TPR = 0xFF.
 *   - Semua redirection entry I/O APIC dimask.
 *   - Tidak ada `sti`.
 */

/* --- Local APIC: offset byte pada halaman MMIO --- */
#define WOS_LAPIC_ID 0x020
#define WOS_LAPIC_VERSION 0x030
#define WOS_LAPIC_TPR 0x080
#define WOS_LAPIC_EOI 0x0B0
#define WOS_LAPIC_SVR 0x0F0
#define WOS_LAPIC_ESR 0x280
#define WOS_LAPIC_TIMER_INITIAL 0x380
#define WOS_LAPIC_TIMER_CURRENT 0x390
#define WOS_LAPIC_TIMER_DIVIDE 0x3E0
#define WOS_LAPIC_ISR_BASE 0x100
#define WOS_LAPIC_ISR_STRIDE 0x010
#define WOS_LAPIC_LVT_TIMER 0x320
#define WOS_LAPIC_LVT_BASE 0x320
#define WOS_LAPIC_LVT_STRIDE 0x010
#define WOS_LAPIC_LVT_CMCI 0x2F0

#define WOS_LAPIC_SVR_ENABLE 0x00000100u
#define WOS_LAPIC_LVT_MASK 0x00010000u
#define WOS_LAPIC_LVT_PERIODIC 0x00020000u /* bit 17 mode timer */
#define WOS_LAPIC_VERSION_MIN 0x10u
#define WOS_LAPIC_VERSION_MAX 0x4Fu
#define WOS_LAPIC_MAX_LVT_MIN 5u /* timer..error */

/* --- IA32_APIC_BASE --- */
#define WOS_APIC_BASE_MSR 0x1Bu
#define WOS_APIC_BASE_ENABLE (1ULL << 11)
#define WOS_APIC_BASE_X2APIC (1ULL << 10)
#define WOS_APIC_BASE_BSP (1ULL << 8)
#define WOS_APIC_BASE_MASK 0x000FFFFFFFFFF000ULL
#define WOS_APIC_DEFAULT_PHYS 0xFEE00000u
#define WOS_APIC_PAGE_SIZE 0x1000u

/* --- I/O APIC: nomor register (bukan offset byte) --- */
#define WOS_IOAPIC_REG_ID 0x00
#define WOS_IOAPIC_REG_VER 0x01
#define WOS_IOAPIC_REG_REDTBL 0x10

#define WOS_IOAPIC_REDIR_MASK 0x00010000u
#define WOS_IOAPIC_MAX_REDIR 240u
#define WOS_IOAPIC_VER_MIN 0x01u
#define WOS_IOAPIC_VER_MAX 0x3Fu

typedef struct {
    void *ctx;
    uint32_t (*read)(void *ctx, uint32_t offset);
    void (*write)(void *ctx, uint32_t offset, uint32_t value);
} lapic_io_t;

typedef struct {
    void *ctx;
    uint32_t (*read_reg)(void *ctx, uint8_t index);
    void (*write_reg)(void *ctx, uint8_t index, uint32_t value);
} ioapic_io_t;

typedef struct {
    int present;
    int ready;
    int mmio_mapped;
    uint64_t mmio_va;
    uint64_t phys;

    uint64_t base_msr;
    int enabled_msr;
    int x2apic_msr;
    int bsp;

    uint32_t apic_id;
    uint32_t version;  /* hanya byte versi */
    uint32_t max_lvt;  /* indeks LVT tertinggi yang didukung */
    uint32_t svr;      /* nilai yang dibaca kembali */
    uint32_t tpr;
    uint32_t lvt_masked;
    int enabled; /* SVR.EN — harus 0 pada N7.5b */
} lapic_state_t;

typedef struct {
    int present;
    int ready;
    int mmio_mapped;
    uint64_t mmio_va;
    uint32_t phys;
    uint32_t madt_id;
    int id_matches;

    uint32_t id;
    uint32_t version;
    uint32_t redir_count;
    uint32_t gsi_base;
    uint32_t masked_count;
} ioapic_state_t;

typedef enum {
    WOS_APIC_OK = 0,
    WOS_APIC_NO_CPUID,        /* CPUID tidak menyediakan APIC */
    WOS_APIC_DISABLED,        /* IA32_APIC_BASE.EN = 0 */
    WOS_APIC_X2APIC,          /* x2APIC aktif — belum didukung */
    WOS_APIC_BAD_ADDRESS,     /* alamat LAPIC tidak masuk akal */
    WOS_APIC_MSR_UNAVAILABLE, /* CPUID tidak menyediakan MSR/APIC: MSR tidak dibaca */
    WOS_APIC_MSR_RESERVED,    /* bit reserved IA32_APIC_BASE aktif */
    WOS_APIC_BAD_MODE,        /* kombinasi EN=0, EXTD=1 tidak valid */
    WOS_APIC_BAD_MAXPHYADDR   /* MAXPHYADDR malformed (di luar 36..52) */
} apic_status_t;

typedef struct {
    apic_status_t status;
    uint64_t phys;
    int madt_mismatch; /* MADT dan MSR berbeda */
    int used_override; /* memakai entri Local APIC Address Override */
} apic_platform_result_t;

const char *apic_status_name(apic_status_t s);

/*
 * Menentukan alamat fisik Local APIC dari CPUID + IA32_APIC_BASE + MADT.
 * Murni: seluruh masukan diberikan pemanggil.
 */
void apic_platform_check(int cpuid_apic, int msr_valid, uint64_t apic_base_msr,
                         uint32_t max_phyaddr, int max_phyaddr_valid,
                         uint64_t madt_addr, int madt_addr_overridden,
                         apic_platform_result_t *out);

/* ACPI-04: bila topology IOAPIC dari MADT tidak lengkap, paksa hasil menjadi
 * BAD_ADDRESS (fallback PIC) sebelum apic_platform_init menyentuh MMIO. */
void apic_platform_require_complete_topology(apic_platform_result_t *pr,
                                             int topology_complete);

/* 1 bila alamat I/O APIC dari MADT layak dipetakan. */
int apic_ioapic_addr_valid(uint32_t addr);

/* 1 bila MADT memuat setidaknya satu Local APIC dan satu I/O APIC. */
int apic_madt_validate(const madt_info_t *m, const char **why);

/*
 * Inisialisasi Local APIC xAPIC: baca ID/version, mask seluruh LVT,
 * set TPR = 0xFF, program spurious vector 0xFF TANPA mengaktifkan APIC.
 * Mengembalikan 1 bila seluruh register terbaca masuk akal dan readback
 * sesuai.
 */
int lapic_init(lapic_state_t *st, const lapic_io_t *io);

/* Mengaktifkan APIC secara software (SVR.EN). Tidak dipanggil pada N7.5b. */
int lapic_enable(lapic_state_t *st, const lapic_io_t *io);

/*
 * Inisialisasi I/O APIC: baca ID/version, hitung jumlah redirection entry,
 * lalu mask seluruh entry dan verifikasi readback.
 */
int ioapic_init(ioapic_state_t *st, const ioapic_io_t *io, uint32_t gsi_base);

/* Membaca ulang seluruh redirection entry dan menghitung yang masih dimask.
 * Dipakai untuk membuktikan tidak ada entry yang ter-unmask setelah interrupt
 * diaktifkan. */
uint32_t ioapic_count_masked(const ioapic_state_t *st, const ioapic_io_t *io);

/*
 * Encoding redirection entry (murni, diuji host).
 * low:  vector | polarity<<13 | trigger<<15 | mask<<16
 * high: destination APIC ID << 24
 */
uint32_t ioapic_redir_low(uint32_t vector, int polarity, int trigger, int masked);
uint32_t ioapic_redir_high(uint32_t dest_apic_id);

#endif /* WOS_APIC_H */
