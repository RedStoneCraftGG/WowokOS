/*
 * WowokOS Next - task sentinel preservasi register (N8.2.4.3)
 *
 * Entry task yang memuat sentinel ke seluruh GPR yang disimpan stub IRQ,
 * menunggu sedikitnya tiga tick LAPIC tanpa satu pun `call`/yield, lalu
 * memverifikasi setiap register. Tujuannya membuktikan bahwa frame interrupt
 * benar-benar menyimpan dan memulihkan GPR pada preemption nyata.
 *
 * Mengapa assembly: C tidak menjamin register caller-saved hidup melintasi
 * pemanggilan fungsi, sehingga uji ini tidak dapat ditulis dengan andal di C.
 *
 * Register yang diuji (indeks kegagalan):
 *   1 rax  2 rcx  3 rdx  4 rbx  5 rbp  6 rsi  7 rdi
 *   8 r8   9 r9  10 r10 11 r11 12 r12 13 r13 14 r14 15 r15
 *  16 rsp (invarian posisi stack, bukan sentinel)
 *
 * rcx memegang target tick (bukan pola tetap) karena dipakai sebagai operand
 * `cmp` terhadap memori; `cmp` tidak mengubah rcx sehingga nilai itu tetap
 * hidup melintasi interrupt dan diverifikasi terhadap g_sent_target.
 * rsp tidak boleh ditimpa sentinel; yang diperiksa adalah posisinya tidak
 * berubah setelah frame IRQ push/pop.
 *
 * PENTING: verifikasi dilakukan di DALAM loop, bukan hanya di akhir. Bug
 * urutan pop yang menukar dua register bersifat involusi; bila hanya dicek di
 * akhir, jumlah resume genap akan mengembalikan nilai asli dan bug lolos.
 * Dengan pemeriksaan per iterasi, korupsi terdeteksi pada iterasi pertama
 * setelah resume yang menyebabkan korupsi itu.
 *
 * Hasil ditulis ke simbol global di main.c:
 *   g_sent_fail      0/1
 *   g_sent_fail_reg  indeks register pertama yang gagal
 *   g_sent_preempted 1 bila task_preempt_switch_count bertambah
 *   g_sent_loops     jumlah iterasi loop (bukti loop benar-benar berjalan)
 */
    .text
    .code64

    .globl task_sentinel_entry
    .type task_sentinel_entry, @function
task_sentinel_entry:
    /* Simpan register callee-saved milik pemanggil (trampoline C). */
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, g_sent_rsp(%rip)

    /* Baseline switch SEBELUM sentinel hidup. */
    movq task_preempt_switch_count(%rip), %rax
    movq %rax, g_sent_sw_before(%rip)

    /* Sentinel. Semua nilai < 0x80000000 supaya movq/cmpq imm32 konsisten. */
    movq $0x11111111, %rax
    movq $0x22222222, %rdx
    movq $0x33333333, %rbx
    movq $0x44444444, %rbp
    movq $0x55555555, %rsi
    movq $0x66666666, %rdi
    movq $0x77777777, %r8
    movq $0x08080808, %r9
    movq $0x09090909, %r10
    movq $0x0A0A0A0A, %r11
    movq $0x0B0B0B0B, %r12
    movq $0x0C0C0C0C, %r13
    movq $0x0D0D0D0D, %r14
    movq $0x0E0E0E0E, %r15

    /* Target dihitung SETELAH semua sentinel hidup, sehingga loop selalu
     * menunggu tiga tick penuh dengan register uji aktif. */
    movq timer_tick_count(%rip), %rcx
    addq $3, %rcx
    movq %rcx, g_sent_target(%rip)

.Lsent_wait:
    /* Verifikasi per iterasi: menangkap korupsi tanpa bergantung parity. */
    cmpq $0x11111111, %rax
    jne .Lfail_rax
    cmpq g_sent_target(%rip), %rcx
    jne .Lfail_rcx
    cmpq $0x22222222, %rdx
    jne .Lfail_rdx
    cmpq $0x33333333, %rbx
    jne .Lfail_rbx
    cmpq $0x44444444, %rbp
    jne .Lfail_rbp
    cmpq $0x55555555, %rsi
    jne .Lfail_rsi
    cmpq $0x66666666, %rdi
    jne .Lfail_rdi
    cmpq $0x77777777, %r8
    jne .Lfail_r8
    cmpq $0x08080808, %r9
    jne .Lfail_r9
    cmpq $0x09090909, %r10
    jne .Lfail_r10
    cmpq $0x0A0A0A0A, %r11
    jne .Lfail_r11
    cmpq $0x0B0B0B0B, %r12
    jne .Lfail_r12
    cmpq $0x0C0C0C0C, %r13
    jne .Lfail_r13
    cmpq $0x0D0D0D0D, %r14
    jne .Lfail_r14
    cmpq $0x0E0E0E0E, %r15
    jne .Lfail_r15

    incq g_sent_loops(%rip)
    cmpq %rcx, timer_tick_count(%rip)
    jb .Lsent_wait

    /* rsp: posisi stack tidak boleh berubah melintasi frame IRQ. */
    cmpq %rsp, g_sent_rsp(%rip)
    jne .Lfail_rsp

    movq $0, g_sent_fail(%rip)
    jmp .Lsent_preempt_check

.Lfail_rax: movq $1,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rcx: movq $2,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rdx: movq $3,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rbx: movq $4,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rbp: movq $5,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rsi: movq $6,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rdi: movq $7,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r8:  movq $8,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r9:  movq $9,  g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r10: movq $10, g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r11: movq $11, g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r12: movq $12, g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r13: movq $13, g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r14: movq $14, g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_r15: movq $15, g_sent_fail_reg(%rip); jmp .Lsent_fail
.Lfail_rsp: movq $16, g_sent_fail_reg(%rip); jmp .Lsent_fail

.Lsent_fail:
    movq $1, g_sent_fail(%rip)

.Lsent_preempt_check:
    /* Bukti preemption nyata: counter switch bertambah selama sentinel hidup. */
    movq task_preempt_switch_count(%rip), %rax
    cmpq g_sent_sw_before(%rip), %rax
    jbe .Lsent_done
    movq $1, g_sent_preempted(%rip)

.Lsent_done:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
    .size task_sentinel_entry, .-task_sentinel_entry

    .section .note.GNU-stack,"",@progbits
