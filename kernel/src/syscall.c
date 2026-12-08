/*
 * WowokOS Next - dispatcher system call (N8.3.2)
 *
 * Entry/exit ada di kernel/src/syscall_entry.S; berkas ini hanya berisi
 * kebijakan: inisialisasi MSR, tabel dispatch statis, validasi nomor, dan
 * akuntansi diagnostik.
 *
 * Batas milestone:
 *   - ring 0 saja, tanpa SYSRET, tanpa SWAPGS, tanpa stack switch;
 *   - tidak ada syscall pointer maupun blocking;
 *   - dispatcher dan handler hanya boleh menulis frame->rax.
 *
 * Kontrak IF: stub entry mengembalikan IF pemanggil sebelum memanggil
 * dispatcher. Karena itu dispatcher dapat berjalan dengan IF=0 (bootstrap
 * awal, build TCAL) atau IF=1 (task normal). Setiap mutasi counter dilakukan
 * di critical section irq_save()/irq_restore() yang mempertahankan IF.
 */
#include "wos/syscall.h"
#include "wos/task.h"

#ifdef WOS_HOST_TEST
/* Shim disediakan tests/test_syscall.c. */
extern uint64_t sys_test_irq_save(void);
extern void sys_test_irq_restore(uint64_t flags);
extern int sys_test_if_enabled(void);
extern int sys_test_in_interrupt(void);
extern uint64_t sys_test_ticks(void);
extern uint64_t sys_test_task_id(void);
extern int sys_test_yield(void);
extern int sys_test_cpu_has(const wos_cpu_t *c, int feat);
extern uint64_t sys_test_read_msr(uint32_t msr);
extern void sys_test_write_msr(uint32_t msr, uint64_t value);
extern int sys_test_task_info(wos_task_id_t id, wos_task_info_t *out);

#define SYS_SAVE() sys_test_irq_save()
#define SYS_RESTORE(f) sys_test_irq_restore(f)
#define SYS_IF_ENABLED() sys_test_if_enabled()
#define SYS_IN_ISR() sys_test_in_interrupt()
#define SYS_TICKS() sys_test_ticks()
#define SYS_TASK_ID() sys_test_task_id()
#define SYS_YIELD() sys_test_yield()
#define SYS_CPU_HAS(c, f) sys_test_cpu_has((c), (f))
#define SYS_RDMSR(m) sys_test_read_msr(m)
#define SYS_WRMSR(m, v) sys_test_write_msr((m), (v))
#define SYS_TASK_INFO(id, out) sys_test_task_info((id), (out))
#define SYS_ENTRY_ADDR ((uint64_t)0x1000u)
#else
#include "wos/console.h"
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/task.h"
#include "wos/timer.h"

#define SYS_SAVE() irq_save()
#define SYS_RESTORE(f) irq_restore(f)
#define SYS_IF_ENABLED() irq_interrupts_enabled()
#define SYS_IN_ISR() irq_in_interrupt_context()
#define SYS_TICKS() timer_ticks()
#define SYS_TASK_ID() task_current_id()
#define SYS_YIELD() task_yield()
#define SYS_TASK_INFO(id, out) task_get_info((id), (out))
#define SYS_CPU_HAS(c, f) cpu_has((c), (f))
#define SYS_RDMSR(m) cpu_read_msr(m)
#define SYS_WRMSR(m, v) cpu_write_msr((m), (v))
#define SYS_ENTRY_ADDR ((uint64_t)(uintptr_t)&syscall_entry)
#endif

/* --- MSR --- */
#define MSR_EFER 0xC0000080u
#define MSR_STAR 0xC0000081u
#define MSR_LSTAR 0xC0000082u
#define MSR_FMASK 0xC0000084u

#define EFER_SCE (1ULL << 0)
#define EFER_NXE (1ULL << 11)

/* TF | IF | DF | NT | AC */
#define WOS_SYSCALL_FMASK 0x44700ULL

/* STAR[47:32] = 0x08 -> SYSCALL memuat CS=0x08, SS=0x10. */
#define WOS_SYSCALL_STAR ((uint64_t)0x08u << 32)

/* Kode kegagalan inisialisasi (diagnostik). */
enum {
    SYS_INIT_OK = 0,
    SYS_INIT_NO_CPU = 1,
    SYS_INIT_STAR = 2,
    SYS_INIT_LSTAR = 3,
    SYS_INIT_FMASK = 4,
    SYS_INIT_SCE = 5,
    SYS_INIT_NXE = 6
};

static volatile int g_enabled;
static int g_init_error;

static wos_syscall_stats_t g_st;

#ifndef WOS_HOST_TEST
/* Instrumentasi demo: bila != 0, SYS_NOP berputar selama N tick sehingga
 * preemption timer benar-benar terjadi di tengah syscall. Nol pada produksi. */
volatile uint32_t syscall_demo_delay_ticks;

/* Diisi syscall_probe_preserved() (assembly) untuk uji restorasi rsp. */
volatile uint64_t syscall_probe_rsp_before;
volatile uint64_t syscall_probe_rsp_after;

/* Regresi N8.3.2.1: interrupt paksa di jendela return (lihat stub). */
volatile uint32_t syscall_test_ret_spin;

/* Probe sekali pakai isi slot rsp/ss frame. */
volatile uint32_t syscall_test_frame_probe;
volatile uint64_t syscall_frame_probe_ss;
volatile uint64_t syscall_frame_probe_rsp_delta;

/* Fault injection N8.3.3.2: rusak frame sekali sebelum validasi. */
volatile uint32_t syscall_test_corrupt_frame;

/* Probe ABI enam register (N8.3.3.3): rekam rdi/rsi/rdx/r10/r8/r9 frame. */
volatile uint32_t syscall_test_abi_capture;
volatile uint64_t syscall_abi_captured[6];

/* Kontrol negatif ISR (N8.3.3.4): diisi handler timer, dibaca demo. */
volatile uint32_t syscall_test_isr_arm;
volatile int64_t syscall_isr_ret;
#endif

/* --- akuntansi --- */

static void sys_stat_enter(int if_entry, int if_now, int in_isr)
{
    uint64_t flags = SYS_SAVE();

    g_st.calls++;
    if (if_entry)
        g_st.calls_if1++;
    else
        g_st.calls_if0++;
    if (if_entry != if_now)
        g_st.if_mismatch++;
    if (in_isr)
        g_st.from_isr++;

    /* Saturasi dilaporkan sebagai overflow, bukan underflow. */
    if (g_st.in_dispatch != 0xFFFFFFFFu) {
        g_st.in_dispatch++;
        if (g_st.in_dispatch > g_st.in_dispatch_max)
            g_st.in_dispatch_max = g_st.in_dispatch;
    } else {
        g_st.overflow++;
    }

    SYS_RESTORE(flags);
}

static void sys_stat_leave(void)
{
    uint64_t flags = SYS_SAVE();
    if (g_st.in_dispatch != 0)
        g_st.in_dispatch--;
    else
        g_st.underflow++;
    SYS_RESTORE(flags);
}

static void sys_stat_enosys(void)
{
    uint64_t flags = SYS_SAVE();
    g_st.enosys++;
    SYS_RESTORE(flags);
}

/*
 * Konvensi counter diagnostik: event counter (enosys, from_isr, if_mismatch,
 * bad_frame) adalah uint64_t biasa tanpa saturasi, sama seperti enosys.
 * Hanya in_dispatch (level counter, uint32) yang saturasi. Wrap 2^64 tidak
 * dapat dicapai, dan menambah cabang saturasi di sini akan membuat bad_frame
 * tidak konsisten dengan counter event lain.
 */
static void sys_stat_bad_frame(void)
{
    uint64_t flags = SYS_SAVE();
    g_st.bad_frame++;
    SYS_RESTORE(flags);
}

/* --- validasi integritas frame (N8.3.3.2) --- */

/*
 * Lima field yang diperiksa seluruhnya dibangun stub sendiri, bukan state
 * pemanggil. Karena itu nilainya deterministik dan dapat direkonstruksi.
 */
static int sys_frame_valid(const wos_syscall_frame_t *f)
{
    return f->vector == (uint64_t)WOS_SYSCALL_VECTOR &&
           f->cs == (uint64_t)WOS_SYSCALL_CS &&
           f->ss == (uint64_t)WOS_SYSCALL_SS &&
           f->rsp == (uint64_t)(uintptr_t)f + (uint64_t)WOS_SYSCALL_FRAME_BYTES &&
           (f->rflags & (uint64_t)WOS_RFLAGS_BIT1) != 0;
}

/*
 * Pulihkan field return-critical yang rusak ke nilai tepercaya.
 *
 * Yang dipulihkan dan alasannya:
 *   - rsp : RSP pemanggil SELALU F+176 karena frame dibangun tepat di bawah
 *           RSP pemanggil; nilainya diturunkan dari alamat frame, bukan dari
 *           isi frame, sehingga tidak dapat dipalsukan.
 *   - ss  : selector data kernel 0x10 (GDT slot 2), konstanta.
 *   - cs  : selector kode kernel 0x08 (GDT slot 1), konstanta.
 *   - rflags bit 1 : bit arsitektural wajib; `or` bersifat idempoten untuk
 *           frame yang sah sehingga tidak mengubah perilaku normal.
 *
 * Yang TIDAK dipulihkan: rip (state pemanggil yang sah). rip non-kanonik
 * akan #GP saat IRETQ -> exception_dispatch() -> kpanic: fail closed, bukan
 * normalisasi diam-diam.
 */
static void sys_frame_repair(wos_syscall_frame_t *f)
{
    f->cs = (uint64_t)WOS_SYSCALL_CS;
    f->ss = (uint64_t)WOS_SYSCALL_SS;
    f->rsp = (uint64_t)(uintptr_t)f + (uint64_t)WOS_SYSCALL_FRAME_BYTES;
    f->rflags |= (uint64_t)WOS_RFLAGS_BIT1;
}

/* --- handler (hanya membaca frame; nilai balik ditulis dispatcher) --- */

/*
 * Konversi hasil sukses uint64 -> int64 dengan penolakan eksplisit bila bit
 * 63 akan menyala (N8.3.3.4). Memotong begitu saja akan menghasilkan nilai
 * negatif yang terbaca sebagai -errno, jadi kontrak "sukses < 2^63" ditegakkan
 * di sini, bukan diasumsikan.
 *
 * Cabang tolak ini tidak dapat dicapai dengan nilai nyata: tick 100 Hz butuh
 * ~2.9e9 tahun untuk mencapai 2^63, dan ID task butuh 2^55 pembuatan
 * (generation 56 bit, slot yang mencapai maksimum dipensiunkan permanen).
 * Tetap dibuat eksplisit agar kontraknya tidak implisit, dan agar dapat diuji.
 */
static int64_t sys_result_u64(uint64_t v)
{
    if (v > (uint64_t)WOS_SYSCALL_RESULT_MAX)
        return -(int64_t)WOS_SYS_EINVAL;
    return (int64_t)v;
}

static int64_t sys_nop(wos_syscall_frame_t *f)
{
    (void)f;
    return 0;
}

static int64_t sys_get_task_id(wos_syscall_frame_t *f)
{
    (void)f;
    return sys_result_u64((uint64_t)SYS_TASK_ID());
}

static int64_t sys_get_ticks(wos_syscall_frame_t *f)
{
    (void)f;
    return sys_result_u64((uint64_t)SYS_TICKS());
}

static int64_t sys_yield(wos_syscall_frame_t *f)
{
    (void)f;
    /* Bootstrap bukan task: tidak ada context yang dapat di-yield. */
    if (SYS_TASK_ID() == 0)
        return -(int64_t)WOS_SYS_EBUSY;
    if (!SYS_IF_ENABLED())
        return -(int64_t)WOS_SYS_EBUSY;
    return SYS_YIELD() ? 0 : -(int64_t)WOS_SYS_EBUSY;
}

/*
 * SYS_TASK_QUERY (nr 4): rdi = ID task, rsi = pemilih field.
 *
 * Validasi ID memakai task_get_info() -> slot_by_id(), yaitu sumber kebenaran
 * yang sama dengan scheduler: menolak ID 0, slot di luar WOS_TASK_MAX, slot
 * UNUSED (termasuk yang sudah di-reap), dan ID yang generation-nya tidak
 * cocok dengan slot. Tidak ada akses TCB mentah dan tidak ada mekanisme
 * validasi kedua.
 *
 * Tidak menerima pointer pemanggil, tidak memblokir, tidak mengubah state
 * task. Nilai balik selalu skalar; lihat catatan jangkauan di bawah.
 */
static int64_t sys_task_query(wos_syscall_frame_t *f)
{
    /* Pemilih divalidasi lebih dulu: tidak perlu menyentuh tabel task untuk
     * nomor field yang tidak dikenal. */
    uint64_t field = f->rsi;
    if (field >= (uint64_t)WOS_TASKQ_FIELDS)
        return -(int64_t)WOS_SYS_EINVAL;

    wos_task_info_t info;
    if (!SYS_TASK_INFO((wos_task_id_t)f->rdi, &info))
        return -(int64_t)WOS_SYS_EINVAL;

    switch (field) {
    case WOS_TASKQ_STATE:
        /* wos_task_state_t: 0..4, jauh di bawah INT64_MAX. */
        return sys_result_u64((uint64_t)info.state);
    case WOS_TASKQ_STACK_BYTES:
        /* uint32_t, maksimum WOS_TASK_STACK_MAX (32 KiB). */
        return sys_result_u64((uint64_t)info.stack_size);
    case WOS_TASKQ_GENERATION:
        /* Generation 56 bit -> maksimum 2^56-1, selalu < INT64_MAX; guard
         * tetap dipakai agar kebijakan konversinya seragam. */
        return sys_result_u64((uint64_t)(info.id >> 8));
    default:
        return -(int64_t)WOS_SYS_EINVAL;
    }
}

/* Entri 5..31 sengaja NULL: nomor dicadangkan, hasil -ENOSYS. */
static const wos_syscall_fn_t g_table[WOS_SYS_COUNT] = {
    [WOS_SYS_NOP] = sys_nop,
    [WOS_SYS_GET_TASK_ID] = sys_get_task_id,
    [WOS_SYS_GET_TICKS] = sys_get_ticks,
    [WOS_SYS_YIELD] = sys_yield,
    [WOS_SYS_TASK_QUERY] = sys_task_query,
};

/* --- dispatcher --- */

/*
 * Urutan dispatcher (N8.3.3.2) - urutan ini adalah kontrak dan diuji:
 *
 *   1. f == 0                     -> kembali tanpa akuntansi apa pun
 *   2. baca if_entry / if_now / in_isr
 *   3. sys_stat_enter()           -> akuntansi masuk
 *   4. validasi integritas frame  -> gagal: bad_frame++, repair, -EINVAL, keluar
 *   5. penolakan konteks ISR      -> -EBUSY
 *   6. batas nomor + entri tabel  -> -ENOSYS
 *   7. panggil handler
 *   8. sys_stat_leave()           -> akuntansi keluar
 *
 * Validasi ditempatkan SESUDAH akuntansi masuk agar sys_in_dispatch tetap
 * berpasangan pada setiap jalur keluar (termasuk jalur tolak), dan agar
 * sys_calls tetap berarti "jumlah entri dispatcher" seperti sebelumnya.
 * Konsekuensi yang didokumentasikan: sys_calls_if1/if0 mengklasifikasikan
 * frame yang ditolak memakai bit IF dari frame yang tidak tepercaya; pada
 * produksi sys_bad_frame selalu 0 sehingga klasifikasi itu tetap sahih.
 */
void syscall_dispatch(wos_syscall_frame_t *f)
{
    if (f == 0)
        return;

#ifndef WOS_HOST_TEST
    /* Fault injection N8.3.3.2 (sekali pakai, lihat header). Merusak frame
     * sebelum validasi sehingga jalur tolak benar-benar dieksekusi. */
    if (syscall_test_corrupt_frame != 0) {
        uint32_t mode = syscall_test_corrupt_frame;
        syscall_test_corrupt_frame = 0;
        if (mode == 1) {
            f->rsp = 0;
            f->ss = 0;
        } else if (mode == 2) {
            f->rip = 0x0000800000000000ull; /* non-kanonik: bit47=1, 63:48=0 */
        }
    }
#endif

    /* IF live harus dibaca SEBELUM critical section: irq_save() akan
     * mematikannya dan membuat perbandingan selalu gagal untuk IF=1. */
    int if_entry = (f->rflags & 0x200u) != 0;
    int if_now = SYS_IF_ENABLED();
    int in_isr = SYS_IN_ISR();

    sys_stat_enter(if_entry, if_now, in_isr);

    /* 4. Integritas frame: handler tidak boleh melihat frame yang rusak, dan
     * IRETQ tidak boleh memakai rsp/ss yang tidak tepercaya.
     * WOS_FAULT_SYSCALL_NO_FRAME_GATE hanya untuk kontrol negatif CI: ia
     * membuktikan assertion sys_bad_frame benar-benar bergantung pada
     * gerbang ini, bukan pada kebetulan. */
#ifndef WOS_FAULT_SYSCALL_NO_FRAME_GATE
    if (!sys_frame_valid(f)) {
        sys_stat_bad_frame();
        sys_frame_repair(f);
        f->rax = (uint64_t)(int64_t)(-(int64_t)WOS_SYS_EINVAL);
        sys_stat_leave();
        return;
    }
#endif

    /* 5. Syscall dari ISR berjalan di stack handler yang diinterupsi dan tidak
     * boleh memblokir atau berpindah context: tolak, jangan panic.
     * WOS_FAULT_SYSCALL_ISR_BYPASS hanya untuk kontrol negatif CI. */
#ifndef WOS_FAULT_SYSCALL_ISR_BYPASS
    if (in_isr) {
        f->rax = (uint64_t)(int64_t)(-(int64_t)WOS_SYS_EBUSY);
        sys_stat_leave();
        return;
    }
#endif

    /* 6. Batas nomor dan entri tabel. */
    uint64_t nr = f->rax;
    if (nr >= (uint64_t)WOS_SYS_COUNT || g_table[nr] == 0) {
        sys_stat_enosys();
        f->rax = (uint64_t)(int64_t)(-(int64_t)WOS_SYS_ENOSYS);
        sys_stat_leave();
        return;
    }

#ifndef WOS_HOST_TEST
    /* Demo N8.3.2: perpanjang SYS_NOP supaya timer pasti masuk di tengah
     * syscall dan dua syscall benar-benar tumpang tindih. */
    if (nr == WOS_SYS_NOP && syscall_demo_delay_ticks != 0) {
        uint64_t until = SYS_TICKS() + syscall_demo_delay_ticks;
        while ((int64_t)(SYS_TICKS() - until) < 0)
            __asm__ volatile("pause");
    }

    /* Probe sekali pakai (N8.3.2.1): buktikan slot rsp/ss frame berisi nilai
     * yang dikonsumsi IRETQ. Hanya baca; tidak mengubah frame. */
    if (syscall_test_frame_probe != 0) {
        syscall_test_frame_probe = 0;
        syscall_frame_probe_ss = f->ss;
        syscall_frame_probe_rsp_delta = f->rsp - (uint64_t)(uintptr_t)f;
    }

    /*
     * Probe ABI enam register (N8.3.3.3). Merekam nilai yang TIBA di
     * dispatcher, bukan nilai yang dikembalikan stub: ini membuktikan
     * pemetaan register->slot frame di jalur entry, yang tidak dapat
     * dibuktikan oleh uji preservasi (swap push/pop akan tetap lolos).
     */
    if (syscall_test_abi_capture != 0) {
        syscall_test_abi_capture = 0;
        syscall_abi_captured[0] = f->rdi;
        syscall_abi_captured[1] = f->rsi;
        syscall_abi_captured[2] = f->rdx;
        syscall_abi_captured[3] = f->r10;
        syscall_abi_captured[4] = f->r8;
        syscall_abi_captured[5] = f->r9;
    }
#endif

    /* 7. Handler. */
    int64_t result = g_table[nr](f);
    f->rax = (uint64_t)result;
    /* 8. Akuntansi keluar. */
    sys_stat_leave();
}

/* --- inisialisasi --- */

static void syscall_rollback(void)
{
    uint64_t efer = SYS_RDMSR(MSR_EFER);
    if ((efer & EFER_SCE) != 0)
        SYS_WRMSR(MSR_EFER, efer & ~EFER_SCE);
    g_enabled = 0;
}

int syscall_init(const wos_cpu_t *cpu)
{
    if (g_enabled)
        return 1;

    if (cpu == 0 || !SYS_CPU_HAS(cpu, WOS_FEAT_SYSCALL)) {
        g_init_error = SYS_INIT_NO_CPU;
        return 0;
    }

    uint64_t efer_before = SYS_RDMSR(MSR_EFER);

    /* Konfigurasi entry lebih dulu; SCE diaktifkan paling akhir sehingga
     * tidak ada jendela dengan SYSCALL legal tetapi FMASK/LSTAR belum siap. */
    SYS_WRMSR(MSR_STAR, WOS_SYSCALL_STAR);
    SYS_WRMSR(MSR_LSTAR, SYS_ENTRY_ADDR);
    SYS_WRMSR(MSR_FMASK, WOS_SYSCALL_FMASK);

    if (SYS_RDMSR(MSR_STAR) != WOS_SYSCALL_STAR) {
        g_init_error = SYS_INIT_STAR;
        syscall_rollback();
        return 0;
    }
    if (SYS_RDMSR(MSR_LSTAR) != SYS_ENTRY_ADDR) {
        g_init_error = SYS_INIT_LSTAR;
        syscall_rollback();
        return 0;
    }
    /* Bandingkan hanya bit yang kita set: bit reserved tidak dijamin dapat
     * dibaca kembali persis sama pada semua CPU. */
    if ((SYS_RDMSR(MSR_FMASK) & WOS_SYSCALL_FMASK) != WOS_SYSCALL_FMASK) {
        g_init_error = SYS_INIT_FMASK;
        syscall_rollback();
        return 0;
    }

    SYS_WRMSR(MSR_EFER, efer_before | EFER_SCE);

    uint64_t efer_after = SYS_RDMSR(MSR_EFER);
    if ((efer_after & EFER_SCE) == 0) {
        g_init_error = SYS_INIT_SCE;
        syscall_rollback();
        return 0;
    }
    /* EFER dipakai bersama NXE: penulisan yang salah akan mematikan proteksi
     * halaman. Kegagalan di sini membatalkan seluruh fasilitas. */
    if ((efer_after & EFER_NXE) != (efer_before & EFER_NXE)) {
        g_init_error = SYS_INIT_NXE;
        syscall_rollback();
        return 0;
    }

    g_init_error = SYS_INIT_OK;
    g_enabled = 1;
    return 1;
}

int syscall_enabled(void)
{
    return g_enabled;
}

void syscall_get_stats(wos_syscall_stats_t *out)
{
    if (out == 0)
        return;
    uint64_t flags = SYS_SAVE();
    *out = g_st;
    out->enabled = g_enabled ? 1 : 0;
    SYS_RESTORE(flags);
}

#ifndef WOS_HOST_TEST
void syscall_dump(void)
{
    wos_syscall_stats_t st;
    syscall_get_stats(&st);

    kprintf_kv("sys_enabled", (uint64_t)st.enabled);
    kprintf_kv("sys_init_error", (uint64_t)g_init_error);
    kprintf_kv("sys_calls", st.calls);
    kprintf_kv("sys_calls_if1", st.calls_if1);
    kprintf_kv("sys_calls_if0", st.calls_if0);
    kprintf_kv("sys_in_dispatch", st.in_dispatch);
    kprintf_kv("sys_in_dispatch_max", st.in_dispatch_max);
    kprintf_kv("sys_overflow", st.overflow);
    kprintf_kv("sys_underflow", st.underflow);
    kprintf_kv("sys_if_mismatch", st.if_mismatch);
    kprintf_kv("sys_from_isr", st.from_isr);
    kprintf_kv("sys_enosys", st.enosys);
    kprintf_kv("sys_bad_frame", st.bad_frame);
    kprintf_kv("sys_table_entries", (uint64_t)WOS_SYS_COUNT);
}
#endif

#ifdef WOS_HOST_TEST
void syscall_test_reset(void)
{
    uint64_t flags = SYS_SAVE();
    g_st = (wos_syscall_stats_t){0};
    g_enabled = 0;
    g_init_error = SYS_INIT_OK;
    SYS_RESTORE(flags);
}

void syscall_test_set_in_dispatch(uint32_t value)
{
    uint64_t flags = SYS_SAVE();
    g_st.in_dispatch = value;
    SYS_RESTORE(flags);
}

void syscall_test_leave(void)
{
    sys_stat_leave();
}
#endif
