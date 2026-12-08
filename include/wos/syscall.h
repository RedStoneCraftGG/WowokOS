#ifndef WOS_SYSCALL_H
#define WOS_SYSCALL_H

#include <stddef.h>
#include <stdint.h>

#include "wos/cpu.h"
#include "wos/exception.h"
#include "wos/syscall_frame.h"

/*
 * WowokOS Next - fondasi system call (N8.3.2, gate integritas N8.3.3.2).
 *
 * Kontrak yang dibekukan (lihat README bagian N8.3):
 *   - Entry  : instruksi SYSCALL, CS/SS dari STAR (0x08/0x10), CPL tetap 0.
 *   - Return : IRETQ dari frame sintetis 176 byte. SYSRET tidak dipakai.
 *   - Tidak ada perpindahan stack: frame dibangun di stack pemanggil.
 *   - Tidak ada SWAPGS / GS base. Tidak ada mode user.
 *
 * Urutan register argumen: rax=nr, rdi, rsi, rdx, r10, r8, r9.
 * rcx dan r11 ditimpa instruksi SYSCALL (rcx=return rip, r11=rflags).
 */

/* --- nomor syscall (ABI beku N8.3.2; nomor 4 ditambah N8.3.3.3) --- */
#define WOS_SYS_NOP 0
#define WOS_SYS_GET_TASK_ID 1
#define WOS_SYS_GET_TICKS 2
#define WOS_SYS_YIELD 3
#define WOS_SYS_TASK_QUERY 4

/*
 * Pemilih field untuk SYS_TASK_QUERY (arg1 = RSI).
 * Nilai balik adalah skalar non-negatif, atau -EINVAL.
 */
#define WOS_TASKQ_STATE 0        /* wos_task_state_t sebagai bilangan bulat */
#define WOS_TASKQ_STACK_BYTES 1  /* ukuran stack efektif dalam byte */
#define WOS_TASKQ_GENERATION 2   /* generation 56 bit dari ID task */
#define WOS_TASKQ_FIELDS 3u      /* jumlah pemilih yang didukung */

/*
 * Nomor 5..31 dicadangkan: entri tabel NULL sehingga mengembalikan -ENOSYS.
 * Nomor >= WOS_SYS_COUNT ditolak sebelum tabel diakses.
 */
#define WOS_SYS_COUNT 32u

/* --- errno (nilai positif; hasil negatif = -errno) --- */
#define WOS_SYS_ENOSYS 1
#define WOS_SYS_EINVAL 2
#define WOS_SYS_EFAULT 3 /* dicadangkan; belum ada syscall pointer */
#define WOS_SYS_EBUSY 4

/*
 * Kontrak jangkauan hasil (N8.3.3.4) — BEKU.
 *
 *   sukses : 0 <= hasil < 2^63   (bit 63 selalu 0)
 *   gagal  : hasil < 0, yaitu -errno
 *
 * RAX ditafsirkan sebagai int64_t; satu-satunya pembeda sukses/gagal adalah
 * tanda. Karena itu handler TIDAK BOLEH mengembalikan nilai yang bit 63-nya
 * menyala: nilai seperti itu akan terbaca sebagai error.
 *
 * Klasifikasi dan dekode errno di bawah sengaja memakai aritmetika tak
 * bertanda sehingga tidak pernah menegasi bilangan bertanda (menegasi
 * INT64_MIN adalah undefined behavior di C).
 */
#define WOS_SYSCALL_RESULT_MAX ((int64_t)INT64_MAX)

/* 1 bila pola RAX adalah hasil sukses yang sah. */
static inline int wos_syscall_is_ok(int64_t result)
{
    return ((uint64_t)result >> 63) == 0;
}

/* errno dari hasil negatif. Aman untuk INT64_MIN: tidak ada negasi bertanda. */
static inline uint64_t wos_syscall_errno(int64_t result)
{
    return (uint64_t)0 - (uint64_t)result;
}

/*
 * Ukuran frame syscall dan seluruh konstanta frame ada di
 * wos/syscall_frame.h karena stub assembly memakai nilai yang sama.
 *
 * N8.3.2.1: frame diperluas dari 160 ke 176 byte. IRETQ di long mode
 * memulihkan lima nilai (RIP, CS, RFLAGS, RSP, SS), sehingga frame 160 byte
 * tidak cukup: nilai keempat dan kelima akan diambil dari stack milik
 * pemanggil dan rsp akan rusak. Frame 176 byte menampung kelimanya tanpa
 * pernah menulis di atas F+176.
 */

/*
 * Frame syscall. Offset adalah kontrak dengan kernel/src/syscall_entry.S.
 *
 * Tata letak identik dengan wos_regs_t (lihat _Static_assert di bawah), tetapi
 * tipenya sengaja terpisah agar pointer tidak pernah dipertukarkan dan agar
 * semantik field yang berbeda tetap eksplisit:
 *   - vector = 0x80 (sentinel, bukan vektor IDT yang nyata);
 *   - rcx/r11 = nilai yang ditulis instruksi SYSCALL (return RIP / RFLAGS
 *     pemanggil), bukan GPR yang diinterupsi;
 *   - rsp = RSP pemanggil (F+176), ss = 0x10; keduanya diisi stub dan
 *     dikonsumsi IRETQ, bukan hasil perpindahan privilege.
 */
typedef struct {
    uint64_t r15;    /*   0 */
    uint64_t r14;    /*   8 */
    uint64_t r13;    /*  16 */
    uint64_t r12;    /*  24 */
    uint64_t r11;    /*  32 */
    uint64_t r10;    /*  40 */
    uint64_t r9;     /*  48 */
    uint64_t r8;     /*  56 */
    uint64_t rbp;    /*  64 */
    uint64_t rdi;    /*  72 */
    uint64_t rsi;    /*  80 */
    uint64_t rdx;    /*  88 */
    uint64_t rcx;    /*  96 */
    uint64_t rbx;    /* 104 */
    uint64_t rax;    /* 112 */
    uint64_t vector; /* WOS_SC_OFF_VECTOR */
    uint64_t error;  /* WOS_SC_OFF_ERROR  */
    uint64_t rip;    /* WOS_SC_OFF_RIP    */
    uint64_t cs;     /* WOS_SC_OFF_CS     */
    uint64_t rflags; /* WOS_SC_OFF_RFLAGS */
    uint64_t rsp;    /* WOS_SC_OFF_RSP    */
    uint64_t ss;     /* WOS_SC_OFF_SS     */
} wos_syscall_frame_t;

_Static_assert(sizeof(wos_syscall_frame_t) == WOS_SYSCALL_FRAME_BYTES,
               "frame syscall harus 176 byte");
_Static_assert(offsetof(wos_syscall_frame_t, r15) == 0, "offset r15");
_Static_assert(offsetof(wos_syscall_frame_t, r14) == 8, "offset r14");
_Static_assert(offsetof(wos_syscall_frame_t, r13) == 16, "offset r13");
_Static_assert(offsetof(wos_syscall_frame_t, r12) == 24, "offset r12");
_Static_assert(offsetof(wos_syscall_frame_t, r11) == 32, "offset r11");
_Static_assert(offsetof(wos_syscall_frame_t, r10) == 40, "offset r10");
_Static_assert(offsetof(wos_syscall_frame_t, r9) == 48, "offset r9");
_Static_assert(offsetof(wos_syscall_frame_t, r8) == 56, "offset r8");
_Static_assert(offsetof(wos_syscall_frame_t, rbp) == 64, "offset rbp");
_Static_assert(offsetof(wos_syscall_frame_t, rdi) == 72, "offset rdi");
_Static_assert(offsetof(wos_syscall_frame_t, rsi) == 80, "offset rsi");
_Static_assert(offsetof(wos_syscall_frame_t, rdx) == 88, "offset rdx");
_Static_assert(offsetof(wos_syscall_frame_t, rcx) == 96, "offset rcx");
_Static_assert(offsetof(wos_syscall_frame_t, rbx) == 104, "offset rbx");
_Static_assert(offsetof(wos_syscall_frame_t, rax) == 112, "offset rax");
_Static_assert(offsetof(wos_syscall_frame_t, vector) == WOS_SC_OFF_VECTOR, "offset vector");
_Static_assert(offsetof(wos_syscall_frame_t, error) == WOS_SC_OFF_ERROR, "offset error");
_Static_assert(offsetof(wos_syscall_frame_t, rip) == WOS_SC_OFF_RIP, "offset rip");
_Static_assert(offsetof(wos_syscall_frame_t, cs) == WOS_SC_OFF_CS, "offset cs");
_Static_assert(offsetof(wos_syscall_frame_t, rflags) == WOS_SC_OFF_RFLAGS, "offset rflags");
_Static_assert(offsetof(wos_syscall_frame_t, rsp) == WOS_SC_OFF_RSP, "offset rsp");
_Static_assert(offsetof(wos_syscall_frame_t, ss) == WOS_SC_OFF_SS, "offset ss");

/*
 * Frame exception/IRQ juga 176 byte. Kedua tipe sekarang memiliki tata letak
 * yang sama persis; seluruh offset di bawah dijaga agar pergeseran salah satu
 * tipe tidak pernah lolos tanpa error kompilasi.
 */
_Static_assert(sizeof(wos_regs_t) == 176u, "frame exception harus 176 byte");
_Static_assert(offsetof(wos_regs_t, r15) == 0, "regs r15");
_Static_assert(offsetof(wos_regs_t, r14) == 8, "regs r14");
_Static_assert(offsetof(wos_regs_t, r13) == 16, "regs r13");
_Static_assert(offsetof(wos_regs_t, r12) == 24, "regs r12");
_Static_assert(offsetof(wos_regs_t, r11) == 32, "regs r11");
_Static_assert(offsetof(wos_regs_t, r10) == 40, "regs r10");
_Static_assert(offsetof(wos_regs_t, r9) == 48, "regs r9");
_Static_assert(offsetof(wos_regs_t, r8) == 56, "regs r8");
_Static_assert(offsetof(wos_regs_t, rbp) == 64, "regs rbp");
_Static_assert(offsetof(wos_regs_t, rdi) == 72, "regs rdi");
_Static_assert(offsetof(wos_regs_t, rsi) == 80, "regs rsi");
_Static_assert(offsetof(wos_regs_t, rdx) == 88, "regs rdx");
_Static_assert(offsetof(wos_regs_t, rcx) == 96, "regs rcx");
_Static_assert(offsetof(wos_regs_t, rbx) == 104, "regs rbx");
_Static_assert(offsetof(wos_regs_t, rax) == 112, "regs rax");
_Static_assert(offsetof(wos_regs_t, vector) == 120, "regs vector");
_Static_assert(offsetof(wos_regs_t, error) == 128, "regs error");
_Static_assert(offsetof(wos_regs_t, rip) == 136, "regs rip");
_Static_assert(offsetof(wos_regs_t, cs) == 144, "regs cs");
_Static_assert(offsetof(wos_regs_t, rflags) == 152, "regs rflags");
_Static_assert(offsetof(wos_regs_t, rsp) == WOS_SC_OFF_RSP, "regs rsp");
_Static_assert(offsetof(wos_regs_t, ss) == WOS_SC_OFF_SS, "regs ss");

_Static_assert(offsetof(wos_regs_t, rax) == offsetof(wos_syscall_frame_t, rax),
               "prefiks rax harus sama");
_Static_assert(offsetof(wos_regs_t, r15) == offsetof(wos_syscall_frame_t, r15),
               "prefiks r15 harus sama");
_Static_assert(offsetof(wos_regs_t, rbp) == offsetof(wos_syscall_frame_t, rbp),
               "prefiks rbp harus sama");
_Static_assert(offsetof(wos_regs_t, vector) == offsetof(wos_syscall_frame_t, vector),
               "prefiks vector harus sama");
_Static_assert(offsetof(wos_regs_t, error) == offsetof(wos_syscall_frame_t, error),
               "prefiks error harus sama");
_Static_assert(offsetof(wos_regs_t, rip) == offsetof(wos_syscall_frame_t, rip),
               "prefiks rip harus sama");
_Static_assert(offsetof(wos_regs_t, cs) == offsetof(wos_syscall_frame_t, cs),
               "prefiks cs harus sama");
_Static_assert(offsetof(wos_regs_t, rflags) == offsetof(wos_syscall_frame_t, rflags),
               "prefiks rflags harus sama");
_Static_assert(offsetof(wos_regs_t, rsp) == offsetof(wos_syscall_frame_t, rsp),
               "offset rsp kedua tipe harus sama");
_Static_assert(offsetof(wos_regs_t, ss) == offsetof(wos_syscall_frame_t, ss),
               "offset ss kedua tipe harus sama");
_Static_assert(sizeof(wos_regs_t) == sizeof(wos_syscall_frame_t),
               "ukuran kedua frame harus sama");

/* Handler: nilai balik ditulis dispatcher ke frame->rax. */
typedef int64_t (*wos_syscall_fn_t)(wos_syscall_frame_t *f);

typedef struct {
    uint64_t calls;
    uint64_t calls_if1;
    uint64_t calls_if0;
    uint64_t if_mismatch;
    uint64_t from_isr;
    uint64_t overflow;   /* saturasi in_dispatch di UINT32_MAX */
    uint64_t underflow;  /* leave saat in_dispatch == 0 */
    uint64_t enosys;
    uint64_t bad_frame;  /* frame gagal validasi integritas (N8.3.3.2) */
    uint32_t in_dispatch;
    uint32_t in_dispatch_max;
    int enabled;
} wos_syscall_stats_t;

/*
 * Kontrak validasi frame (N8.3.3.2).
 *
 * Sebelum handler mana pun dipanggil, dispatcher memeriksa lima field yang
 * seluruhnya dibangun stub sendiri (bukan state pemanggil):
 *
 *   vector == WOS_SYSCALL_VECTOR      (0x80, sentinel)
 *   cs     == WOS_SYSCALL_CS          (0x08, kode kernel)
 *   ss     == WOS_SYSCALL_SS          (0x10, data kernel)
 *   rsp    == (uintptr_t)frame + WOS_SYSCALL_FRAME_BYTES
 *   (rflags & WOS_RFLAGS_BIT1) != 0
 *
 * Gagal -> handler TIDAK dipanggil, rax = -WOS_SYS_EINVAL, bad_frame++,
 * dan keempat field return-critical (cs, ss, rsp, bit 1 rflags) dipulihkan
 * ke nilai tepercaya sehingga IRETQ tidak pernah memakai nilai rusak.
 *
 * vector dan error DIVALIDASI tetapi TIDAK dipulihkan: keduanya hanya
 * diagnostik dan tidak dikonsumsi IRETQ, jadi memperbaikinya berarti
 * menormalkan kerusakan secara diam-diam tanpa manfaat keamanan. Frame
 * dengan vector/error rusak tetap ditolak dan dihitung.
 *
 * Urutan lengkap ada di komentar syscall_dispatch() (kernel/src/syscall.c).
 *
 * rip TIDAK divalidasi: itu state pemanggil yang sah dan tidak dapat
 * dipulihkan. rip non-kanonik akan memicu #GP saat IRETQ dan berakhir di
 * exception_dispatch() -> kpanic (fail closed), bukan diam-diam dinormalkan.
 */

/*
 * Inisialisasi MSR. Mengembalikan 1 bila aktif, 0 bila CPU tidak mendukung
 * atau verifikasi gagal (dalam hal itu SCE tidak dibiarkan aktif).
 * Idempoten: panggilan kedua mengembalikan status yang sama.
 */
int syscall_init(const wos_cpu_t *cpu);
int syscall_enabled(void);

/* Titik masuk assembly; hanya ada di build kernel. */
#ifndef WOS_HOST_TEST
void syscall_entry(void);
#endif

/* Dispatcher C. Hanya frame->rax yang boleh diubah pada frame yang SAH;
 * pada frame yang ditolak, cs/ss/rsp/rflags dipulihkan (lihat kontrak di
 * atas). */
void syscall_dispatch(wos_syscall_frame_t *f);

/* Snapshot di bawah critical section (pola task_get_stats). */
void syscall_get_stats(wos_syscall_stats_t *out);

/* Diagnostik boot; tidak dipanggil dari jalur syscall. */
void syscall_dump(void);

/* Pemanggil syscall dari C (build kernel). */
#ifndef WOS_HOST_TEST
static inline int64_t wos_syscall0(uint64_t nr)
{
    int64_t ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr) : "rcx", "r11", "memory");
    return ret;
}

/* Dua argumen: RDI = a0, RSI = a1 (urutan argumen beku). */
static inline int64_t wos_syscall2(uint64_t nr, uint64_t a0, uint64_t a1)
{
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a0), "S"(a1)
                     : "rcx", "r11", "memory");
    return ret;
}

/*
 * Uji asm: menyetel sentinel di seluruh GPR yang wajib dipertahankan,
 * menjalankan SYS_NOP, lalu mengembalikan bitmask register yang berubah
 * (0 = semua utuh). rcx/r11/rax tidak diperiksa (diubah arsitektur).
 */
uint64_t syscall_probe_preserved(void);

/* n SYS_NOP berurutan; mengembalikan jumlah iterasi yang RSP-nya tidak
 * kembali tepat (0 = tidak ada drift). Interrupt tetap aktif. */
uint64_t syscall_probe_rsp_repeat(uint64_t n);

/*
 * Probe ABI enam register argumen (N8.3.3.3).
 *
 * Menyetel sentinel berbeda di RDI, RSI, RDX, R10, R8, R9 lalu menjalankan
 * instruksi SYSCALL yang sebenarnya (SYS_NOP). Dispatcher, saat
 * syscall_test_abi_capture di-arm, merekam keenam nilai dari frame ke
 * syscall_abi_captured[0..5] dengan urutan rdi, rsi, rdx, r10, r8, r9.
 *
 * RCX dan R11 tidak dipakai sebagai sentinel: keduanya ditimpa arsitektur
 * oleh SYSCALL. Sentinel ada di include/wos/syscall_frame.h
 * (WOS_ABI6_SENTINEL_*) dan dipakai bersama oleh stub dan test.
 */
void syscall_probe_abi6(void);

extern volatile uint32_t syscall_test_abi_capture;
extern volatile uint64_t syscall_abi_captured[6];

/* rsp tepat sebelum/sesudah instruksi syscall di probe (uji restorasi). */
extern volatile uint64_t syscall_probe_rsp_before;
extern volatile uint64_t syscall_probe_rsp_after;

/* Instrumentasi demo: bila != 0, SYS_NOP berputar selama N tick sehingga
 * preemption timer masuk di tengah syscall. Nol pada jalur produksi. */
extern volatile uint32_t syscall_demo_delay_ticks;

/*
 * Regresi N8.3.2.1 (balapan RAX). Bila != 0, stub memutar di jendela return
 * (rsp = F, IF = 1, frame masih utuh) sampai timer bergerak sebanyak nilai
 * tersebut, lalu melanjutkan `cli` + pop + iretq. Ini memaksa interrupt nyata
 * masuk tepat di jendela yang dulu membuat rax berisi RIP frame IRQ.
 * Stub mengosongkannya kembali ke 0. Nol pada jalur produksi.
 */
extern volatile uint32_t syscall_test_ret_spin;

/* Probe sekali pakai: bila != 0, dispatcher merekam ss dan rsp-delta frame
 * lalu mengosongkan flag. Dipakai demo untuk membuktikan isi slot rsp/ss. */
extern volatile uint32_t syscall_test_frame_probe;
extern volatile uint64_t syscall_frame_probe_ss;
extern volatile uint64_t syscall_frame_probe_rsp_delta;

/*
 * Fault injection N8.3.3.2 (sekali pakai; nol pada jalur produksi).
 * Nilai != 0 merusak frame sebelum validasi lalu mengosongkan flag:
 *   1 = rsp dan ss menjadi 0 (kelas yang dapat dipulihkan)
 *   2 = rip menjadi non-kanonik (kelas fail closed)
 * Disetel hanya oleh demo pada build WOS_FAULT_SYSCALL_BAD_FRAME / _BAD_RIP.
 */
extern volatile uint32_t syscall_test_corrupt_frame;

/*
 * Kontrol negatif ISR (N8.3.3.4), hanya build WOS_FAULT_SYSCALL_FROM_ISR.
 * Handler timer mengosongkan arm lalu menjalankan instruksi SYSCALL
 * sungguhan dari konteks ISR; hasilnya disimpan di syscall_isr_ret.
 * Nol / tidak dipakai pada build produksi.
 */
extern volatile uint32_t syscall_test_isr_arm;
extern volatile int64_t syscall_isr_ret;
#endif

#ifdef WOS_HOST_TEST
void syscall_test_reset(void);
void syscall_test_set_in_dispatch(uint32_t value);
void syscall_test_leave(void);
uint32_t syscall_test_dispatch_enter(void);
#endif

#endif /* WOS_SYSCALL_H */
