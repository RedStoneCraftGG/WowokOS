/*
 * WowokOS Next - stub interrupt perangkat (N7.5c)
 *
 * Berbeda dari isr.S (exception), di sini tidak ada error code dari CPU.
 * Setiap stub mendorong dummy error lalu nomor vektor, sehingga layout frame
 * sama dengan wos_regs_t dan dispatcher C dapat membacanya.
 *
 * Hanya tiga stub yang ada:
 *   0x40  timer LAPIC
 *   0xFF  spurious LAPIC
 *   0x100 sentinel untuk vektor 32..255 yang tidak punya handler sendiri
 *
 * Stub generik memakai sentinel 0x100 — bukan 0xFF — supaya vektor spurious
 * yang sebenarnya tidak ambigu. Konsekuensinya nomor vektor asli untuk stray
 * tidak terbawa; dispatcher membaca LAPIC ISR untuk menebaknya.
 */
    .text
    .code64

    .macro IRQ_STUB name, vec
    .globl \name
\name:
    pushq $0
    pushq $\vec
    jmp irq_common
    .endm

    IRQ_STUB isr_stub_irq1, 0x31
    IRQ_STUB isr_stub_timer, 0x40
    IRQ_STUB isr_stub_spurious, 0xFF
    IRQ_STUB isr_stub_stray, 0x100

/* Sama dengan isr_common di isr.S: urutan push menentukan layout wos_regs_t. */
irq_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, %rdi
    movq %rsp, %rbp
    andq $-16, %rsp
    cld
    call interrupt_dispatch
    movq %rbp, %rsp

    /*
     * N8.2.3: titik keputusan preemption.
     *
     * - interrupt_dispatch() sudah kembali, jadi g_dispatch_depth == 0.
     * - EOI sudah dilakukan handler (timer_irq_handler) sebelum kembali.
     * - IF=0 (interrupt gate) dan tidak ada `sti` sampai stack/context target
     *   valid.
     * - Frame saat ini berada di stack task yang diinterupsi; rbp menunjuk
     *   field r15 (frame base) dan tidak berubah oleh panggilan C karena
     *   rbp adalah callee-saved.
     *
     * task_preempt_prepare() hanya bookkeeping: tidak melakukan switch.
     */
    movq %rbp, %rsp
    andq $-16, %rsp                 /* alignment System V untuk call */
    leaq task_preempt_plan(%rip), %rdi
    call task_preempt_prepare
    movq %rbp, %rsp
    testl %eax, %eax
    jz .Lirq_restore

    /* Simpan frame task saat ini ke TCB-nya (ctx_kind sudah diset C). */
    movq task_preempt_plan+0(%rip), %rcx
    movq %rsp, (%rcx)
    /* N8.2.4.2: hitung keberangkatan task yang benar-benar dieksekusi
     * (task->task maupun layanan bootstrap). Satu increment per switch. */
    incq task_preempt_switch_count(%rip)
    movl $1, task_switch_guard(%rip)

    cmpl $0, task_preempt_plan+24(%rip)
    jne .Lirq_to_irq

    /* --- IRQ -> COOP: pulihkan 10 field, sti setelah rsp target valid --- */
    movq task_preempt_plan+8(%rip), %rsi
    movq 0(%rsi), %r15
    movq 8(%rsi), %r14
    movq 16(%rsi), %r13
    movq 24(%rsi), %r12
    movq 32(%rsi), %rbx
    movq 40(%rsi), %rbp
    movq 64(%rsi), %rax
    btrq $9, %rax
    pushq %rax
    popfq
    movq 72(%rsi), %rdi
    movq 48(%rsi), %rsp

    /* N8.4.3.4.3: CR3 target dari plan, dipasang setelah stack target aktif.
     * Root yang sama dilewati agar TLB tidak dibuang percuma. */
    movq task_preempt_plan+32(%rip), %rcx
    movq %cr3, %rdx
    cmpq %rdx, %rcx
    je .Lirq_cr3_same
    movq %rcx, %cr3
.Lirq_cr3_same:

    movq 56(%rsi), %rax
    movl $0, task_switch_guard(%rip)
    sti
    jmp *%rax

    /* --- IRQ -> IRQ: lanjutkan frame target lewat task_irq_resume --- */
.Lirq_to_irq:
    movq task_preempt_plan+16(%rip), %rdi
    /* N8.4.3.4.3: CR3 target untuk jalur resume frame. */
    movq task_preempt_plan+32(%rip), %rsi
    jmp task_irq_resume

.Lirq_restore:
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

    addq $16, %rsp
    iretq
