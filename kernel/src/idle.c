/*
 * WowokOS Next - loop idle dan HLT (N7.6a)
 *
 * Satu-satunya tempat kernel menidurkan CPU. Semua syarat diperiksa di dalam
 * critical section, lalu pasangan `sti; hlt` dieksekusi tanpa instruksi di
 * antaranya:
 *
 *   - `cli` menutup celah bagi ISR untuk mengubah state antara pemeriksaan
 *     dan tidur;
 *   - STI punya jendela bayangan satu instruksi, jadi interrupt yang datang
 *     tepat setelahnya belum dilayani saat HLT dieksekusi;
 *   - interrupt tertunda tersebut langsung membangunkan HLT.
 *
 * Dengan urutan itu tidak ada pola "periksa, buka interrupt, tidur" yang
 * dapat kehilangan wakeup.
 */
#include "wos/idle.h"
#include "wos/task.h"

#ifndef WOS_HOST_TEST
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/kwork.h"
#include "wos/timer.h"

#define RFLAGS_IF 0x200ull
#endif

static uint64_t g_hlt_count;
static uint64_t g_wakeup_count;
static uint64_t g_poll_fallback_count;
static uint64_t g_if_invalid_count;

void idle_init(void)
{
    g_hlt_count = 0;
    g_wakeup_count = 0;
    g_poll_fallback_count = 0;
    g_if_invalid_count = 0;
}

int idle_decide(int if_enabled, int timer_ok, int work_pending, int in_interrupt)
{
    /* IF wajib aktif: HLT dengan IF=0 akan menidurkan CPU tanpa sumber
     * wake-up yang dapat dilayani. */
    if (!if_enabled)
        return 0;
    /* Tanpa timer tidak ada wake-up periodik; keyboard saja tidak cukup
     * dijadikan jaminan. */
    if (!timer_ok)
        return 0;
    /* Pekerjaan tertunda harus diproses lebih dulu. */
    if (work_pending)
        return 0;
    if (in_interrupt)
        return 0;
    return 1;
}

void idle_get_stats(idle_stats_t *out)
{
    if (out == 0)
        return;
    out->hlt_count = g_hlt_count;
    out->wakeup_count = g_wakeup_count;
    out->poll_fallback_count = g_poll_fallback_count;
    out->if_invalid_count = g_if_invalid_count;
}

#ifndef WOS_HOST_TEST
int idle_step(void)
{
    /*
     * Jalur cepat tanpa menyentuh IF: bila syarat dasar tidak terpenuhi,
     * jangan ambil critical section hanya untuk mencatat.
     */
    /* Urutan penting: timer lebih dulu. Tanpa timer, IF memang 0 (tidak ada
     * sti), dan kondisi itu adalah fallback yang wajar — bukan anomali IF. */
    if (!timer_running()) {
        g_poll_fallback_count++;
        return 0;
    }
    if (!irq_interrupts_enabled()) {
        g_if_invalid_count++;
        return 0;
    }

    uint64_t flags = irq_save();
    int if_was = (flags & RFLAGS_IF) != 0;

    /*
     * N7.7.2: task READY tidak boleh ditidurkan. Pemeriksaan dilakukan DI
     * DALAM critical section, jadi wake yang terjadi setelah task_dispatch()
     * mengembalikan 0 tetapi sebelum baris ini tetap terlihat: bila READY
     * sudah ada, HLT dibatalkan. Sebaliknya wake setelah `sti` membangunkan
     * HLT lewat interrupt tertunda (jendela bayangan STI).
     */
    if (task_ready_count() != 0) {
        irq_restore(flags);
        return 0;
    }

    /* Pemeriksaan ulang di dalam critical section: inilah yang menutup celah
     * lost wakeup. kwork_pending() juga memakai critical section sendiri
     * (bersarang, aman). Konteks interrupt dibaca dari penanda dispatcher,
     * bukan diasumsikan: IF=0 saja bukan bukti konteks interrupt. */
    if (!idle_decide(if_was, timer_running(), kwork_pending(),
                     irq_in_interrupt_context())) {
        if (!timer_running())
            g_poll_fallback_count++;
        else if (!if_was)
            g_if_invalid_count++;
        irq_restore(flags);
        return 0;
    }

    /* Satu-satunya HLT. STI dan HLT berurutan tanpa instruksi di antaranya. */
    __asm__ volatile("sti; hlt" ::: "memory");
    g_hlt_count++;

    /* flags.IF = 1 (syarat tidur), jadi ini memulihkan kondisi semula. */
    irq_restore(flags);
    g_wakeup_count++;
    return 1;
}
#endif
