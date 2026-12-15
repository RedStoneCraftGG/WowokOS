/*
 * WowokOS Next - tabel process dan integrasi lifecycle (N8.4.2.2).
 *
 * Tabel statis paralel dengan slot task: g_proc[i] adalah process milik
 * g_tasks[i]. Tidak ada alokasi heap, tidak ada ID space terpisah, dan tidak
 * ada pointer ke TCB (yang akan terhapus oleh memset di task_create /
 * task_release / task_reap).
 *
 * Kontrak critical section:
 *   - process_create(), process_mark_exiting_locked(), dan
 *     process_mark_dead_locked() berjalan dengan IF=0 (pemanggil memegang
 *     region kritis task).
 *   - process_teardown() berjalan SETELAH interrupt dipulihkan dan hanya
 *     membaca snapshot proc_teardown_t.
 */
#include "process_internal.h"

#include "wos/aspace.h"
#include "wos/process.h"
#include "wos/string.h"

#ifdef WOS_HOST_TEST
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);
#define PROC_SAVE() task_test_irq_save()
#define PROC_RESTORE(f) task_test_irq_restore(f)
#else
#include "wos/io.h"
#define PROC_SAVE() irq_save()
#define PROC_RESTORE(f) irq_restore(f)
#endif

static wos_process_t g_proc[WOS_TASK_MAX];
static wos_process_stats_t g_pst;

#ifdef WOS_HOST_TEST
static uint32_t g_teardown_calls;
#endif

static uint32_t slot_of(wos_task_id_t id)
{
    return (uint32_t)(id & 0xFFu);
}

/* Counter penolakan tidak boleh wrap; pola sama dengan sat_inc() di task.c. */
static uint64_t proc_sat_inc(uint64_t v)
{
    return (v == 0xFFFFFFFFFFFFFFFFull) ? v : v + 1u;
}

/* --- pembuatan --- */

int process_create(wos_task_id_t id)
{
    uint32_t slot = slot_of(id);
    if (id == 0 || slot >= (uint32_t)WOS_TASK_MAX)
        return 0;

    uint64_t flags = PROC_SAVE();
    wos_process_t *p = &g_proc[slot];
    /*
     * N8.4.2.3: transisi yang sah hanyalah NONE/DEAD -> ACTIVE. Slot dipilih
     * task_create() hanya ketika TCB-nya UNUSED, yang menurut I5 berarti
     * process NONE atau DEAD; keadaan lain menandakan pelanggaran kontrak.
     * Ditolak di sini supaya record yang masih hidup tidak tertimpa diam-diam.
     */
    if (p->state == WOS_PROC_ACTIVE || p->state == WOS_PROC_EXITING) {
        g_pst.rejected_create = proc_sat_inc(g_pst.rejected_create);
        PROC_RESTORE(flags);
        return 0;
    }
    p->pid = id;
    p->state = WOS_PROC_ACTIVE;
    p->exit_status = 0;
    p->flags = 0;
    p->aspace_slot = WOS_ASPACE_SLOT_NONE;
    p->aspace_gen = 0;
    p->aspace_pml4 = 0;
    p->kstack_va = 0;
#ifdef WOS_FAULT_PROC_BAD_FLAGS
    /* Kontrol negatif N8.4.2.4: flag kepemilikan tanpa resource. */
    p->flags = WOS_PROC_FLAG_AS_OWNED;
#endif
    g_pst.created++;
    PROC_RESTORE(flags);
    return 1;
}

/* --- snapshot untuk pemanggil --- */

int process_get_info(wos_task_id_t pid, wos_process_info_t *out)
{
    if (out == 0)
        return 0;

    uint32_t slot = slot_of(pid);
    if (pid == 0 || slot >= (uint32_t)WOS_TASK_MAX) {
        g_pst.rejected_query = proc_sat_inc(g_pst.rejected_query);
        return 0;
    }

    uint64_t flags = PROC_SAVE();
    const wos_process_t *p = &g_proc[slot];

#ifdef WOS_FAULT_PROC_STALE_PID
    /* Kontrol negatif N8.4.2.3: hanya indeks slot yang diperiksa, PID penuh
     * dan generation diabaikan - handle basi akan diterima. */
    if (p->state == WOS_PROC_NONE) {
        g_pst.rejected_query = proc_sat_inc(g_pst.rejected_query);
        PROC_RESTORE(flags);
        return 0;
    }
#else
    if (p->state == WOS_PROC_NONE || p->pid != pid) {
        g_pst.rejected_query = proc_sat_inc(g_pst.rejected_query);
        PROC_RESTORE(flags);
        return 0;
    }

    /*
     * ACTIVE/EXITING: task harus masih ada dan ID-nya cocok (generation sama).
     * DEAD: TCB sudah UNUSED, jadi pemeriksaan ini DILEWATI - kalau tidak,
     * record DEAD tidak akan pernah dapat dibaca dan exit status hilang.
     */
    if (p->state != WOS_PROC_DEAD) {
        wos_task_info_t ti;
        if (!task_get_info(pid, &ti) || ti.id != pid) {
            g_pst.rejected_query = proc_sat_inc(g_pst.rejected_query);
            PROC_RESTORE(flags);
            return 0;
        }
    }
#endif

    /* Nolkan lebih dulu: struct punya padding antara flags dan aspace_pml4,
     * dan snapshot harus deterministik (tanpa byte padding yang tidak
     * diinisialisasi). Pola sama dengan task_get_info(). */
    memset(out, 0, sizeof(*out));
    out->pid = p->pid;
    out->state = p->state;
    /*
     * N8.4.2.3: status hanya FINAL pada EXITING dan DEAD.
     *
     * process_exit() menyimpan status sebelum task_exit() sempat berjalan,
     * sehingga selama state masih ACTIVE record dapat berisi nilai yang belum
     * resmi. Nilai itu tidak boleh dilaporkan sebagai status akhir: pemanggil
     * akan menyimpulkan task sudah keluar padahal masih hidup. ACTIVE selalu
     * dilaporkan 0 (nilai awal record), EXITING/DEAD melaporkan nilai apa
     * adanya tanpa konversi.
     */
    out->exit_status = (p->state == WOS_PROC_ACTIVE) ? 0 : p->exit_status;
    out->flags = p->flags;
    out->aspace_pml4 = p->aspace_pml4;
    out->kstack_va = p->kstack_va;
    PROC_RESTORE(flags);
    return 1;
}

/* --- keluar --- */

void process_exit(int32_t status)
{
    /*
     * Status disimpan lebih dulu sebagai store biasa. Bila task di-preempt
     * di antara sini dan task_exit(), record masih ACTIVE sehingga status
     * yang belum "resmi" itu tidak terbaca sebagai keadaan process yang aneh.
     * Transisi ACTIVE -> EXITING sendiri terjadi di dalam critical section
     * task_exit(), sehingga tidak pernah ada jendela "process EXITING tetapi
     * task masih RUNNING".
     */
#ifdef WOS_FAULT_PROC_CORRUPT_STATUS
    /* Kontrol negatif N8.4.2.3: nilai status dirusak sebelum disimpan. */
    status = (int32_t)(status ^ 0x5A5A5A5A);
#endif
    wos_task_id_t id = task_current_id();
    if (id != 0) {
        uint32_t slot = slot_of(id);
        if (slot < (uint32_t)WOS_TASK_MAX && g_proc[slot].pid == id)
            g_proc[slot].exit_status = status;
    }

#ifdef WOS_HOST_TEST
    /*
     * Host tidak mengompilasi task_exit() (diguard #ifndef WOS_HOST_TEST).
     * Helper ini menjalankan transisi TERMINATED + hook process yang sama,
     * sehingga urutan "status disimpan -> EXITING" tetap diuji di host.
     */
    if (id != 0)
        (void)task_test_mark_terminated(id);
    return;
#else
    task_exit();
    __builtin_unreachable();
#endif
}

/* --- transisi di dalam critical section task --- */

void process_mark_exiting_locked(uint32_t slot)
{
#ifdef WOS_FAULT_PROC_NO_EXIT_HOOK
    /* Kontrol negatif N8.4.2.3: transisi ACTIVE -> EXITING dilewati. */
    return;
#endif
    if (slot >= (uint32_t)WOS_TASK_MAX)
        return;
    wos_process_t *p = &g_proc[slot];
    if (p->state != WOS_PROC_ACTIVE) {
        /* NONE: tidak ada process. DEAD/EXITING: transisi tidak sah - process
         * sudah melewati titik ini, jadi ini pelanggaran kontrak, bukan no-op
         * yang wajar. Dihitung supaya tidak hilang diam-diam. */
        if (p->state == WOS_PROC_DEAD || p->state == WOS_PROC_EXITING)
            g_pst.rejected_transition = proc_sat_inc(g_pst.rejected_transition);
        return;
    }
    p->state = WOS_PROC_EXITING;
    g_pst.exiting++;
}

void process_mark_dead_locked(uint32_t slot, wos_task_state_t task_state,
                              proc_teardown_t *rec)
{
    if (rec == 0)
        return;

    /* Default: tidak ada resource. Pemanggil boleh langsung teardown. */
    rec->slot = slot;
    rec->flags = 0;
    rec->pid = 0;
    rec->aspace_pml4 = 0;
    rec->kstack_va = 0;
    rec->aspace_slot = WOS_ASPACE_SLOT_NONE;
    rec->aspace_gen = 0;

    if (slot >= (uint32_t)WOS_TASK_MAX)
        return;

#ifdef WOS_FAULT_PROC_NO_RELEASE_STATE
    /* Kontrol negatif N8.4.2.3: state process tidak diubah saat pelepasan. */
    return;
#endif

    wos_process_t *p = &g_proc[slot];
    /* NONE: tidak ada process. DEAD: kepemilikan sudah dipindahkan pada
     * pemanggilan sebelumnya, sehingga penandaan kedua tidak boleh
     * memindahkan apa pun (mencegah double teardown). */
    if (p->state == WOS_PROC_NONE || p->state == WOS_PROC_DEAD)
        return;

    /* Defensif: pemanggil sudah menolak RUNNING, tetapi helper tidak boleh
     * melepas process milik task yang masih berjalan. */
    if (task_state == WOS_TASK_RUNNING) {
        g_pst.rejected_transition = proc_sat_inc(g_pst.rejected_transition);
        return;
    }

    /* ACTIVE -> DEAD berarti task dilepas tanpa pernah menjalani task_exit
     * (READY/BLOCKED). Dicatat terpisah: ini bukan exit, jadi status tetap 0
     * dan tidak boleh dihitung sebagai process yang "keluar". */
    if (p->state == WOS_PROC_ACTIVE)
        g_pst.released_before_exit++;

    /* Pindahkan kepemilikan ke record, lalu kosongkan di tabel. Pada titik
     * ini resource tidak lagi dimiliki process, sehingga slot boleh dipakai
     * ulang tanpa membuat teardown menyentuh pemilik baru. */
    rec->pid = p->pid;
    rec->flags = p->flags;
    rec->aspace_pml4 = p->aspace_pml4;
    rec->kstack_va = p->kstack_va;

    /*
     * N8.4.3.4.4: pindahkan kepemilikan registry secara ATOMIK dengan
     * pengosongan record process. Fungsi ini sudah dipanggil dengan IF=0 dan
     * TCB sudah di-memset oleh pemanggil, sehingga pada titik ini tidak ada
     * task yang mereferensikan root. Setelah klaim, slot RETIRED: handle
     * eksternal tidak dapat menyelesaikannya lagi dan aspace_destroy()
     * menolaknya, jadi record inilah satu-satunya otoritas pembebasan.
     */
    int have_as = (p->aspace_slot != WOS_ASPACE_SLOT_NONE);
    int claimed = 0;
    if (have_as) {
        aspace_t h;
        /*
         * N8.4.3.5.4.2: gate memakai handle, bukan cache root. Klaim
         * memverifikasi slot, generation, owner PID, dan root terhadap
         * registry dalam region IF=0 yang sama.
         */
        if (p->aspace_pml4 != 0 &&
            aspace_claim_teardown(p->aspace_slot, p->aspace_gen, p->pid,
                                  p->aspace_pml4, &h)) {
            rec->aspace_slot = h.slot;
            rec->aspace_gen = h.gen;
            claimed = 1;
        }
        /*
         * Klaim gagal: jangan bersihkan metadata process dan jangan
         * berpura-pura ownership sudah berpindah. rec->aspace_slot tetap
         * NONE (tidak ada otoritas reclamation), sementara metadata yang
         * tidak cocok dibiarkan terlihat oleh invariant checker (O6).
         */
    }

    if (!have_as || claimed) {
        p->flags = 0;
        p->aspace_slot = WOS_ASPACE_SLOT_NONE;
        p->aspace_gen = 0;
        p->aspace_pml4 = 0;
    }
    p->kstack_va = 0;
#ifdef WOS_FAULT_PROC_BAD_TEARDOWN
    /* Kontrol negatif N8.4.2.4: snapshot mengaku memiliki resource yang
     * tidak didukung teardown, sehingga hitungan unsupported harus naik. */
    rec->aspace_pml4 = 0x1000ull;
    rec->flags = WOS_PROC_FLAG_AS_OWNED;
    /* Slot/gen palsu: aspace_free_retired() harus menolak dan menghitung. */
    rec->aspace_slot = 1;
    rec->aspace_gen = 0xDEADBEEFu;
#endif
#ifdef WOS_FAULT_PROC_CLEAR_STATUS
    /* Kontrol negatif N8.4.2.3: status akhir dihapus saat transisi DEAD. */
    p->exit_status = 0;
#endif
    p->state = WOS_PROC_DEAD;
    g_pst.dead++;
#ifdef WOS_FAULT_PROC_BAD_STATE
    /* Kontrol negatif N8.4.2.4: nilai state di luar enum. */
    p->state = (wos_process_state_t)99;
#endif
#ifdef WOS_FAULT_PROC_DUP_PID
    /* Kontrol negatif N8.4.2.4: PID tidak lagi menempel pada slotnya. */
    p->pid = p->pid ^ 1u;
#endif
}

/* --- teardown di luar critical section --- */

void process_teardown(const proc_teardown_t *rec)
{
    if (rec == 0)
        return;

#ifdef WOS_HOST_TEST
    g_teardown_calls++;
#endif
    g_pst.teardown_records++;

    /*
     * N8.4.2 belum mengalokasikan address space maupun kernel stack, sehingga
     * jalur ini harus selalu kosong. Bila tidak kosong, resource TIDAK
     * dibebaskan (belum ada implementasinya) tetapi dihitung supaya
     * kebocoran diam-diam tidak lolos: CI meng-assert hitungan ini 0.
     * N8.4.3/N8.4.5 wajib mengganti cabang ini dengan pembebasan nyata.
     */
    int unsupported = 0;

    if (rec->aspace_slot != WOS_ASPACE_SLOT_NONE) {
        aspace_t h;
        h.slot = rec->aspace_slot;
        h.gen = rec->aspace_gen;
        /* Satu-satunya jalur pembebasan address space. Bila pemeriksaan
         * pra-bebas gagal, aspace_free_retired() tidak membebaskan apa pun
         * dan slot dibiarkan RETIRED - leak yang tercatat, bukan pembebasan
         * spekulatif. */
        if (!aspace_free_retired(&h, rec->pid))
            unsupported = 1;
    } else if (rec->aspace_pml4 != 0) {
        unsupported = 1; /* root tanpa slot registry: tidak boleh ditebak */
    }

    if (unsupported || rec->kstack_va != 0 ||
        (rec->flags & (WOS_PROC_FLAG_AS_OWNED | WOS_PROC_FLAG_KSTACK_OWNED)) != 0) {
        g_pst.teardown_unsupported = proc_sat_inc(g_pst.teardown_unsupported);
    }
}

/* --- akses baca --- */

/*
 * N8.4.3.5.3.2: mengikat address space ke record process. Pemanggil wajib
 * memegang IF=0 (dipanggil dari task_create_impl).
 *
 * Urutan: validasi record -> klaim owner di registry -> tulis metadata.
 * Klaim dilakukan SEBELUM penulisan sehingga kegagalan klaim tidak
 * meninggalkan metadata parsial; penulisan setelah klaim tidak dapat gagal.
 */
int process_bind_aspace(uint32_t proc_slot, const struct wos_aspace_s *a,
                        uint64_t *root_out)
{
    if (a == 0 || proc_slot >= (uint32_t)WOS_TASK_MAX)
        return 0;

    wos_process_t *p = &g_proc[proc_slot];
    if (p->state != WOS_PROC_ACTIVE)
        return 0;
    /* Satu process, satu address space. */
    if (p->aspace_slot != WOS_ASPACE_SLOT_NONE)
        return 0;

    uint64_t root = 0;
    if (!aspace_claim_owner(a, p->pid, &root))
        return 0;

    p->aspace_slot = a->slot;
    p->aspace_gen = a->gen;
    p->aspace_pml4 = root;
    p->flags |= WOS_PROC_FLAG_AS_OWNED;
    if (root_out != 0)
        *root_out = root;
    return 1;
}

int process_abort_create_locked(uint32_t proc_slot, wos_task_id_t pid)
{
    if (proc_slot >= (uint32_t)WOS_TASK_MAX || pid == 0)
        return 0;

    wos_process_t *p = &g_proc[proc_slot];
    /* Hanya record yang baru dibuat untuk task ini. */
    if (p->state != WOS_PROC_ACTIVE || p->pid != pid)
        return 0;
    /* Belum boleh memiliki resource apa pun: kalau ada, pemanggil salah
     * memakai helper ini dan harus melalui jalur termination. */
    if (p->aspace_slot != WOS_ASPACE_SLOT_NONE || p->aspace_pml4 != 0 ||
        p->kstack_va != 0 || p->flags != 0)
        return 0;

    p->state = WOS_PROC_NONE;
    p->pid = 0;
    p->exit_status = 0;
    return 1;
}

int process_root_in_use(uint64_t root_phys)
{
    if (root_phys == 0)
        return 0;
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++) {
        const wos_process_t *p = &g_proc[i];
        if (p->state != WOS_PROC_ACTIVE && p->state != WOS_PROC_EXITING)
            continue;
        if (p->aspace_pml4 == root_phys)
            return 1;
    }
    return 0;
}

const wos_process_t *process_peek(uint32_t slot)
{
    if (slot >= (uint32_t)WOS_TASK_MAX)
        return 0;
    return &g_proc[slot];
}

void process_snapshot(wos_process_slot_t *out, uint32_t cap,
                      wos_process_counts_t *counts)
{
    wos_process_counts_t c = {0, 0, 0, 0};
    uint64_t flags = PROC_SAVE();
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++) {
        const wos_process_t *p = &g_proc[i];
        if (p->state == WOS_PROC_NONE)
            continue;
        if (p->state == WOS_PROC_ACTIVE)
            c.active++;
        else if (p->state == WOS_PROC_EXITING)
            c.exiting++;
        else if (p->state == WOS_PROC_DEAD)
            c.dead++;

        if (out != 0 && c.rows < cap) {
            wos_process_slot_t *r = &out[c.rows];
            memset(r, 0, sizeof(*r));
            r->slot = i;
            r->pid = p->pid;
            r->state = p->state;
            /* Status hanya final pada EXITING/DEAD; ACTIVE selalu 0. */
            r->exit_status = (p->state == WOS_PROC_ACTIVE) ? 0 : p->exit_status;
            r->flags = p->flags;
            r->aspace_pml4 = p->aspace_pml4;
            r->kstack_va = p->kstack_va;
            c.rows++;
        }
    }
    PROC_RESTORE(flags);
    if (counts != 0)
        *counts = c;
}

void process_get_stats(wos_process_stats_t *out)
{
    if (out == 0)
        return;
    uint64_t flags = PROC_SAVE();
    *out = g_pst;
    PROC_RESTORE(flags);
}

#ifdef WOS_HOST_TEST
void process_test_reset(void)
{
    uint64_t flags = PROC_SAVE();
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++) {
        g_proc[i] = (wos_process_t){0};
        /* N8.4.3.5.2: nol bukan sentinel "tanpa address space"; NONE-lah. */
        g_proc[i].aspace_slot = WOS_ASPACE_SLOT_NONE;
    }
    g_pst = (wos_process_stats_t){0};
    g_teardown_calls = 0;
    PROC_RESTORE(flags);
}

uint32_t process_test_teardown_calls(void)
{
    return g_teardown_calls;
}

int process_test_set_aspace(uint32_t slot, uint32_t aspace_slot,
                            uint32_t aspace_gen, uint64_t root)
{
    if (slot >= (uint32_t)WOS_TASK_MAX)
        return 0;
    uint64_t flags = PROC_SAVE();
    g_proc[slot].aspace_slot = aspace_slot;
    g_proc[slot].aspace_gen = aspace_gen;
    g_proc[slot].aspace_pml4 = root;
    PROC_RESTORE(flags);
    return 1;
}

void process_test_set_status(wos_task_id_t pid, int32_t status)
{
    uint32_t slot = slot_of(pid);
    if (slot >= (uint32_t)WOS_TASK_MAX)
        return;
    uint64_t flags = PROC_SAVE();
    if (g_proc[slot].pid == pid)
        g_proc[slot].exit_status = status;
    PROC_RESTORE(flags);
}
#endif
