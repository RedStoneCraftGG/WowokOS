/*
 * WowokOS Next - context switch x86-64 (N7.6b.2)
 *
 *   void task_switch(wos_task_context_t *from, const wos_task_context_t *to);
 *
 * Menyimpan register callee-saved System V (r15, r14, r13, r12, rbx, rbp),
 * rsp, titik kelanjutan (rip), dan RFLAGS ke `from`; lalu memulihkan `to` dan
 * melompat ke rip-nya.
 *
 * Layout wos_task_context_t (lihat include/wos/task.h, dijaga
 * _Static_assert di kernel/src/task.c):
 *     0  r15     8  r14    16  r13    24  r12
 *    32  rbx    40  rbp    48  rsp    56  rip
 *    64  rflags 72  rdi
 *
 * Untuk context baru: rip = task_entry_trampoline, rsp = top - 8 (rsp % 16 == 8,
 * state pasca-`call`), rdi = context task.
 *
 * Untuk context yang dilanjutkan: rip = .Lresume, sehingga `ret` di sana
 * kembali ke pemanggil task_switch dengan stack yang sudah dipulihkan.
 *
 * Catatan RFLAGS: pemulihan dilakukan SEBELUM rsp ditukar, jadi `pushq/popfq`
 * memakai stack lama yang masih valid. Setelah popfq interrupt dapat masuk;
 * handler memakai stack lama (masih dimiliki context itu) dan menyelamatkan
 * seluruh register, sehingga nilai sementara di rax/rsi tidak rusak.
 */
    .text
    .code64

    .globl task_switch
    .type task_switch, @function
task_switch:
    /* --- simpan context sekarang --- */
    movq %r15, 0(%rdi)
    movq %r14, 8(%rdi)
    movq %r13, 16(%rdi)
    movq %r12, 24(%rdi)
    movq %rbx, 32(%rdi)
    movq %rbp, 40(%rdi)
    movq %rsp, 48(%rdi)
    leaq .Lresume(%rip), %rax
    movq %rax, 56(%rdi)
    pushfq
    popq %rax
    movq %rax, 64(%rdi)
    /* rdi caller-saved: hanya bermakna pada context awal. Disimpan 0 supaya
     * context yang dilanjutkan tidak membawa nilai acak. */
    movq $0, 72(%rdi)

    /* --- pulihkan context tujuan --- */
    movq 0(%rsi), %r15
    movq 8(%rsi), %r14
    movq 16(%rsi), %r13
    movq 24(%rsi), %r12
    movq 32(%rsi), %rbx
    movq 40(%rsi), %rbp

    movq 64(%rsi), %rax
    pushq %rax
    popfq

    movq 72(%rsi), %rdi
    movq 48(%rsi), %rsp
    movq 56(%rsi), %rax
    jmp *%rax

    /* Dicapai ketika context ini dilanjutkan: rsp menunjuk return address
     * dari `call task_switch`. */
.Lresume:
    ret
    .size task_switch, .-task_switch

    .section .note.GNU-stack,"",@progbits
