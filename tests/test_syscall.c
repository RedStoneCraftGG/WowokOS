/*
 * WowokOS Next - unit test system call (N8.3.2)
 *
 * Seluruh test di sini HOST test. Yang dibuktikan: layout frame, kebijakan
 * dispatch, validasi nomor, akuntansi counter, dan urutan inisialisasi MSR.
 *
 * TIDAK dibuktikan di sini: instruksi SYSCALL, IRETQ, sanitasi RFLAGS oleh
 * stub, atau restorasi register oleh assembly. Itu hanya dapat dibuktikan di
 * QEMU (lihat demo syscall di kernel/src/main.c).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/cpu.h"
#include "wos/syscall.h"
#include "wos/task.h"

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
        long long _a = (long long)(a);                                  \
        long long _b = (long long)(b);                                  \
        if (_a == _b) {                                                 \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s == %s (%lld != %lld)\n", __FILE__, \
                   __LINE__, #a, #b, _a, _b);                           \
        }                                                               \
    } while (0)

/* ------------------------- shim host ------------------------- */

static int g_if = 1;
static int g_in_isr;
static uint64_t g_ticks = 1000;
static uint64_t g_task_id;
static int g_yield_result = 1;

/*
 * Tabel task palsu untuk SYS_TASK_QUERY (N8.3.3.3). Meniru kontrak
 * slot_by_id(): ID 0 tidak valid, slot di luar WOS_TASK_MAX tidak valid,
 * slot yang tidak ada (UNUSED/retired) tidak valid, dan ID harus cocok
 * persis sehingga generation lama tidak dapat mengueri task baru.
 */
#define FAKE_TASK_MAX 6
typedef struct {
    wos_task_id_t id;
    wos_task_state_t state;
    uint32_t stack_size;
} fake_task_t;

static fake_task_t g_fake[FAKE_TASK_MAX];
static int g_fake_n;

static void fake_reset(void)
{
    g_fake_n = 0;
}

static void fake_add(wos_task_id_t id, wos_task_state_t state, uint32_t stack_size)
{
    if (g_fake_n >= FAKE_TASK_MAX)
        return;
    g_fake[g_fake_n].id = id;
    g_fake[g_fake_n].state = state;
    g_fake[g_fake_n].stack_size = stack_size;
    g_fake_n++;
}

static int fake_remove(wos_task_id_t id)
{
    for (int i = 0; i < g_fake_n; i++) {
        if (g_fake[i].id == id) {
            g_fake[i] = g_fake[g_fake_n - 1];
            g_fake_n--;
            return 1;
        }
    }
    return 0;
}

int sys_test_task_info(wos_task_id_t id, wos_task_info_t *out)
{
    if (out == 0 || id == 0)
        return 0;
    if ((uint32_t)(id & 0xFFu) >= (uint32_t)WOS_TASK_MAX)
        return 0;
    for (int i = 0; i < g_fake_n; i++) {
        if (g_fake[i].id == id) {
            memset(out, 0, sizeof(*out));
            out->id = id;
            out->state = g_fake[i].state;
            out->stack_size = g_fake[i].stack_size;
            return 1;
        }
    }
    return 0;
}

uint64_t sys_test_irq_save(void)
{
    uint64_t flags = (uint64_t)(g_if & 1);
    g_if = 0;
    return flags;
}

void sys_test_irq_restore(uint64_t flags)
{
    g_if = (int)(flags & 1u);
}

int sys_test_if_enabled(void)
{
    return g_if;
}

int sys_test_in_interrupt(void)
{
    return g_in_isr;
}

uint64_t sys_test_ticks(void)
{
    return g_ticks;
}

uint64_t sys_test_task_id(void)
{
    return g_task_id;
}

int sys_test_yield(void)
{
    return g_yield_result;
}

/* ------------------------- mock MSR ------------------------- */

#define MSR_EFER_T 0xC0000080u
#define MSR_STAR_T 0xC0000081u
#define MSR_LSTAR_T 0xC0000082u
#define MSR_FMASK_T 0xC0000084u

static uint64_t g_efer = (1ULL << 11); /* NXE aktif, SCE mati */
static uint64_t g_star;
static uint64_t g_lstar;
static uint64_t g_fmask;
static int g_msr_order[8];
static int g_msr_order_n;
static int g_star_stuck;   /* baca STAR selalu salah */
static int g_lstar_stuck;
static int g_fmask_stuck;
static int g_sce_stuck;    /* tulis EFER tidak pernah menyalakan SCE */

uint64_t sys_test_read_msr(uint32_t msr)
{
    switch (msr) {
    case MSR_EFER_T: return g_efer;
    case MSR_STAR_T: return g_star_stuck ? (g_star ^ 1u) : g_star;
    case MSR_LSTAR_T: return g_lstar_stuck ? (g_lstar ^ 1u) : g_lstar;
    case MSR_FMASK_T: return g_fmask_stuck ? 0u : g_fmask;
    default: return 0;
    }
}

void sys_test_write_msr(uint32_t msr, uint64_t value)
{
    if (g_msr_order_n < 8)
        g_msr_order[g_msr_order_n++] = (int)msr;

    switch (msr) {
    case MSR_EFER_T:
        g_efer = g_sce_stuck ? (value & ~1ULL) : value;
        break;
    case MSR_STAR_T: g_star = value; break;
    case MSR_LSTAR_T: g_lstar = value; break;
    case MSR_FMASK_T: g_fmask = value; break;
    default: break;
    }
}

int sys_test_cpu_has(const wos_cpu_t *c, int feat)
{
    if (feat != WOS_FEAT_SYSCALL)
        return 0;
    return c != 0 && c->has_ext && (c->e_edx & (1u << 11)) != 0;
}

static void msr_reset(void)
{
    g_efer = (1ULL << 11);
    g_star = g_lstar = g_fmask = 0;
    g_msr_order_n = 0;
    g_star_stuck = g_lstar_stuck = g_fmask_stuck = g_sce_stuck = 0;
}

static wos_cpu_t cpu_with_syscall(void)
{
    wos_cpu_t c;
    memset(&c, 0, sizeof(c));
    c.has_ext = 1;
    c.e_edx = (1u << 11);
    return c;
}

static wos_cpu_t cpu_without_syscall(void)
{
    wos_cpu_t c;
    memset(&c, 0, sizeof(c));
    c.has_ext = 1;
    c.e_edx = 0;
    return c;
}

/* ------------------------- helper frame ------------------------- */

/*
 * N8.3.3.2: frame standar adalah frame IRETQ 176 byte yang SAH. rsp harus
 * menunjuk alamat objek pemanggil, jadi frame diisi lewat pointer, bukan
 * dikembalikan by value (alamat salinan berbeda dari alamat pemanggil).
 */
static void make_frame(wos_syscall_frame_t *f, uint64_t nr)
{
    memset(f, 0, sizeof(*f));
    f->rax = nr;
    f->rflags = 0x202; /* IF=1, bit 1 wajib */
    f->cs = (uint64_t)WOS_SYSCALL_CS;
    f->vector = (uint64_t)WOS_SYSCALL_VECTOR;
    f->ss = (uint64_t)WOS_SYSCALL_SS;
    f->rsp = (uint64_t)(uintptr_t)f + (uint64_t)WOS_SYSCALL_FRAME_BYTES;
}

static void env_reset(void)
{
    g_if = 1;
    g_in_isr = 0;
    g_task_id = 0;
    g_yield_result = 1;
    g_ticks = 1000;
    fake_reset();
    msr_reset();
    syscall_test_reset();
}

/* ------------------------- test layout ------------------------- */

static void test_frame_layout(void)
{
    CHECK_EQ(sizeof(wos_syscall_frame_t), 176);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r15), 0);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r14), 8);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r13), 16);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r12), 24);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r11), 32);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r10), 40);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r9), 48);
    CHECK_EQ(offsetof(wos_syscall_frame_t, r8), 56);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rbp), 64);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rdi), 72);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rsi), 80);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rdx), 88);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rcx), 96);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rbx), 104);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rax), 112);
    CHECK_EQ(offsetof(wos_syscall_frame_t, vector), 120);
    CHECK_EQ(offsetof(wos_syscall_frame_t, error), 128);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rip), 136);
    CHECK_EQ(offsetof(wos_syscall_frame_t, cs), 144);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rflags), 152);
    CHECK_EQ(offsetof(wos_syscall_frame_t, rsp), 160);
    CHECK_EQ(offsetof(wos_syscall_frame_t, ss), 168);

    /*
     * N8.3.2.1: frame syscall kini 176 byte dan tata letaknya identik dengan
     * frame exception/IRQ (IRETQ long mode memulihkan lima nilai). Setiap
     * offset dibandingkan, bukan hanya prefiks, supaya pergeseran salah satu
     * tipe tidak pernah lolos.
     */
    CHECK_EQ(sizeof(wos_regs_t), 176);
    CHECK_EQ(sizeof(wos_regs_t), sizeof(wos_syscall_frame_t));
    CHECK_EQ(offsetof(wos_regs_t, r15), offsetof(wos_syscall_frame_t, r15));
    CHECK_EQ(offsetof(wos_regs_t, r12), offsetof(wos_syscall_frame_t, r12));
    CHECK_EQ(offsetof(wos_regs_t, rax), offsetof(wos_syscall_frame_t, rax));
    CHECK_EQ(offsetof(wos_regs_t, vector), offsetof(wos_syscall_frame_t, vector));
    CHECK_EQ(offsetof(wos_regs_t, error), offsetof(wos_syscall_frame_t, error));
    CHECK_EQ(offsetof(wos_regs_t, rip), offsetof(wos_syscall_frame_t, rip));
    CHECK_EQ(offsetof(wos_regs_t, cs), offsetof(wos_syscall_frame_t, cs));
    CHECK_EQ(offsetof(wos_regs_t, rflags), offsetof(wos_syscall_frame_t, rflags));
    CHECK_EQ(offsetof(wos_regs_t, rsp), offsetof(wos_syscall_frame_t, rsp));
    CHECK_EQ(offsetof(wos_regs_t, ss), offsetof(wos_syscall_frame_t, ss));
    CHECK_EQ(offsetof(wos_regs_t, rsp), 160);
    CHECK_EQ(offsetof(wos_regs_t, ss), 168);
    /* Slot IRET: rip/cs/rflags/rsp/ss harus berurutan tanpa celah. */
    CHECK_EQ(offsetof(wos_syscall_frame_t, ss) -
                 offsetof(wos_syscall_frame_t, rip),
             4 * 8);
}

/* ------------------------- test dispatch ------------------------- */

static void test_basic_calls(void)
{
    env_reset();
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);

    env_reset();
    make_frame(&f, WOS_SYS_GET_TASK_ID);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0); /* bootstrap */

    g_task_id = 0x1234;
    make_frame(&f, WOS_SYS_GET_TASK_ID);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0x1234);

    g_ticks = 424242;
    make_frame(&f, WOS_SYS_GET_TICKS);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 424242);

    env_reset();
    make_frame(&f, WOS_SYS_YIELD);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EBUSY); /* bootstrap */

    g_task_id = 7;
    g_yield_result = 1;
    make_frame(&f, WOS_SYS_YIELD);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);

    g_yield_result = 0;
    make_frame(&f, WOS_SYS_YIELD);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EBUSY);

    env_reset();
    make_frame(&f, 5); /* reserved, NULL (4 = SYS_TASK_QUERY) */
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_ENOSYS);

    make_frame(&f, WOS_SYS_COUNT);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_ENOSYS);

    make_frame(&f, 9999);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_ENOSYS);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.enosys, 3);
}

static void test_isr_rejected(void)
{
    env_reset();
    g_in_isr = 1;
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EBUSY);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.from_isr, 1);
    CHECK_EQ(st.in_dispatch, 0); /* keluar seimbang */

    /* Kembali normal: tidak ada sisa status ISR. */
    g_in_isr = 0;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);
    syscall_get_stats(&st);
    CHECK_EQ(st.from_isr, 1);
}

static void test_frame_write_through(void)
{
    env_reset();
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    /* Isi field non-return dengan pola agar perubahan apa pun terlihat. */
    f.r15 = 0xCCCCCCCCCCCCCCCCull;
    f.rbx = 0xCCCCCCCCCCCCCCCCull;
    f.error = 0xCCCCCCCCCCCCCCCCull;

    wos_syscall_frame_t before = f;
    syscall_dispatch(&f);

    CHECK_EQ((int64_t)f.rax, 0);
    /* Hanya rax yang boleh berubah pada frame SAH: r15..rbx (14 field) dan
     * vector..ss (6 field, termasuk slot rsp/ss yang dikonsumsi IRETQ)
     * harus identik. */
    CHECK_EQ(memcmp(&before.r15, &f.r15, 8 * 14), 0);
    CHECK_EQ(memcmp(&before.vector, &f.vector, 8 * 6), 0);
    CHECK_EQ(f.rflags, before.rflags);
    CHECK_EQ(f.rsp, before.rsp);
    CHECK_EQ(f.ss, before.ss);
}

static void test_guard_words(void)
{
    env_reset();
    struct {
        wos_syscall_frame_t f;
        uint64_t guard[2];
    } g;
    memset(&g, 0, sizeof(g));
    /* rsp yang sah menunjuk tepat ke &g.guard[0] (= &g.f + 176). */
    make_frame(&g.f, WOS_SYS_NOP);
    g.guard[0] = 0xA5A5A5A5A5A5A5A5ull;
    g.guard[1] = 0x5A5A5A5A5A5A5A5Aull;

    syscall_dispatch(&g.f);

    CHECK_EQ(g.guard[0], 0xA5A5A5A5A5A5A5A5ull);
    CHECK_EQ(g.guard[1], 0x5A5A5A5A5A5A5A5Aull);
}

static void test_null_frame(void)
{
    env_reset();
    syscall_dispatch(0); /* tidak boleh crash */
    CHECK(1);
}

/* --------------------- N8.3.3.2: integritas frame --------------------- */

/*
 * Setiap frame rusak harus: handler TIDAK dipanggil (-EINVAL, bukan hasil
 * handler), bad_frame bertambah tepat satu, akuntansi kembali seimbang, dan
 * keempat field return-critical dipulihkan ke nilai tepercaya.
 *
 * repairable = 1 hanya untuk kelas yang seluruh field rusaknya ikut
 * dipulihkan (cs, ss, rsp, rflags bit 1). vector/error sengaja TIDAK
 * dipulihkan karena tidak dikonsumsi IRETQ, jadi frame dengan vector rusak
 * tetap ditolak setelah repair - itu perilaku yang diharapkan.
 */
static void expect_bad_frame(wos_syscall_frame_t *f, int repairable)
{
    uint64_t exp_rsp = (uint64_t)(uintptr_t)f + (uint64_t)WOS_SYSCALL_FRAME_BYTES;
    wos_syscall_stats_t st0, st1;
    syscall_get_stats(&st0);
    syscall_dispatch(f);
    syscall_get_stats(&st1);

    /* Handler tidak dipanggil: hasilnya -EINVAL, bukan nilai handler. */
    CHECK_EQ((int64_t)f->rax, -(int64_t)WOS_SYS_EINVAL);
    CHECK_EQ(st1.bad_frame, st0.bad_frame + 1);
    CHECK_EQ(st1.calls, st0.calls + 1); /* entri tetap dihitung */
    CHECK_EQ(st1.in_dispatch, 0);
    CHECK_EQ(st1.underflow, 0);
    CHECK_EQ(st1.overflow, 0);

    /* Field return-critical dipulihkan ke nilai tepercaya. */
    CHECK_EQ(f->cs, (uint64_t)WOS_SYSCALL_CS);
    CHECK_EQ(f->ss, (uint64_t)WOS_SYSCALL_SS);
    CHECK_EQ(f->rsp, exp_rsp);
    CHECK((f->rflags & (uint64_t)WOS_RFLAGS_BIT1) != 0);

    if (repairable) {
        /* Frame yang sudah diperbaiki lolos validasi pada panggilan berikut. */
        f->rax = WOS_SYS_NOP;
        syscall_dispatch(f);
        CHECK_EQ((int64_t)f->rax, 0);
        syscall_get_stats(&st1);
        CHECK_EQ(st1.bad_frame, st0.bad_frame + 1); /* tidak bertambah lagi */
    }
}

static void test_frame_validation_vector(void)
{
    env_reset();
    g_ticks = 424242; /* handler GET_TICKS akan mengembalikan ini */
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_GET_TICKS);
    f.vector = (uint64_t)WOS_SYSCALL_VECTOR + 1;
    expect_bad_frame(&f, 0); /* vector tidak dipulihkan */

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 1);
}

static void test_frame_validation_cs(void)
{
    env_reset();
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    f.cs = 0x10; /* selector data, bukan kode */
    expect_bad_frame(&f, 1);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 1);
}

static void test_frame_validation_ss(void)
{
    env_reset();
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    f.ss = 0x08; /* selector kode, bukan data */
    expect_bad_frame(&f, 1);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 1);
}

static void test_frame_validation_rsp(void)
{
    env_reset();
    wos_syscall_frame_t f;

    /* Terlalu rendah, terlalu tinggi, dan nol. */
    make_frame(&f, WOS_SYS_NOP);
    f.rsp -= 8;
    expect_bad_frame(&f, 1);

    make_frame(&f, WOS_SYS_NOP);
    f.rsp += 8;
    expect_bad_frame(&f, 1);

    make_frame(&f, WOS_SYS_NOP);
    f.rsp = 0;
    expect_bad_frame(&f, 1);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 3);
}

static void test_frame_validation_rflags_bit1(void)
{
    env_reset();
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    f.rflags = 0x200; /* IF=1 tetapi bit 1 hilang */
    expect_bad_frame(&f, 1);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 1);
}

/* Kombinasi: frame sah untuk semua nomor yang ada, bad_frame tetap 0. */
static void test_frame_valid_all_syscalls(void)
{
    env_reset();
    g_task_id = 0x99;
    g_ticks = 777;

    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);

    make_frame(&f, WOS_SYS_GET_TASK_ID);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0x99);

    make_frame(&f, WOS_SYS_GET_TICKS);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 777);

    g_task_id = 5;
    g_yield_result = 1;
    make_frame(&f, WOS_SYS_YIELD);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 0);
    CHECK_EQ(st.in_dispatch, 0);
    CHECK_EQ(st.underflow, 0);
}

/* ------------------- N8.3.3.3: SYS_TASK_QUERY ------------------- */

/*
 * Catatan pemisahan bukti:
 *   - Test di sini menetapkan f.rdi / f.rsi secara langsung, jadi yang
 *     dibuktikan adalah "dispatcher + handler membaca slot yang benar".
 *   - Bahwa nilai register nyata TIBA di slot itu dibuktikan terpisah oleh
 *     syscall_probe_abi6() di QEMU (jalur assembly).
 */

static void test_task_query_registration(void)
{
    CHECK_EQ((int64_t)WOS_SYS_TASK_QUERY, 4);
    CHECK_EQ((int64_t)WOS_TASKQ_FIELDS, 3);
}

static void test_task_query_fields(void)
{
    env_reset();
    wos_task_id_t run_id = ((uint64_t)0x1234 << 8) | 3u;
    wos_task_id_t ready_id = ((uint64_t)0x20 << 8) | 7u;
    fake_add(run_id, WOS_TASK_RUNNING, 16384);
    fake_add(ready_id, WOS_TASK_READY, 4096);

    wos_syscall_frame_t f;

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = run_id;
    f.rsi = WOS_TASKQ_STATE;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, (int64_t)WOS_TASK_RUNNING);

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = run_id;
    f.rsi = WOS_TASKQ_STACK_BYTES;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 16384);

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = run_id;
    f.rsi = WOS_TASKQ_GENERATION;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0x1234);

    /* Task READY juga dapat dikueri (state bukan RUNNING). */
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = ready_id;
    f.rsi = WOS_TASKQ_STATE;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, (int64_t)WOS_TASK_READY);

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = ready_id;
    f.rsi = WOS_TASKQ_STACK_BYTES;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 4096);

    /* Query tidak boleh mengganggu akuntansi frame maupun ENOSYS. */
    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 0);
    CHECK_EQ(st.in_dispatch, 0);
    CHECK_EQ(st.enosys, 0);
    CHECK_EQ(st.underflow, 0);
}

static void test_task_query_invalid(void)
{
    env_reset();
    wos_task_id_t id = ((uint64_t)0x55 << 8) | 2u;
    fake_add(id, WOS_TASK_RUNNING, 8192);

    wos_syscall_frame_t f;

    /* Pemilih di luar jangkauan. */
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = id;
    f.rsi = WOS_TASKQ_FIELDS;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = id;
    f.rsi = 9999;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    /* ID 0 tidak pernah valid. */
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = 0;
    f.rsi = WOS_TASKQ_STATE;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    /* Slot kosong. */
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = ((uint64_t)0x55 << 8) | 4u;
    f.rsi = WOS_TASKQ_STATE;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    /* Slot di luar WOS_TASK_MAX. */
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = ((uint64_t)1 << 8) | 200u;
    f.rsi = WOS_TASKQ_STATE;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    /* ID retired: task sudah dilepas. */
    CHECK_EQ(fake_remove(id), 1);
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = id;
    f.rsi = WOS_TASKQ_STATE;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    /* Frame tetap sah: penolakan ini bukan pelanggaran integritas. */
    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.bad_frame, 0);
    CHECK_EQ(st.in_dispatch, 0);
}

static void test_task_query_generation_reuse(void)
{
    env_reset();
    const uint64_t slot = 6u;
    wos_task_id_t old_id = ((uint64_t)0x10 << 8) | slot;
    wos_task_id_t new_id = ((uint64_t)0x11 << 8) | slot;

    fake_add(old_id, WOS_TASK_RUNNING, 4096);

    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = old_id;
    f.rsi = WOS_TASKQ_GENERATION;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0x10);

    /* Slot dipakai ulang dengan generation lebih baru. */
    CHECK_EQ(fake_remove(old_id), 1);
    fake_add(new_id, WOS_TASK_READY, 8192);

    /* ID lama TIDAK boleh mengueri task baru. */
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = old_id;
    f.rsi = WOS_TASKQ_GENERATION;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = new_id;
    f.rsi = WOS_TASKQ_GENERATION;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0x11);

    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = new_id;
    f.rsi = WOS_TASKQ_STACK_BYTES;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 8192);
}

/* ---------------- N8.3.3.4: jangkauan hasil ---------------- */

/*
 * Tingkat ABI: klasifikasi pola RAX dan dekode errno. Ini BUKAN klaim bahwa
 * handler produksi dapat mengembalikan setiap nilai batas; hanya bahwa
 * pembaca hasil mengklasifikasikannya dengan benar dan tanpa UB.
 */
static void test_result_range_classification(void)
{
    CHECK_EQ(wos_syscall_is_ok(0), 1);
    CHECK_EQ(wos_syscall_is_ok(1), 1);
    CHECK_EQ(wos_syscall_is_ok(WOS_SYSCALL_RESULT_MAX), 1); /* INT64_MAX */

    /* INT64_MAX + 1: bit 63 menyala, jadi bukan hasil sukses yang sah. */
    int64_t over = (int64_t)((uint64_t)WOS_SYSCALL_RESULT_MAX + 1u);
    CHECK_EQ(wos_syscall_is_ok(over), 0);

    CHECK_EQ(wos_syscall_is_ok(-1), 0);
    CHECK_EQ(wos_syscall_is_ok(-(int64_t)WOS_SYS_EINVAL), 0);
    CHECK_EQ(wos_syscall_is_ok(-(int64_t)WOS_SYS_EBUSY), 0);
    CHECK_EQ(wos_syscall_is_ok(INT64_MIN), 0);

    /* Dekode errno tidak pernah menegasi bilangan bertanda. */
    CHECK_EQ(wos_syscall_errno(-1), 1);
    CHECK_EQ(wos_syscall_errno(-(int64_t)WOS_SYS_ENOSYS), (int64_t)WOS_SYS_ENOSYS);
    CHECK_EQ(wos_syscall_errno(-(int64_t)WOS_SYS_EINVAL), (int64_t)WOS_SYS_EINVAL);
    CHECK_EQ(wos_syscall_errno(-(int64_t)WOS_SYS_EBUSY), (int64_t)WOS_SYS_EBUSY);
    /* INT64_MIN representable; errno-nya 2^63 tanpa UB. */
    CHECK_EQ(wos_syscall_errno(INT64_MIN), (int64_t)((uint64_t)1 << 63));

    /* Round-trip -errno -> errno untuk seluruh errno yang ada. */
    for (int64_t e = 1; e <= 4; e++)
        CHECK_EQ(wos_syscall_errno(-e), e);
}

/*
 * Tingkat handler: nilai sumber yang bit 63-nya menyala DITOLAK eksplisit
 * dengan -EINVAL, bukan dipotong menjadi negatif (yang akan terbaca sebagai
 * error yang berbeda). Batas atas yang sah tetap lolos apa adanya.
 */
static void test_result_range_handler_guard(void)
{
    env_reset();
    wos_syscall_frame_t f;

    g_ticks = (uint64_t)WOS_SYSCALL_RESULT_MAX + 1u;
    make_frame(&f, WOS_SYS_GET_TICKS);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    g_ticks = (uint64_t)WOS_SYSCALL_RESULT_MAX;
    make_frame(&f, WOS_SYS_GET_TICKS);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, WOS_SYSCALL_RESULT_MAX);
    CHECK_EQ(wos_syscall_is_ok((int64_t)f.rax), 1);

    /* 0 adalah hasil sukses yang sah. */
    g_ticks = 0;
    make_frame(&f, WOS_SYS_GET_TICKS);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);
    CHECK_EQ(wos_syscall_is_ok((int64_t)f.rax), 1);

    /* ID task dengan bit 63 juga ditolak eksplisit. */
    g_task_id = (uint64_t)WOS_SYSCALL_RESULT_MAX + 1u;
    make_frame(&f, WOS_SYS_GET_TASK_ID);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EINVAL);

    g_task_id = 0x1234;
    make_frame(&f, WOS_SYS_GET_TASK_ID);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0x1234);
    CHECK_EQ(wos_syscall_is_ok((int64_t)f.rax), 1);

    /* SYS_NOP selalu 0. */
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);

    /* SYS_YIELD hanya 0 atau -EBUSY (tidak pernah nilai positif lain). */
    g_task_id = 0;
    make_frame(&f, WOS_SYS_YIELD);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_EBUSY);
    CHECK_EQ(wos_syscall_is_ok((int64_t)f.rax), 0);

    g_task_id = 9;
    g_yield_result = 1;
    make_frame(&f, WOS_SYS_YIELD);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, 0);

    /*
     * Generation 56 bit maksimum tetap < 2^63, jadi query terbesar yang
     * mungkin masih merupakan hasil sukses yang sah.
     */
    wos_task_id_t big = ((uint64_t)0x00FFFFFFFFFFFFFFull << 8) | 3u;
    fake_add(big, WOS_TASK_READY, 4096);
    make_frame(&f, WOS_SYS_TASK_QUERY);
    f.rdi = big;
    f.rsi = WOS_TASKQ_GENERATION;
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, (int64_t)0x00FFFFFFFFFFFFFFull);
    CHECK_EQ(wos_syscall_is_ok((int64_t)f.rax), 1);
}

static void test_syscall5_reserved(void)
{
    env_reset();
    wos_syscall_frame_t f;
    make_frame(&f, 5);
    syscall_dispatch(&f);
    CHECK_EQ((int64_t)f.rax, -(int64_t)WOS_SYS_ENOSYS);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.enosys, 1);
    CHECK_EQ(st.in_dispatch, 0);
    CHECK_EQ(st.bad_frame, 0);
}

/* ------------------------- test counter ------------------------- */

static void test_counter_balance(void)
{
    env_reset();
    for (int i = 0; i < 5; i++) {
        wos_syscall_frame_t f;
        make_frame(&f, WOS_SYS_NOP);
        syscall_dispatch(&f);
    }
    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.calls, 5);
    CHECK_EQ(st.in_dispatch, 0);
    CHECK_EQ(st.in_dispatch_max, 1);
    CHECK_EQ(st.overflow, 0);
    CHECK_EQ(st.underflow, 0);
    CHECK_EQ(st.if_mismatch, 0);
}

static void test_counter_interleave(void)
{
    env_reset();
    /* Simulasikan task lain yang sedang berada di dalam syscall. */
    syscall_test_set_in_dispatch(1);

    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.calls, 1);
    CHECK_EQ(st.in_dispatch, 1); /* kembali ke nilai task lain */
    CHECK_EQ(st.in_dispatch_max, 2);

    syscall_test_leave(); /* task lain selesai */
    syscall_get_stats(&st);
    CHECK_EQ(st.in_dispatch, 0);
    CHECK_EQ(st.underflow, 0);
}

static void test_counter_overflow(void)
{
    env_reset();
    syscall_test_set_in_dispatch(0xFFFFFFFFu);

    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.overflow, 1);
    CHECK_EQ(st.underflow, 0); /* overflow TIDAK dihitung sebagai underflow */
    /* Kebijakan terdokumentasi: entry yang tersaturasi tidak menaikkan
     * in_dispatch, sedangkan leave tetap menurunkan. Selisih satu ini
     * disengaja dan hanya mungkin terjadi pada nilai yang tak tercapai. */
    CHECK_EQ(st.in_dispatch, 0xFFFFFFFEu);
    CHECK_EQ(st.calls, 1);
}

static void test_counter_underflow(void)
{
    env_reset();
    syscall_test_leave();
    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.underflow, 1);
    CHECK_EQ(st.overflow, 0);
    CHECK_EQ(st.in_dispatch, 0);
}

static void test_if_accounting(void)
{
    env_reset();
    g_if = 1;
    wos_syscall_frame_t f;
    make_frame(&f, WOS_SYS_NOP);
    syscall_dispatch(&f);
    CHECK_EQ(g_if, 1); /* IF pemanggil dipertahankan */

    g_if = 0;
    make_frame(&f, WOS_SYS_NOP);
    f.rflags = 0x2; /* frame mencerminkan IF pemanggil = 0 */
    syscall_dispatch(&f);
    CHECK_EQ(g_if, 0);

    wos_syscall_stats_t st;
    syscall_get_stats(&st);
    CHECK_EQ(st.calls_if1, 1);
    CHECK_EQ(st.calls_if0, 1);
    CHECK_EQ(st.if_mismatch, 0);
}

/* ------------------------- test init ------------------------- */

static void test_init_no_cpu(void)
{
    env_reset();
    wos_cpu_t c = cpu_without_syscall();
    CHECK_EQ(syscall_init(&c), 0);
    CHECK_EQ(syscall_enabled(), 0);
    CHECK_EQ(g_msr_order_n, 0); /* tidak ada MSR disentuh */
    CHECK_EQ((int)(g_efer & 1u), 0);

    CHECK_EQ(syscall_init(0), 0);
    CHECK_EQ(syscall_enabled(), 0);
}

static void test_init_order_and_values(void)
{
    env_reset();
    wos_cpu_t c = cpu_with_syscall();
    CHECK_EQ(syscall_init(&c), 1);
    CHECK_EQ(syscall_enabled(), 1);

    /* STAR, LSTAR, FMASK ditulis sebelum EFER. */
    CHECK_EQ(g_msr_order_n, 4);
    CHECK_EQ(g_msr_order[0], (int)MSR_STAR_T);
    CHECK_EQ(g_msr_order[1], (int)MSR_LSTAR_T);
    CHECK_EQ(g_msr_order[2], (int)MSR_FMASK_T);
    CHECK_EQ(g_msr_order[3], (int)MSR_EFER_T);

    CHECK_EQ(g_star, (uint64_t)0x08u << 32);
    CHECK_EQ(g_lstar, (uint64_t)0x1000u);
    CHECK_EQ(g_fmask & 0x44700u, (uint64_t)0x44700u);
    CHECK_EQ((int)(g_efer & 1u), 1);          /* SCE */
    CHECK((g_efer & (1ULL << 11)) != 0); /* NXE dipertahankan */

    /* Idempoten. */
    CHECK_EQ(syscall_init(&c), 1);
    CHECK_EQ(syscall_enabled(), 1);
}

static void test_init_preserves_nxe_zero(void)
{
    env_reset();
    g_efer = 0; /* NXE tidak aktif sebelum init */
    wos_cpu_t c = cpu_with_syscall();
    CHECK_EQ(syscall_init(&c), 1);
    CHECK_EQ((int)(g_efer & (1ULL << 11)), 0);
    CHECK_EQ((int)(g_efer & 1u), 1);
}

static void test_init_rollback_star(void)
{
    env_reset();
    g_star_stuck = 1;
    wos_cpu_t c = cpu_with_syscall();
    CHECK_EQ(syscall_init(&c), 0);
    CHECK_EQ(syscall_enabled(), 0);
    CHECK_EQ((int)(g_efer & 1u), 0); /* SCE tidak ditinggalkan aktif */
}

static void test_init_rollback_fmask(void)
{
    env_reset();
    g_fmask_stuck = 1;
    wos_cpu_t c = cpu_with_syscall();
    CHECK_EQ(syscall_init(&c), 0);
    CHECK_EQ(syscall_enabled(), 0);
    CHECK_EQ((int)(g_efer & 1u), 0);
}

static void test_init_sce_verify(void)
{
    env_reset();
    g_sce_stuck = 1;
    wos_cpu_t c = cpu_with_syscall();
    CHECK_EQ(syscall_init(&c), 0);
    CHECK_EQ(syscall_enabled(), 0);
    CHECK_EQ((int)(g_efer & 1u), 0);
}

int main(void)
{
    test_frame_layout();
    test_basic_calls();
    test_isr_rejected();
    test_frame_write_through();
    test_guard_words();
    test_null_frame();
    test_frame_validation_vector();
    test_frame_validation_cs();
    test_frame_validation_ss();
    test_frame_validation_rsp();
    test_frame_validation_rflags_bit1();
    test_frame_valid_all_syscalls();
    test_task_query_registration();
    test_task_query_fields();
    test_task_query_invalid();
    test_task_query_generation_reuse();
    test_result_range_classification();
    test_result_range_handler_guard();
    test_syscall5_reserved();
    test_counter_balance();
    test_counter_interleave();
    test_counter_overflow();
    test_counter_underflow();
    test_if_accounting();
    test_init_no_cpu();
    test_init_order_and_values();
    test_init_preserves_nxe_zero();
    test_init_rollback_star();
    test_init_rollback_fmask();
    test_init_sce_verify();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
