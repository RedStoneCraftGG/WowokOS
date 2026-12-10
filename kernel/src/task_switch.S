/*
 * WowokOS Next - context switch x86-64 (N7.6b.2 / N7.6b.2.1)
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
 * URUTAN DAN ALASANNYA (N7.6b.2.1):
 *
 *   1. `cli` sebagai instruksi pertama. Seluruh operasi switch berjalan dengan
 *      interrupt maskable mati, jadi tidak ada handler yang dapat berjalan di
 *      atas context yang setengah dipulihkan.
 *   2. Simpan context asal (termasuk RFLAGS asli lewat pushfq).
 *   3. Pulihkan register callee-saved, lalu RFLAGS dengan bit IF DIBERSIHKAN
 *      (`btrq $9`). pushq/popfq di sini masih memakai stack LAMA yang valid,
 *      sehingga tidak ada penulisan ke red zone context tujuan.
 *   4. Tukar rsp dan ambil rip. Setelah titik ini register dan stack tujuan
 *      sudah lengkap.
 *   5. `sti` lalu `jmp *rip` berurutan. Jendela bayangan STI menunda pengenalan
 *      interrupt sampai setelah `jmp`, sehingga interrupt pertama yang masuk
 *      sudah berjalan di atas context tujuan yang utuh — bukan di tengah
 *      pemulihan.
 *
 * Konsekuensi: bit IF selalu 1 setelah switch. Invarian kernel: seluruh
 * context task dibuat dengan IF=1 (WOS_TASK_RFLAGS_INIT) dan switch hanya
 * dipanggil dari normal context dengan IF=1 (diperiksa task_run_once() dan
 * task_exit()).
 *
 * `task_switch_guard` dinaikkan tepat setelah cli dan diturunkan tepat sebelum
 * sti. ISR membacanya: bila pernah terlihat 1, berarti ada interrupt yang
 * masuk di tengah switch (harus tidak pernah terjadi). Dipakai uji runtime V01.
 *
 * Catatan red zone: satu-satunya push/pop terjadi sebelum rsp ditukar, pada
 * stack context asal. Pemanggil task_switch adalah fungsi C yang melakukan
 * call, jadi menurut ABI ia tidak boleh menyimpan data hidup di red zone-nya.
 */
    .text
    .code64

    .globl task_switch
    .type task_switch, @function
task_switch:
    cli
    movl $1, task_switch_guard(%rip)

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

    /* RFLAGS tujuan tanpa IF: interrupt baru dibuka di akhir, setelah rsp dan
     * rip tujuan terpasang. Masih memakai stack lama. */
    movq 64(%rsi), %rax
    btrq $9, %rax
    pushq %rax
    popfq

    movq 72(%rsi), %rdi
    movq 48(%rsi), %rsp

    /*
     * N8.4.3.4.3: pindahkan CR3 SETELAH stack tujuan terpasang dan SEBELUM
     * instruksi berikutnya. Urutan ini wajib: rsp target sudah menunjuk
     * stack di heap kernel (shared PML4[511]), jadi penulisan CR3 tidak
     * membuat stack yang sedang dipakai hilang. %rcx dan %rdx scratch -
     * keduanya tidak termasuk context yang disimpan.
     * Root yang sama dilewati supaya TLB tidak dibuang percuma.
     */
    movq 80(%rsi), %rcx
    movq %cr3, %rdx
    cmpq %rdx, %rcx
    je .Lsw_cr3_same
    movq %rcx, %cr3
.Lsw_cr3_same:

    movq 56(%rsi), %rax

    /* Jendela kritis berakhir di sini: register dan stack tujuan sudah utuh. */
    movl $0, task_switch_guard(%rip)
    sti
    jmp *%rax

    /* Dicapai ketika context ini dilanjutkan: rsp menunjuk return address
     * dari `call task_switch`. */
.Lresume:
    ret
    .size task_switch, .-task_switch

/*
 * void task_switch_blocked(wos_task_context_t *from, const wos_task_context_t *to);
 *
 * Varian N7.7.2 untuk transisi RUNNING -> BLOCKED. Badan sama dengan
 * task_switch; perbedaannya hanya kontrak dan satu instruksi:
 *
 *   KONTRAK: pemanggil WAJIB sudah `cli` (IF=0). Tidak ada `cli` di sini.
 *
 * Alasannya: transisi BLOCKED harus atomik terhadap wake. C menahan IF=0 dari
 * pemeriksaan sampai `jmp`, sehingga tidak ada interrupt yang dapat
 * membangunkan task di antara "commit block" dan "berpindah context".
 *
 * RFLAGS yang disimpan di-OR dengan bit IF supaya TCB tetap menyatakan
 * "context task berjalan dengan IF=1" (representasi), sementara IF hidup
 * tetap 0 sampai ekor switch. Saat context ini dilanjutkan, jalur restore
 * yang sama membersihkan IF lalu `sti`, jadi eksekusi berlanjut dengan IF=1.
 *
 * Self-check di pintu masuk adalah pertahanan tambahan, bukan pengganti
 * validasi pemanggil: bila IF ternyata 1 (kontrak dilanggar), pelanggaran
 * dicatat dan `cli` fail-safe dijalankan. Guard tetap bekerja: interrupt yang
 * masuk di tengah save/restore terdeteksi lewat task_switch_guard.
 *
 * `.Lresume` dipakai bersama dengan task_switch karena keduanya adalah
 * pemanggilan C biasa dengan layout stack identik.
 */
    .globl task_switch_blocked
    .type task_switch_blocked, @function
task_switch_blocked:
    movl $1, task_switch_guard(%rip)

    pushfq
    popq %rax
    testq $0x200, %rax
    jz .Lblk_contract_ok
    incl task_switch_contract_violations(%rip)
    cli
.Lblk_contract_ok:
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
    orq $0x200, %rax
    movq %rax, 64(%rdi)
    movq $0, 72(%rdi)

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

    /* N8.4.3.4.3: titik CR3 yang sama dengan task_switch. */
    movq 80(%rsi), %rcx
    movq %cr3, %rdx
    cmpq %rdx, %rcx
    je .Lblk_cr3_same
    movq %rcx, %cr3
.Lblk_cr3_same:

    movq 56(%rsi), %rax

    movl $0, task_switch_guard(%rip)
    sti
    jmp *%rax
    .size task_switch_blocked, .-task_switch_blocked

/*
 * void task_irq_resume(uint64_t frame_rsp);
 *
 * Melanjutkan task dari frame interrupt yang tersimpan di stack-nya sendiri.
 * rdi menunjuk field r15 pada frame (lihat wos_regs_t / irq_common).
 *
 * KONTRAK: dipanggil dengan IF=0 dan frame sudah tervalidasi (dalam stack
 * task, cukup ruang untuk 160 byte). Tidak ada `sti`: IF dipulihkan oleh
 * `iretq` dari frame, sehingga interrupt pertama berjalan di context target.
 * `task_switch_guard` dibersihkan tepat sebelum pop, jadi ISR yang (keliru)
 * masuk setelah iretq tidak melihat guard aktif.
 */
    .globl task_irq_resume
    .type task_irq_resume, @function
task_irq_resume:
    movq %rdi, %rsp

    /*
     * N8.4.3.4.3: %rsi membawa CR3 target (plan+32). Stack frame target
     * sudah aktif di rsp, jadi seluruh popq di bawah membaca stack yang
     * benar. %rsi/%rcx/%rdx akan dipulihkan dari frame beberapa instruksi
     * kemudian, sehingga pemakaiannya di sini tidak merusak context.
     */
    movq %rsi, %rcx
    movq %cr3, %rdx
    cmpq %rdx, %rcx
    je .Lres_cr3_same
    movq %rcx, %cr3
.Lres_cr3_same:

    incq task_irq_resume_count(%rip)
    movl $0, task_switch_guard(%rip)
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
    addq $16, %rsp          /* vector + error */
    iretq
    .size task_irq_resume, .-task_irq_resume

/*
 * void task_switch_irq_from_coop(wos_task_context_t *from, uint64_t frame_rsp,
 *                                uint64_t cr3);
 *
 * COOP -> IRQ: bootstrap (atau context kooperatif lain) men-dispatch task
 * yang sebelumnya di-preempt. Context `from` disimpan sebagai COOP biasa
 * (rip = .Lresume) supaya bootstrap dapat dilanjutkan nanti, lalu frame IRQ
 * target dipulihkan lewat task_irq_resume(). Tidak ada `sti` di sini.
 */
    .globl task_switch_irq_from_coop
    .type task_switch_irq_from_coop, @function
task_switch_irq_from_coop:
    cli
    movl $1, task_switch_guard(%rip)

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
    movq $0, 72(%rdi)

    movq %rsi, %rdi
    /* N8.4.3.4.3: root target lewat argumen ketiga (%rdx) -> %rsi, sesuai
     * kontrak task_irq_resume. Tanpa ini %rsi masih berisi alamat frame. */
    movq %rdx, %rsi
    jmp task_irq_resume
    .size task_switch_irq_from_coop, .-task_switch_irq_from_coop

/*
 * uint64_t task_probe_rsp(void);
 *
 * Mengembalikan nilai rsp tepat di pintu masuk fungsi ini. Dipanggil dari
 * entry task: hasilnya % 16 == 8 membuktikan pemanggil memanggil fungsi C
 * dengan alignment ABI System V yang benar (uji V04).
 */
    .globl task_probe_rsp
    .type task_probe_rsp, @function
task_probe_rsp:
    movq %rsp, %rax
    ret
    .size task_probe_rsp, .-task_probe_rsp

/*
 * void task_entry_trampoline_entry(void *context);
 *
 * Titik masuk task baru. rip context awal menunjuk ke sini; rdi = context,
 * rsp = stack_top - 8. Nilai rsp dicatat SEBELUM instruksi apa pun menyentuh
 * stack, sehingga dapat dibuktikan % 16 == 8 (uji V03).
 */
    .globl task_entry_trampoline_entry
    .type task_entry_trampoline_entry, @function
task_entry_trampoline_entry:
    movq %rsp, task_trampoline_rsp(%rip)
    jmp task_entry_trampoline_body
    .size task_entry_trampoline_entry, .-task_entry_trampoline_entry

    .section .note.GNU-stack,"",@progbits
