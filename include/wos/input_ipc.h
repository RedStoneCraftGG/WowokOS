#ifndef WOS_INPUT_IPC_H
#define WOS_INPUT_IPC_H

#include <stdint.h>

#include "wos/ipc.h"
#include "wos/keyboard.h"

/*
 * Jembatan keyboard -> IPC (N7.7.5.4).
 *
 * IRQ1 (dan jalur polling) menerbitkan setiap event keyboard ke queue IPC yang
 * di-attach secara opsional. Tanpa attachment, modul ini no-op total: jalur
 * input yang sudah ada (shell + task input tap) tidak berubah.
 *
 * Hanya wos_ipc_try_send() yang dipakai, jadi aman dari interrupt context:
 * tanpa alokasi, tanpa menunggu, tanpa context switch. Bila queue penuh,
 * event dibuang dan dihitung di input_ipc_dropped(); pengiriman keyboard ke
 * shell TIDAK terpengaruh.
 */

/* Tipe pesan IPC untuk event keyboard. */
#define WOS_IPC_TYPE_KBD 0x4B424431u /* 'K','B','D','1' */

/*
 * Payload event keyboard. Semua informasi kb_event_t dipertahankan; `len`
 * pesan = sizeof(wos_ipc_kbd_t) = 6 byte (padding alignment 2), jauh di bawah
 * WOS_IPC_PAYLOAD_MAX.
 */
typedef struct {
    uint16_t key;    /* WOS_KEY_* */
    char ch;         /* 0 bila tombol tidak menghasilkan karakter */
    uint8_t mods;    /* WOS_MOD_* saat event terjadi */
    uint8_t pressed; /* 1 = make, 0 = break */
} wos_ipc_kbd_t;

/*
 * 1 = queue terpasang (atau sudah terpasang ke queue yang sama), 0 = ditolak.
 *
 * Syarat: `q` dan `q->slots` tidak NULL, capacity 1..WOS_IPC_CAPACITY_MAX,
 * kedua wait queue aktif (objek sudah diinisialisasi lewat wos_ipc_init()),
 * DAN seluruh metadata ring konsisten (count/head/tail, termasuk relasi
 * `count == (tail + capacity - head) % capacity` atau `head == tail` saat
 * penuh). Validasi memakai wos_ipc_audit(), jadi queue yang rusak ditolak di
 * sini -- bukan panic di dalam IRQ1 pada publikasi pertama. Queue pensiun
 * ditolak.
 *
 * Attachment bersifat permanen: tidak ada detach, dan queue lain ditolak
 * selama satu queue masih terpasang. Queue + storage wajib berumur statis
 * (tidak boleh di-init ulang, dibebaskan, atau dipakai ulang) karena IRQ dapat
 * menerbitkan kapan saja.
 */
int input_ipc_attach(wos_ipc_t *q);

/*
 * Menerbitkan satu event ke queue yang terpasang.
 * 1 = pesan masuk antrean; 0 = tidak ada attachment, argumen NULL, atau queue
 * penuh (dihitung sebagai drop). Aman dipanggil dari ISR maupun task.
 */
int input_ipc_publish(const kb_event_t *ev);

int input_ipc_attached(void);
uint32_t input_ipc_published(void); /* saturasi di UINT32_MAX */
uint32_t input_ipc_dropped(void);   /* saturasi di UINT32_MAX */

/*
 * Helper bookkeeping demo `ipckbd`: 1 bila `id` masih menunjuk task yang hidup
 * (generation cocok dan belum TERMINATED). Dipakai untuk memulihkan slot
 * konsumen yang sudah mati; bukan bagian dari kontrak IPC.
 */
static inline int input_ipc_task_alive(wos_task_id_t id)
{
    if (id == 0)
        return 0;

    wos_task_info_t info;
    if (!task_get_info(id, &info))
        return 0;
    return info.state != WOS_TASK_TERMINATED;
}

#ifdef WOS_HOST_TEST
/* Hook test: menetapkan penghitung untuk menguji saturasi. */
void input_ipc_test_set_counters(uint32_t published, uint32_t dropped);
#endif

#endif /* WOS_INPUT_IPC_H */
