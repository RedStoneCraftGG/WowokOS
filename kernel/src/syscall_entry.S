/*
 * WowokOS Next - entry/exit system call (N8.3.2, return diperbaiki N8.3.2.1)
 *
 *   Entry  : SYSCALL (LSTAR). CS/SS dimuat dari STAR, CPL tetap 0.
 *   Return : IRETQ dengan frame lima nilai long mode.
 *
 * Instruksi SYSCALL tidak mendorong apa pun dan tidak berpindah stack.
 * Stub ini membangun frame 176 byte di stack pemanggil dengan layout yang
 * sama persis dengan wos_syscall_frame_t (include/wos/syscall.h):
 *
 *      F+  0  r15      F+ 40  r10      F+ 80  rsi      F+120  vector
 *      F+  8  r14      F+ 48  r9       F+ 88  rdx      F+128  error
 *      F+ 16  r13      F+ 56  r8       F+ 96  rcx      F+136  rip
 *      F+ 24  r12      F+ 64  rbp      F+104  rbx      F+144  cs
 *      F+ 32  r11      F+ 72  rdi      F+112  rax      F+152  rflags
 *      F+160  rsp      F+168  ss
 *
 * Alur (kontrak N8.3.1.1 + koreksi N8.3.2.1):
 *   1. dorong 22 qword -> F (5 nilai IRET + vector/error + 15 GPR)
 *   2. isi slot rsp dengan R = F+176 (RSP pemanggil), ss = 0x10
 *   3. rbp = F (callee-saved, selamat melewati panggilan C dan switch)
 *   4. sanitasi slot rflags (mask 0x67500, paksa bit 1)
 *   5. sti HANYA bila IF pemanggil = 1 (tidak pernah `sti` buta)
 *   6. cld, align rsp ke 16, rdi = F, call syscall_dispatch
 *   7. rsp = rbp, cli, pop 15 GPR, buang vector/error
 *   8. IRETQ: memulihkan RIP, CS, RFLAGS, RSP, SS sekaligus (atomik)
 *
 * Stack: 176 byte frame + <=15 byte padding alignment + frame C dispatcher.
 * Padding berada DI BAWAH F sehingga frame tidak pernah tertimpa.
 *
 * ---------------------------------------------------------------------
 * KENAPA IRETQ DAN KENAPA FRAME 176 BYTE (N8.3.2.1)
 *
 * IRETQ di long mode memulihkan LIMA nilai: RIP, CS, RFLAGS, RSP, dan SS.
 * Ini perilaku arsitektural, bukan kekhususan emulator. Konsekuensinya:
 *   - frame 160 byte TIDAK cukup; IRETQ akan membaca nilai keempat dan
 *     kelima dari stack milik pemanggil dan meninggalkan RSP yang salah;
 *   - slot rsp HARUS berisi RSP pemanggil (F+176) dan slot ss HARUS berisi
 *     selector data kernel yang valid (0x10).
 *
 * Return sebelumnya memakai `popfq` + `jmp`. Urutannya memulihkan IF lebih
 * dulu, lalu membaca hasil syscall dari F+112 dengan rsp = F+136. Setiap
 * interrupt di jendela itu membangun frame IRQ di F-24..F+136 sehingga
 * menimpa F+112: rax berisi RIP frame IRQ, bukan hasil syscall. IRETQ
 * menghapus jendela itu sepenuhnya - tidak ada lagi pembacaan stack setelah
 * IF dapat menyala, dan pemulihan RFLAGS+RIP+RSP terjadi dalam satu
 * instruksi.
 *
 * Interrupt tetap tidak boleh masuk di antara pop GPR dan iretq, karena rsp
 * berada di tengah frame; karena itu `cli` dipertahankan sampai iretq.
 * ---------------------------------------------------------------------
 *
 * Sejak N8.3.3.2 stub memakai konstanta bersama dari wos/syscall_frame.h
 * sehingga nilai yang divalidasi dispatcher dan nilai yang ditulis stub
 * tidak dapat menyimpang.
 * ---------------------------------------------------------------------
 */
#include "wos/syscall_frame.h"

    .text
    .code64

    .globl syscall_entry
    .type syscall_entry, @function
syscall_entry:
    /* rcx = return rip, r11 = rflags pemanggil, rax = nomor syscall,
     * rsp = R (RSP pemanggil). Lima push pertama adalah nilai yang
     * dikonsumsi IRETQ, dalam urutan pop: rip, cs, rflags, rsp, ss. */
    pushq $WOS_SYSCALL_SS       /* F+168 ss    (selector data kernel) */
    pushq $0                    /* F+160 rsp   (diisi R setelah frame jadi) */
    pushq %r11                  /* F+152 rflags */
    pushq $WOS_SYSCALL_CS       /* F+144 cs    */
    pushq %rcx                  /* F+136 rip   */
    pushq $0                    /* F+128 error */
    pushq $WOS_SYSCALL_VECTOR   /* F+120 vector (sentinel, di luar 0x30..0x7F) */
    pushq %rax                  /* F+112 */
    pushq %rbx                  /* F+104 */
    pushq %rcx                  /* F+ 96 (nilai = return rip; rcx asli sudah hilang) */
    pushq %rdx                  /* F+ 88 */
    pushq %rsi                  /* F+ 80 */
    pushq %rdi                  /* F+ 72 */
    pushq %rbp                  /* F+ 64 */
    pushq %r8                   /* F+ 56 */
    pushq %r9                   /* F+ 48 */
#ifdef WOS_FAULT_SYSCALL_ABI_SWAP
    pushq %r8                   /* KONTROL NEGATIF: slot r10 diisi r8 */
#else
    pushq %r10                  /* F+ 40 */
#endif
    pushq %r11                  /* F+ 32 */
    pushq %r12                  /* F+ 24 */
    pushq %r13                  /* F+ 16 */
    pushq %r14                  /* F+  8 */
    pushq %r15                  /* F+  0  <- rsp = F */

    movq %rsp, %rbp             /* frame base disimpan di callee-saved */

    /* Slot rsp = RSP pemanggil = F + 176. rax sudah tersimpan di F+112. */
    leaq WOS_SYSCALL_FRAME_BYTES(%rsp), %rax
    movq %rax, WOS_SC_OFF_RSP(%rsp)

    /* Sanitasi RFLAGS keluar: bersihkan TF|DF|IOPL|NT|VM|AC, paksa bit 1.
     * IF tidak termasuk mask sehingga IF pemanggil tetap terbaca di bawah. */
    movq WOS_SC_OFF_RFLAGS(%rsp), %rax
    andq $-0x67501, %rax
    orq $WOS_RFLAGS_BIT1, %rax
    movq %rax, WOS_SC_OFF_RFLAGS(%rsp)

    testq $0x200, %rax          /* IF pemanggil */
    jz .Lsc_if_off
    sti
.Lsc_if_off:
    cld

    andq $-16, %rsp             /* System V: rsp % 16 == 0 sebelum call */
    movq %rbp, %rdi             /* argumen: frame asli */
    call syscall_dispatch
    movq %rbp, %rsp             /* kembali tepat ke F */

    /*
     * Backstop struktural N8.3.3.2: tiga field return-critical dibangun
     * ulang tanpa syarat dari alamat frame, sehingga IRETQ TIDAK PERNAH
     * mengonsumsi nilai yang rusak - bahkan bila dispatcher dilewati,
     * di-regresi, atau handler menulis frame setelah gerbang validasi.
     *
     *   rsp : F+176, diturunkan dari %rbp (bukan dibaca dari frame)
     *   ss  : selector data kernel 0x10
     *   rflags bit 1 : bit arsitektural wajib
     *
     * Untuk frame yang sah ketiga nilai ini identik dengan yang sudah ada,
     * jadi jalur valid tidak berubah semantik (dibuktikan oleh sys_rsp_ok,
     * sys_guard_ok, sys_rsp_repeat_bad, sys_frame_ok yang tetap sama).
     * cs dan rip sengaja TIDAK ditulis ulang: cs divalidasi dispatcher dan
     * rip adalah state pemanggil (non-kanonik -> #GP -> kpanic, fail closed).
     */
    leaq WOS_SYSCALL_FRAME_BYTES(%rbp), %rax
    movq %rax, WOS_SC_OFF_RSP(%rsp)
    movq $WOS_SYSCALL_SS, WOS_SC_OFF_SS(%rsp)
    orq $WOS_RFLAGS_BIT1, WOS_SC_OFF_RFLAGS(%rsp)

#ifdef WOS_FAULT_SYSCALL_RET_RAX
    /* Kontrol negatif: rusak slot hasil sebelum pop. Dipakai CI untuk
     * membuktikan sys_ret_window_ok / sys_nop_ret benar-benar mendeteksi
     * hasil yang salah, bukan selalu 1. Tidak pernah aktif di produksi. */
    movq $-0x21524111, 112(%rsp)   /* 0xffffffffdeadbeef */
#endif

    /*
     * Regresi balapan RAX (N8.3.2.1). Jendela return lama: IF menyala lalu
     * hasil dibaca dari F+112 dengan rsp = F+136, sehingga frame IRQ di
     * F-24..F+136 menimpa F+112. Di sini rsp = F sehingga frame IRQ dibangun
     * di bawah F dan tidak pernah menyentuh frame syscall; putaran ini
     * memaksa interrupt nyata masuk tepat di jendela tersebut.
     * Jalur produksi: syscall_test_ret_spin == 0 -> satu cmpl.
     */
    cmpl $0, syscall_test_ret_spin(%rip)
    je .Lsc_no_spin
    movq timer_tick_count(%rip), %rax
    addq syscall_test_ret_spin(%rip), %rax
    incq %rax                   /* target = tick sekarang + N + 1 */
    movl $0x4000000, %edx       /* batas aman: tidak pernah menggantung */
.Lsc_spin:
    pause
    cmpq %rax, timer_tick_count(%rip)
    jae .Lsc_spin_done
    subl $1, %edx
    jne .Lsc_spin
.Lsc_spin_done:
    movl $0, syscall_test_ret_spin(%rip)
.Lsc_no_spin:

    cli                         /* tidak ada interrupt saat memulihkan */
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    addq $16, %rsp              /* vector + error; rsp = F+136 */

    /* IRETQ memulihkan rip, cs, rflags, rsp, ss dari F+136..F+168 dan
     * mengembalikan rsp tepat ke F+176 = nilai pemanggil. */
    iretq
    .size syscall_entry, .-syscall_entry

/*
 * uint64_t syscall_probe_preserved(void);
 *
 * Menyetel sentinel 32-bit di seluruh GPR yang wajib dipertahankan,
 * menjalankan SYS_NOP, lalu mengembalikan bitmask register yang berubah
 * (0 = semua utuh). rcx/r11/rax tidak diperiksa: ketiganya diubah arsitektur.
 *
 * Bit: 0 rbx, 1 rbp, 2 r12, 3 r13, 4 r14, 5 r15,
 *      6 rdi, 7 rsi, 8 rdx, 9 r8, 10 r9, 11 r10.
 */
    .globl syscall_probe_preserved
    .type syscall_probe_preserved, @function
syscall_probe_preserved:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %r8
    pushq %r9
    pushq %r10

    movq $0x11111111, %rbx
    movq $0x22222222, %rbp
    movq $0x33333333, %r12
    movq $0x44444444, %r13
    movq $0x55555555, %r14
    movq $0x66666666, %r15
    movq $0x77777777, %rdi
    movq $0x12345678, %rsi
    movq $0x23456789, %rdx
    movq $0x3456789a, %r8
    movq $0x456789ab, %r9
    movq $0x56789abc, %r10

    movq %rsp, syscall_probe_rsp_before(%rip)
    xorl %eax, %eax             /* SYS_NOP */
    syscall
    movq %rsp, syscall_probe_rsp_after(%rip)

    xorl %eax, %eax
    cmpq $0x11111111, %rbx
    je .Lpr1
    orq $0x001, %rax
.Lpr1:
    cmpq $0x22222222, %rbp
    je .Lpr2
    orq $0x002, %rax
.Lpr2:
    cmpq $0x33333333, %r12
    je .Lpr3
    orq $0x004, %rax
.Lpr3:
    cmpq $0x44444444, %r13
    je .Lpr4
    orq $0x008, %rax
.Lpr4:
    cmpq $0x55555555, %r14
    je .Lpr5
    orq $0x010, %rax
.Lpr5:
    cmpq $0x66666666, %r15
    je .Lpr6
    orq $0x020, %rax
.Lpr6:
    cmpq $0x77777777, %rdi
    je .Lpr7
    orq $0x040, %rax
.Lpr7:
    cmpq $0x12345678, %rsi
    je .Lpr8
    orq $0x080, %rax
.Lpr8:
    cmpq $0x23456789, %rdx
    je .Lpr9
    orq $0x100, %rax
.Lpr9:
    cmpq $0x3456789a, %r8
    je .Lpr10
    orq $0x200, %rax
.Lpr10:
    cmpq $0x456789ab, %r9
    je .Lpr11
    orq $0x400, %rax
.Lpr11:
    cmpq $0x56789abc, %r10
    je .Lpr12
    orq $0x800, %rax
.Lpr12:

    popq %r10
    popq %r9
    popq %r8
    popq %rdx
    popq %rsi
    popq %rdi
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
    .size syscall_probe_preserved, .-syscall_probe_preserved

/*
 * uint64_t syscall_probe_rsp_repeat(uint64_t n);
 *
 * Menjalankan n SYS_NOP berurutan dan menghitung berapa kali RSP setelah
 * return tidak sama dengan RSP sebelum syscall. Interrupt timer bebas masuk
 * di antara iterasi (IF tidak pernah dimatikan), sehingga ini sekaligus
 * menguji return berulang di bawah interrupt. Hasil 0 = tidak ada drift.
 */
    .globl syscall_probe_rsp_repeat
    .type syscall_probe_rsp_repeat, @function
syscall_probe_rsp_repeat:
    pushq %rbx
    pushq %r12
    pushq %r13
    movq %rdi, %r12             /* sisa iterasi */
    xorl %r13d, %r13d           /* jumlah mismatch */
.Lrp_loop:
    testq %r12, %r12
    jz .Lrp_done
    movq %rsp, %rbx             /* RSP sebelum syscall */
    xorl %eax, %eax             /* SYS_NOP */
    syscall
    cmpq %rbx, %rsp             /* IRETQ harus memulihkan RSP tepat */
    je .Lrp_ok
    incq %r13
.Lrp_ok:
    decq %r12
    jmp .Lrp_loop
.Lrp_done:
    movq %r13, %rax
    popq %r13
    popq %r12
    popq %rbx
    ret
    .size syscall_probe_rsp_repeat, .-syscall_probe_rsp_repeat

/*
 * void syscall_probe_abi6(void);
 *
 * Probe ABI argumen (N8.3.3.3). Menyemai enam sentinel berbeda di RDI, RSI,
 * RDX, R10, R8, R9 lalu menjalankan instruksi SYSCALL yang sebenarnya
 * (SYS_NOP). Dispatcher merekam keenam nilai dari frame ketika
 * syscall_test_abi_capture di-arm, sehingga test membandingkan nilai yang
 * TIBA di dispatcher - bukan nilai yang dikembalikan stub.
 *
 * RCX dan R11 sengaja tidak dipakai: SYSCALL menimpanya dengan return RIP
 * dan RFLAGS pemanggil, jadi keduanya tidak dapat membawa sentinel.
 */
    .globl syscall_probe_abi6
    .type syscall_probe_abi6, @function
syscall_probe_abi6:
    movabsq $WOS_ABI6_SENTINEL_RDI, %rdi
    movabsq $WOS_ABI6_SENTINEL_RSI, %rsi
    movabsq $WOS_ABI6_SENTINEL_RDX, %rdx
    movabsq $WOS_ABI6_SENTINEL_R10, %r10
    movabsq $WOS_ABI6_SENTINEL_R8, %r8
    movabsq $WOS_ABI6_SENTINEL_R9, %r9
    xorl %eax, %eax             /* SYS_NOP */
    syscall
    ret
    .size syscall_probe_abi6, .-syscall_probe_abi6

    .section .note.GNU-stack,"",@progbits
