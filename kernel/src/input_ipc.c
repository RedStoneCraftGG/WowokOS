/*
 * WowokOS Next - jembatan keyboard -> IPC (N7.7.5.4)
 *
 * Menerbitkan event keyboard ke queue IPC yang di-attach. Dipanggil dari IRQ1
 * dan dari jalur polling, jadi seluruh jalur di sini harus aman di interrupt
 * context: tanpa alokasi, tanpa menunggu, tanpa context switch.
 */
#include "wos/input_ipc.h"

#include "wos/string.h"

#ifdef WOS_HOST_TEST
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);

#define IN_IPC_SAVE() task_test_irq_save()
#define IN_IPC_RESTORE(f) task_test_irq_restore(f)
#else
#include "wos/io.h"
#include "wos/irq.h"

#define IN_IPC_SAVE() irq_save()
#define IN_IPC_RESTORE(f) irq_restore(f)
#endif

/*
 * Pointer di-publikasikan di bawah cli, dibaca tanpa cli oleh IRQ1. Pada
 * x86-64 single-core, load/store pointer yang aligned bersifat atomik, dan
 * IRQ1 tidak dapat menyela saat cli aktif, sehingga tidak ada pointer
 * setengah jadi yang terlihat.
 */
static wos_ipc_t *volatile g_q;

/* Penghitung diagnostik, saturasi. Hanya penulis tunggal (jalur publish). */
static volatile uint32_t g_published;
static volatile uint32_t g_dropped;

static uint32_t sat_inc(uint32_t v)
{
    return (v == 0xFFFFFFFFu) ? v : (v + 1u);
}

int input_ipc_attach(wos_ipc_t *q)
{
    if (q == 0)
        return 0;

    uint64_t flags = IN_IPC_SAVE();

    if (g_q == q) {
        IN_IPC_RESTORE(flags);
        return 1; /* idempoten */
    }
    if (g_q != 0) {
        IN_IPC_RESTORE(flags);
        return 0; /* sudah ada queue lain; tidak ada detach */
    }

    /*
     * Kedua wait queue wajib aktif: queue pensiun tidak boleh menerima
     * publikasi karena wake pada queue DEAD adalah no-op, sehingga pesan
     * menumpuk tanpa pernah membangunkan konsumen.
     */
    if (q->rx_wq.magic != WOS_WAITQ_MAGIC || q->tx_wq.magic != WOS_WAITQ_MAGIC) {
        IN_IPC_RESTORE(flags);
        return 0;
    }

    /*
     * Validasi penuh (storage, capacity, metadata ring, len slot) memakai satu
     * sumber kebenaran yang sudah ada: wos_ipc_audit(). Audit tidak memutasi
     * apa pun dan tidak panic -- ia mengembalikan kode temuan -- sehingga queue
     * rusak ditolak di sini, bukan menjadi panic di dalam IRQ1 pada publikasi
     * pertama. Dipanggil di dalam critical section agar tidak ada interrupt
     * yang melihat queue setengah tervalidasi.
     */
    if (wos_ipc_audit(q) != 0) {
        IN_IPC_RESTORE(flags);
        return 0;
    }

    g_q = q;
    IN_IPC_RESTORE(flags);
    return 1;
}

int input_ipc_publish(const kb_event_t *ev)
{
    if (ev == 0)
        return 0;

    wos_ipc_t *q = g_q;
    if (q == 0)
        return 0; /* tanpa attachment: no-op total, tidak dihitung */

    wos_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = WOS_IPC_TYPE_KBD;
    m.len = (uint32_t)sizeof(wos_ipc_kbd_t);

    wos_ipc_kbd_t k;
    k.key = ev->key;
    k.ch = ev->ch;
    k.mods = ev->mods;
    k.pressed = ev->pressed;
    memcpy(m.data, &k, sizeof(k));

    /* Salinan penuh: buffer lokal boleh dipakai ulang segera setelah ini. */
    if (wos_ipc_try_send(q, &m)) {
        g_published = sat_inc(g_published);
        return 1;
    }

    g_dropped = sat_inc(g_dropped);
    return 0;
}

int input_ipc_attached(void)
{
    return g_q != 0;
}

uint32_t input_ipc_published(void)
{
    return g_published;
}

uint32_t input_ipc_dropped(void)
{
    return g_dropped;
}

#ifdef WOS_HOST_TEST
void input_ipc_test_set_counters(uint32_t published, uint32_t dropped)
{
    g_published = published;
    g_dropped = dropped;
}
#endif
