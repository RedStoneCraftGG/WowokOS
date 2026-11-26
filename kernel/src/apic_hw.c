/*
 * WowokOS Next - APIC xAPIC + I/O APIC di atas MMIO (N7.5b)
 *
 * Strategi pemetaan MMIO:
 *
 *   0xFEC00000 (I/O APIC) dan 0xFEE00000 (Local APIC) sudah berada di dalam
 *   jendela identitas 0..8 GiB yang dibangun loader dengan halaman 2 MiB.
 *   Alamat itu TIDAK dipetakan ulang di VA lain, karena pemetaan kedua untuk
 *   alamat fisik yang sama dengan cache type berbeda akan menghasilkan alias
 *   yang tidak konsisten. Yang dilakukan: halaman 2 MiB yang menaungi APIC
 *   dipecah menjadi 512 entri 4 KiB dengan atribut identik, lalu HANYA
 *   halaman register APIC yang diubah menjadi UC (PCD|PWT). Seluruh halaman
 *   lain di region itu tetap seperti sebelumnya.
 *
 * Tidak ada `sti` di file ini dan tidak ada redirection entry yang di-unmask.
 */
#include "wos/apic_hw.h"
#include "wos/console.h"
#include "wos/irq.h"
#include "wos/irqres.h"
#include "wos/log.h"
#include "wos/string.h"

/* --- akses MMIO --- */

static uint32_t lapic_mmio_read(void *ctx, uint32_t off)
{
    if ((off & 3u) != 0 || off >= WOS_APIC_PAGE_SIZE)
        return 0xFFFFFFFFu;
    return ((volatile uint32_t *)ctx)[off >> 2];
}

static void lapic_mmio_write(void *ctx, uint32_t off, uint32_t value)
{
    if ((off & 3u) != 0 || off >= WOS_APIC_PAGE_SIZE)
        return;
    ((volatile uint32_t *)ctx)[off >> 2] = value;
}

static uint32_t ioapic_mmio_read(void *ctx, uint8_t index)
{
    volatile uint32_t *p = (volatile uint32_t *)ctx;
    p[0] = index;   /* IOREGSEL */
    return p[4];    /* IOWIN (0x10) */
}

static void ioapic_mmio_write(void *ctx, uint8_t index, uint32_t value)
{
    volatile uint32_t *p = (volatile uint32_t *)ctx;
    p[0] = index;
    p[4] = value;
}

static void mmio_fail(apic_state_t *st, const char *why)
{
    klog(WOS_LOG_WARN, why);
    st->mmio_failed = 1;
    st->fallback_pic = 1;
    st->apic_ready = 0;
}

int apic_platform_init(apic_state_t *st, const wos_cpu_t *cpu, const madt_info_t *madt,
                       pmm_t *pmm)
{
    if (st == 0 || cpu == 0 || pmm == 0)
        return 0;

    memset(st, 0, sizeof(*st));

    st->cpuid_apic = cpu_has(cpu, WOS_FEAT_APIC);
    st->cpuid_x2apic = cpu_has(cpu, WOS_FEAT_X2APIC);
    st->base_msr = cpu_read_msr(WOS_APIC_BASE_MSR);
    /* CPUID.1:EBX[31:24] = initial APIC ID prosesor yang menjalankan kode. */
    st->boot_apic_id = (cpu->f_ebx >> 24) & 0xFFu;

#ifdef WOS_FAULT_APIC_NONE
    /* Simulasi platform tanpa APIC, dipakai uji fallback CI. */
    st->status = WOS_APIC_NO_CPUID;
    st->fallback_pic = 1;
    return 0;
#endif

    apic_platform_result_t pr;
    apic_platform_check(st->cpuid_apic, st->base_msr,
                        madt ? madt->local_apic_address : 0,
                        madt ? madt->address_overridden : 0, &pr);

    st->status = pr.status;
    st->madt_mismatch = pr.madt_mismatch;
    st->used_override = pr.used_override;
    st->lapic_phys = pr.phys;

    if (pr.status != WOS_APIC_OK) {
        st->fallback_pic = 1;
        return 0;
    }

    st->madt_ok = apic_madt_validate(madt, &st->madt_reason);
    if (!st->madt_ok) {
        st->fallback_pic = 1;
        return 0;
    }

#ifdef WOS_FAULT_APIC_MMIO
    mmio_fail(st, "fault injection: pemetaan MMIO APIC dipaksa gagal");
    return 0;
#endif

    /* --- Local APIC --- */
    if (!vmm_map_mmio(pmm, st->lapic_phys, WOS_APIC_PAGE_SIZE, &st->lapic_va,
                      &st->lapic_mmio)) {
        mmio_fail(st, "gagal memetakan MMIO Local APIC");
        return 0;
    }

    lapic_io_t lio = { (void *)(uintptr_t)st->lapic_va, lapic_mmio_read, lapic_mmio_write };
    if (!lapic_init(&st->lapic, &lio)) {
        klog(WOS_LOG_WARN, "register Local APIC tidak valid atau tidak menanggapi");
        st->fallback_pic = 1;
        return 0;
    }
    st->lapic.mmio_mapped = 1;
    st->lapic.mmio_va = st->lapic_va;
    st->lapic.phys = st->lapic_phys;
    st->lapic.base_msr = st->base_msr;
    st->lapic.enabled_msr = (st->base_msr & WOS_APIC_BASE_ENABLE) != 0;
    st->lapic.x2apic_msr = (st->base_msr & WOS_APIC_BASE_X2APIC) != 0;
    st->lapic.bsp = (st->base_msr & WOS_APIC_BASE_BSP) != 0;

    /* Validasi APIC ID: register MMIO harus cocok dengan CPUID, dan prosesor
     * ini harus tercatat di MADT. */
    st->lapic_id_matches_cpuid = (st->lapic.apic_id == st->boot_apic_id);
    if (!st->lapic_id_matches_cpuid) {
        klog(WOS_LOG_WARN, "APIC ID di MMIO tidak cocok dengan CPUID; MMIO curiga");
        st->fallback_pic = 1;
        return 0;
    }
    for (int i = 0; i < madt->lapic_count; i++) {
        if (madt->lapic[i].apic_id == st->lapic.apic_id) {
            st->lapic_id_in_madt = 1;
            st->lapic_processor_enabled = (madt->lapic[i].flags & 1u) != 0;
            break;
        }
    }
    if (!st->lapic_id_in_madt)
        klog(WOS_LOG_WARN, "APIC ID tidak tercatat di MADT; melanjutkan dengan hati-hati");
    if (st->lapic_id_in_madt && !st->lapic_processor_enabled)
        klog(WOS_LOG_WARN, "prosesor ditandai disabled di MADT");

    /* --- I/O APIC --- */
    for (int i = 0; i < madt->ioapic_count && i < WOS_APIC_MAX_IOAPIC; i++) {
        uint32_t addr = madt->ioapic[i].address;
        if (!apic_ioapic_addr_valid(addr)) {
            klog(WOS_LOG_WARN, "alamat I/O APIC di MADT tidak valid; dilewati");
            continue;
        }

        uint64_t va = 0;
        vmm_mmio_stat_t ms;
        memset(&ms, 0, sizeof(ms));
        if (!vmm_map_mmio(pmm, addr, WOS_APIC_PAGE_SIZE, &va, &ms)) {
            klog(WOS_LOG_WARN, "gagal memetakan MMIO I/O APIC; dilewati");
            continue;
        }

        ioapic_io_t oio = { (void *)(uintptr_t)va, ioapic_mmio_read, ioapic_mmio_write };
        ioapic_state_t *ios = &st->ioapic[st->ioapic_count];
        if (!ioapic_init(ios, &oio, madt->ioapic[i].gsi_base)) {
            klog(WOS_LOG_WARN, "register I/O APIC tidak valid; dilewati");
            continue;
        }
        ios->mmio_mapped = 1;
        ios->mmio_va = va;
        ios->phys = addr;
        ios->madt_id = madt->ioapic[i].id;
        ios->id_matches = (ios->id == ios->madt_id);
        st->ioapic_mmio[st->ioapic_count] = ms;
        st->ioapic_count++;
    }

    if (st->ioapic_count == 0) {
        klog(WOS_LOG_WARN, "tidak ada I/O APIC yang dapat dipakai");
        st->fallback_pic = 1;
        return 0;
    }

    irq_routing_build(&st->routing, madt, st->ioapic, st->ioapic_count,
                      WOS_VEC_DEV_BASE);

    /* Rentang GSI yang valid dipublikasikan ke registry resource. Tanpa ini
     * setiap klaim GSI akan ditolak, jadi kegagalan di sini harus terlihat
     * dan menurunkan sistem ke fallback PIC. */
    irqres_ioapic_t ranges[WOS_APIC_MAX_IOAPIC];
    for (int i = 0; i < st->ioapic_count; i++) {
        ranges[i].ioapic = i;
        ranges[i].gsi_base = st->ioapic[i].gsi_base;
        ranges[i].redir_count = st->ioapic[i].redir_count;
    }
    if (!irqres_set_ioapics(ranges, st->ioapic_count)) {
        klog(WOS_LOG_ERROR, "rentang GSI I/O APIC tidak dapat didaftarkan");
        st->fallback_pic = 1;
        return 0;
    }

    /* Interrupt global wajib masih mati; kalau tidak, konfigurasi ini tidak
     * lagi bisa dianggap aman. */
    if (irq_interrupts_enabled()) {
        klog(WOS_LOG_ERROR, "RFLAGS.IF aktif padahal belum diizinkan");
        st->fallback_pic = 1;
        return 0;
    }

    st->apic_ready = 1;
    st->fallback_pic = 0;
    return 1;
}

uint32_t apic_lapic_read(const apic_state_t *st, uint32_t off)
{
    if (st == 0 || !st->lapic.mmio_mapped)
        return 0xFFFFFFFFu;
    return lapic_mmio_read((void *)(uintptr_t)st->lapic.mmio_va, off);
}

void apic_lapic_write(const apic_state_t *st, uint32_t off, uint32_t value)
{
    if (st == 0 || !st->lapic.mmio_mapped)
        return;
    lapic_mmio_write((void *)(uintptr_t)st->lapic.mmio_va, off, value);
}

void apic_lapic_eoi(const apic_state_t *st)
{
    /* EOI adalah tulis 0 ke register EOI; nilainya diabaikan. */
    apic_lapic_write(st, WOS_LAPIC_EOI, 0);
}

int apic_lapic_enable(apic_state_t *st)
{
    if (st == 0 || !st->lapic.ready)
        return 0;
    lapic_io_t io = { (void *)(uintptr_t)st->lapic.mmio_va, lapic_mmio_read,
                      lapic_mmio_write };
    return lapic_enable(&st->lapic, &io);
}

int apic_set_tpr(apic_state_t *st, uint32_t tpr)
{
    if (st == 0 || !st->lapic.mmio_mapped)
        return 0;
    apic_lapic_write(st, WOS_LAPIC_TPR, tpr);
    uint32_t rb = apic_lapic_read(st, WOS_LAPIC_TPR);
    st->lapic.tpr = rb;
    return (rb & 0xFFu) == (tpr & 0xFFu);
}

uint32_t apic_lapic_in_service(const apic_state_t *st)
{
    if (st == 0 || !st->lapic.mmio_mapped)
        return 0;
    for (int i = 7; i >= 0; i--) {
        uint32_t v = apic_lapic_read(st, WOS_LAPIC_ISR_BASE + (uint32_t)i * WOS_LAPIC_ISR_STRIDE);
        if (v != 0) {
            for (int bit = 31; bit >= 0; bit--) {
                if (v & (1u << bit))
                    return (uint32_t)(i * 32 + bit);
            }
        }
    }
    return 0;
}

int apic_ioapic_recheck(const apic_state_t *st, uint32_t *masked_out, uint32_t *total_out)
{
    if (st == 0)
        return 0;
    uint32_t masked = 0, total = 0;
    for (int i = 0; i < st->ioapic_count; i++) {
        if (!st->ioapic[i].mmio_mapped)
            continue;
        ioapic_io_t io = { (void *)(uintptr_t)st->ioapic[i].mmio_va, ioapic_mmio_read,
                           ioapic_mmio_write };
        masked += ioapic_count_masked(&st->ioapic[i], &io);
        total += st->ioapic[i].redir_count;
    }
    if (masked_out)
        *masked_out = masked;
    if (total_out)
        *total_out = total;
    return 1;
}

int apic_ioapic_route(apic_state_t *st, int ioapic_index, uint32_t redir_index,
                      uint32_t vector, int polarity, int trigger, int unmask)
{
    if (st == 0 || ioapic_index < 0 || ioapic_index >= st->ioapic_count)
        return 0;

    ioapic_state_t *io_st = &st->ioapic[ioapic_index];
    if (!io_st->mmio_mapped || redir_index >= io_st->redir_count)
        return 0;

    volatile uint32_t *base = (volatile uint32_t *)(uintptr_t)io_st->mmio_va;
    uint8_t lo_idx = (uint8_t)(WOS_IOAPIC_REG_REDTBL + redir_index * 2);
    uint8_t hi_idx = (uint8_t)(lo_idx + 1);

    uint32_t dest = (uint32_t)st->lapic.apic_id;
    uint32_t lo_masked = ioapic_redir_low(vector, polarity, trigger, 1);
    uint32_t hi = ioapic_redir_high(dest);

    /* 1. Mask dulu sebelum mengubah konfigurasi apa pun. */
    base[0] = lo_idx;
    base[4] = lo_masked;

    /* 2. Destination lebih dulu, baru konfigurasi; keduanya masih masked. */
    base[0] = hi_idx;
    base[4] = hi;
    base[0] = lo_idx;
    base[4] = lo_masked;

    /* 3. Verifikasi keadaan masked sebelum di-unmask. */
    base[0] = lo_idx;
    uint32_t rb_lo = base[4];
    base[0] = hi_idx;
    uint32_t rb_hi = base[4];
    if ((rb_lo & WOS_IOAPIC_REDIR_MASK) == 0 || (rb_hi & 0xFF000000u) != hi)
        return 0;

    if (!unmask)
        return (rb_lo & 0xFFu) == (vector & 0xFFu);

    /* 4. Unmask paling akhir, lalu verifikasi seluruh field. */
    uint32_t lo = ioapic_redir_low(vector, polarity, trigger, 0);
    base[0] = lo_idx;
    base[4] = lo;
    base[0] = lo_idx;
    rb_lo = base[4];
    base[0] = hi_idx;
    rb_hi = base[4];

    uint32_t want_pol = (polarity == WOS_MADT_POLARITY_LOW) ? (1u << 13) : 0;
    uint32_t want_trig = (trigger == WOS_MADT_TRIGGER_LEVEL) ? (1u << 15) : 0;

    if ((rb_lo & 0xFFu) != (vector & 0xFFu))
        return 0;
    if (rb_lo & WOS_IOAPIC_REDIR_MASK)
        return 0;
    if ((rb_lo & (1u << 13)) != want_pol)
        return 0;
    if ((rb_lo & (1u << 15)) != want_trig)
        return 0;
    if ((rb_lo & 0x0700u) != 0) /* delivery mode fixed */
        return 0;
    if ((rb_lo & 0x0800u) != 0) /* destination mode physical */
        return 0;
    if (((rb_hi >> 24) & 0xFFu) != (dest & 0xFFu))
        return 0;

    return 1;
}

void apic_dump(const apic_state_t *st)
{
    kputs("\n-- apic --\n");
    kprintf_kv("apic_cpuid_apic", st->cpuid_apic ? 1 : 0);
    kprintf_kv("apic_cpuid_x2apic", st->cpuid_x2apic ? 1 : 0);
    kprintf_kh("apic_base_msr", st->base_msr);
    kputs("  apic_status = ");
    kputs(apic_status_name(st->status));
    kputs("\n");
    kprintf_kv("apic_madt_ok", st->madt_ok ? 1 : 0);
    kputs("  apic_madt_reason = ");
    kputs(st->madt_reason ? st->madt_reason : "-");
    kputs("\n");
    kprintf_kv("apic_madt_mismatch", st->madt_mismatch ? 1 : 0);
    kprintf_kv("apic_used_override", st->used_override ? 1 : 0);
    kprintf_kv("apic_mmio_failed", st->mmio_failed ? 1 : 0);
    kprintf_kv("apic_ready", st->apic_ready ? 1 : 0);
    kprintf_kv("apic_fallback_pic", st->fallback_pic ? 1 : 0);
    kprintf_kv("apic_eoi_count", st->eoi_count);
    kprintf_kv("apic_irq1_active", st->irq1_active ? 1 : 0);
    kprintf_kv("apic_irq_global_enabled", irq_interrupts_enabled() ? 1 : 0);

    kprintf_kh("apic_lapic_phys", st->lapic_phys);
    kprintf_kh("apic_lapic_va", st->lapic_va);
    kprintf_kv("apic_lapic_mmio_pages", st->lapic_mmio.pages);
    kprintf_kv("apic_lapic_mmio_split", st->lapic_mmio.split_pages);
    kprintf_kv("apic_lapic_mmio_tables", st->lapic_mmio.table_pages);
    kprintf_kv("apic_lapic_id", st->lapic.apic_id);
    kprintf_kh("apic_lapic_version", st->lapic.version);
    kprintf_kv("apic_lapic_max_lvt", st->lapic.max_lvt);
    kprintf_kh("apic_lapic_svr", st->lapic.svr);
    kprintf_kv("apic_lapic_enabled", st->lapic.enabled ? 1 : 0);
    kprintf_kh("apic_lapic_tpr", st->lapic.tpr);
    kprintf_kv("apic_lapic_lvt_masked", st->lapic.lvt_masked);
    kprintf_kv("apic_boot_apic_id", st->boot_apic_id);
    kprintf_kv("apic_lapic_id_matches", st->lapic_id_matches_cpuid ? 1 : 0);
    kprintf_kv("apic_lapic_in_madt", st->lapic_id_in_madt ? 1 : 0);
    kprintf_kv("apic_lapic_processor_enabled", st->lapic_processor_enabled ? 1 : 0);

    kprintf_kv("apic_ioapic_count", (uint64_t)st->ioapic_count);
    for (int i = 0; i < st->ioapic_count; i++) {
        const ioapic_state_t *io = &st->ioapic[i];
        kputs("  ioapic[");
        kputdec((uint64_t)i);
        kputs("] id=");
        kputdec(io->id);
        kputs(" madt_id=");
        kputdec(io->madt_id);
        kputs(" id_match=");
        kputdec(io->id_matches ? 1 : 0);
        kputs(" version=");
        kputhex(io->version);
        kputs(" gsi_base=");
        kputdec(io->gsi_base);
        kputs(" redir=");
        kputdec(io->redir_count);
        kputs(" masked=");
        kputdec(io->masked_count);
        kputs(" phys=");
        kputhex(io->phys);
        kputs(" mmio_split=");
        kputdec(st->ioapic_mmio[i].split_pages);
        kputs("\n");
    }

    kprintf_kv("irq_route_valid", (uint64_t)st->routing.valid_count);
    kprintf_kv("irq_route_cascade", (uint64_t)st->routing.cascade_count);
    kprintf_kv("irq_route_no_gsi", (uint64_t)st->routing.no_gsi_count);
    kprintf_kv("irq_route_conflicts", (uint64_t)irq_routing_conflicts(&st->routing));

    for (int i = 0; i < WOS_IRQ_ROUTE_MAX; i++) {
        const irq_route_t *r = &st->routing.route[i];
        kputs("  route[");
        kputdec((uint64_t)i);
        kputs("] irq=");
        kputdec(r->irq);
        kputs(" gsi=");
        kputdec(r->gsi);
        kputs(" vector=");
        kputhex(r->vector);
        kputs(" ioapic=");
        if (r->ioapic < 0)
            kputs("-");
        else
            kputdec((uint64_t)r->ioapic);
        kputs(" redir=");
        kputdec(r->redir);
        kputs(" polarity=");
        kputs(madt_polarity_name(r->polarity));
        kputs(" trigger=");
        kputs(madt_trigger_name(r->trigger));
        kputs(" status=");
        kputs(irq_route_status_name(r->status));
        kputs("\n");
    }
}
