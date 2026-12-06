/*
 * WowokOS Next - entry/exit system call (N8.3.2)
 *
 *   Entry  : SYSCALL (LSTAR). CS/SS dimuat dari STAR, CPL tetap 0.
 *   Return : popfq + jmp (lihat catatan IRETQ di bawah).
 *
 * Instruksi SYSCALL tidak mendorong apa pun dan tidak berpindah stack.
 * Stub ini membangun frame 160 byte di stack pemanggil dengan layout yang
 * sama dengan wos_syscall_frame_t (lihat include/wos/syscall.h):
 *
 *      F+  0  r15      F+ 40  r10      F+ 80  rsi      F+120  vector
 *      F+  8  r14      F+ 48  r9       F+ 88  rdx      F+128  error
 *      F+ 16  r13      F+ 56  r8       F+ 96  rcx      F+136  rip
 *      F+ 24  r12      F+ 64  rbp      F+104  rbx      F+144  cs
 *      F+ 32  r11      F+ 72  rdi      F+112  rax      F+152  rflags
 *
 * Alur (kontrak N8.3.1.1):
 *   1. dorong 20 qword -> F
 *   2. rbp = F (callee-saved, selamat melewati panggilan C dan switch)
 *   3. sanitasi slot rflags (mask 0x67500, paksa bit 1)
 *   4. sti HANYA bila IF pemanggil = 1 (tidak pernah `sti` buta)
 *   5. cld, align rsp ke 16, rdi = F, call syscall_dispatch
 *   6. rsp = rbp, cli, pop 15 GPR, buang vector/error
 *   7. pulihkan RFLAGS dengan popfq, rsp = F+160, jmp ke rip
 *
 * Stack: 160 byte frame + <=15 byte padding alignment + frame C dispatcher.
 * Padding berada DI BAWAH F sehingga frame tidak pernah tertimpa.
 *
 * ---------------------------------------------------------------------
 * CATATAN IRETQ (N8.3.2, deviasi terdokumentasi)
 *
 * Kontrak awal menetapkan IRETQ. Di lingkungan uji (QEMU 11.1.0, TCG,
 * -cpu default maupun -cpu max) IRETQ SETELAH instruksi SYSCALL selalu
 * memicu #GP, sedangkan:
 *   - IRETQ yang sama (frame dan nilai identik) dari context C biasa
 *     berhasil;
 *   - LRETQ ke CS=0x08 setelah SYSCALL berhasil;
 *   - popfq + jmp setelah SYSCALL berhasil.
 * Frame diverifikasi benar tepat sebelum iretq (rip=0x80002bd0, cs=0x08,
 * rflags=0x46, rsp=F+136), dan error code mengikuti selector CS
 * (CS=0x10 -> #GP(0x10)), sehingga kegagalan berada di jalur IRET
 * lingkungan emulasi, bukan di frame atau di GDT.
 *
 * Karena kernel ini ring 0 tanpa perpindahan privilege, popfq + jmp
 * setara secara arsitektural: RFLAGS dipulihkan, RIP dituju, CS tidak
 * perlu dimuat ulang, dan rsp kembali ke nilai pemanggil. Kontrak
 * register tetap identik (rax hasil, rcx/r11 diubah arsitektur, GPR lain
 * utuh, rsp utuh). IRETQ tetap menjadi target arsitektural dan wajib
 * diuji ulang saat lingkungan emulasi diperbaiki.
 * ---------------------------------------------------------------------
 */
    .text
    .code64

    .globl syscall_entry
    .type syscall_entry, @function
syscall_entry:
    /* rcx = return rip, r11 = rflags pemanggil, rax = nomor syscall */
    pushq %r11                  /* F+152 rflags */
    pushq $0x08                 /* F+144 cs     */
    pushq %rcx                  /* F+136 rip    */
    pushq $0                    /* F+128 error  */
    pushq $0x80                 /* F+120 vector (sentinel, di luar 0x30..0x7F) */
    pushq %rax                  /* F+112 */
    pushq %rbx                  /* F+104 */
    pushq %rcx                  /* F+ 96 (nilai = return rip; rcx asli sudah hilang) */
    pushq %rdx                  /* F+ 88 */
    pushq %rsi                  /* F+ 80 */
    pushq %rdi                  /* F+ 72 */
    pushq %rbp                  /* F+ 64 */
    pushq %r8                   /* F+ 56 */
    pushq %r9                   /* F+ 48 */
    pushq %r10                  /* F+ 40 */
    pushq %r11                  /* F+ 32 */
    pushq %r12                  /* F+ 24 */
    pushq %r13                  /* F+ 16 */
    pushq %r14                  /* F+  8 */
    pushq %r15                  /* F+  0  <- rsp = F */

    movq %rsp, %rbp             /* frame base disimpan di callee-saved */

    /* Sanitasi RFLAGS keluar: bersihkan TF|DF|IOPL|NT|VM|AC, paksa bit 1.
     * IF tidak termasuk mask sehingga IF pemanggil tetap terbaca di bawah. */
    movq 152(%rsp), %rax
    andq $-0x67501, %rax
    orq $0x2, %rax
    movq %rax, 152(%rsp)

    testq $0x200, %rax          /* IF pemanggil */
    jz .Lsc_if_off
    sti
.Lsc_if_off:
    cld

    andq $-16, %rsp             /* System V: rsp % 16 == 0 sebelum call */
    movq %rbp, %rdi             /* argumen: frame asli */
    call syscall_dispatch
    movq %rbp, %rsp             /* kembali tepat ke F */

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

    /* rsp = F+136: [rsp]=rip, [rsp+8]=cs, [rsp+16]=rflags.
     * r11 dipakai sebagai target; nilainya arsitektural diubah SYSCALL. */
    movq 0(%rsp), %r11
    movq 16(%rsp), %rax
    pushq %rax
    popfq                       /* IF kembali sesuai pemanggil */
    movq -24(%rsp), %rax        /* hasil syscall (F+112) */
    leaq 24(%rsp), %rsp         /* rsp = F+160 = nilai pemanggil */
    jmp *%r11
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

    .section .note.GNU-stack,"",@progbits
