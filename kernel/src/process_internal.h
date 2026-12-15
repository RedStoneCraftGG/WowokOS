#ifndef WOS_PROCESS_INTERNAL_H
#define WOS_PROCESS_INTERNAL_H

/*
 * WowokOS Next - antarmuka internal process <-> task (N8.4.3.5.3.2.2).
 *
 * Header ini HANYA untuk modul kernel yang membentuk lifecycle task
 * (task.c). Tidak dipasang di include/wos, sehingga tidak menjadi bagian
 * API publik: caller umum tidak boleh mengubah kepemilikan address space
 * tanpa ikut menjaga konsistensi TCB.ctx.cr3.
 */
#include <stdint.h>

#include "wos/aspace.h"
#include "wos/process.h"
#include "wos/task.h"

/*
 * IF=0 wajib (dipanggil dari task_create_impl). Mengklaim owner di registry
 * lebih dulu, lalu menulis {slot, gen, pml4} ke record process. Kegagalan
 * klaim tidak meninggalkan metadata parsial.
 *
 * Pemanggil WAJIB menulis TCB.ctx.cr3 dari *root_out; tanpa itu O5
 * dilanggar. Satu-satunya pemanggil yang sah adalah jalur pembuatan task.
 */
int process_bind_aspace(uint32_t proc_slot, const struct wos_aspace_s *a,
                        uint64_t *root_out);

/*
 * IF=0 wajib. Membatalkan record yang baru dibuat task_create() ketika
 * binding gagal, mengembalikannya ke NONE.
 *
 * Hanya menerima record ACTIVE dengan PID yang sama dan tanpa resource
 * apa pun - sehingga tidak dapat dipakai untuk mengakhiri process yang
 * sudah berjalan. Tidak melakukan reclamation address space dan tidak
 * melewati jalur termination/teardown.
 */
int process_abort_create_locked(uint32_t proc_slot, wos_task_id_t pid);

#endif /* WOS_PROCESS_INTERNAL_H */
