#ifndef WOS_APIC_HW_H
#define WOS_APIC_HW_H

#include <stdint.h>

#include "wos/apic.h"
#include "wos/cpu.h"
#include "wos/irqroute.h"
#include "wos/madt.h"
#include "wos/pmm.h"
#include "wos/vmm.h"

/*
 * Glue kernel untuk N7.5b: memetakan MMIO APIC lewat VMM, menginisialisasi
 * LAPIC dan I/O APIC, lalu membangun tabel routing.
 *
 * Tidak ada `sti`, tidak ada unmask, tidak ada timer.
 */

#define WOS_APIC_MAX_IOAPIC 4

typedef struct {
    int cpuid_apic;
    int cpuid_x2apic;
    uint64_t base_msr;
    apic_status_t status;
    int madt_mismatch;
    int used_override;

    int madt_ok;
    const char *madt_reason;

    uint64_t lapic_phys;
    uint64_t lapic_va;
    vmm_mmio_stat_t lapic_mmio;

    lapic_state_t lapic;
    uint32_t boot_apic_id;
    int lapic_id_matches_cpuid;
    int lapic_id_in_madt;
    int lapic_processor_enabled;

    ioapic_state_t ioapic[WOS_APIC_MAX_IOAPIC];
    vmm_mmio_stat_t ioapic_mmio[WOS_APIC_MAX_IOAPIC];
    int ioapic_count;

    irq_routing_t routing;

    int apic_ready;
    int fallback_pic; /* PIC tetap dipakai, tetap dimask */
    int mmio_failed;
    int eoi_count;   /* EOI LAPIC terkirim; 0 pada N7.5b */
    int irq1_active; /* 0 pada N7.5b */
} apic_state_t;

/*
 * 1 bila LAPIC dan setidaknya satu I/O APIC siap. 0 berarti `fallback_pic`
 * diset dan PIC tetap dimask — kernel tetap boleh lanjut boot.
 */
int apic_platform_init(apic_state_t *st, const wos_cpu_t *cpu, const madt_info_t *madt,
                       pmm_t *pmm, const apic_platform_result_t *pr);

void apic_dump(const apic_state_t *st);

/* --- akses register untuk subsistem lain (timer N7.5c) ---
 * Memakai jalur MMIO yang sama dengan inisialisasi, bukan pointer mentah,
 * supaya validasi halaman UC tetap satu tempat. */
uint32_t apic_lapic_read(const apic_state_t *st, uint32_t off);
void apic_lapic_write(const apic_state_t *st, uint32_t off, uint32_t value);
void apic_lapic_eoi(const apic_state_t *st);
int apic_lapic_enable(apic_state_t *st);
int apic_set_tpr(apic_state_t *st, uint32_t tpr);

/* Vektor tertinggi yang sedang in-service di LAPIC, 0 bila tidak ada. */
uint32_t apic_lapic_in_service(const apic_state_t *st);

/* Membaca ulang redirection entry dan menghitung yang masih dimask. */
int apic_ioapic_recheck(const apic_state_t *st, uint32_t *masked_out, uint32_t *total_out);

/*
 * Memprogram satu redirection entry: entry dimask lebih dulu, destination dan
 * konfigurasi ditulis, seluruh field diverifikasi lewat readback, dan entry
 * hanya di-unmask bila `unmask` = 1. 1 bila berhasil dan verifikasi cocok.
 */
int apic_ioapic_route(apic_state_t *st, int ioapic_index, uint32_t redir_index,
                      uint32_t vector, int polarity, int trigger, int unmask);

#endif /* WOS_APIC_HW_H */
