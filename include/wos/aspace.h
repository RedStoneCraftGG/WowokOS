#ifndef WOS_ASPACE_H
#define WOS_ASPACE_H

#include <stdint.h>

#include "wos/paging.h"
#include "wos/pmm.h"
#include "wos/task.h"

/*
 * WowokOS Next - address space (N8.4.3.3, registry N8.4.3.4.4).
 *
 * Model kepemilikan, dinyatakan eksplisit (tidak disimpulkan dari isi entri
 * page table):
 *
 *   1. Halaman root PML4        -> milik slot registry address space ini.
 *   2. Subtree bersama          -> milik address space kernel:
 *        PML4[0]   identity 0..8 GiB (termasuk LAPIC/IOAPIC MMIO)
 *        PML4[511] image kernel + heap + framebuffer
 *      Dibagikan dengan MENYALIN NILAI ENTRI, bukan deep copy, sehingga
 *      tabel di bawahnya tidak pernah dimiliki address space privat.
 *   3. Halaman tabel privat     -> milik slot registry address space ini
 *        PML4[2..510]; PML4[1] dicadangkan dan wajib kosong.
 *   4. Halaman data fisik       -> TIDAK dimiliki address space ini.
 *
 * Handle publik TIDAK memuat alamat root. Satu-satunya cara memperoleh root
 * non-aktif adalah aspace_root_of(), yang mensyaratkan state LIVE. Dengan
 * begitu root yang sudah RETIRED tidak dapat diperoleh lagi lewat API, dan
 * primitif pemetaan berbasis alamat fisik tidak dapat dipakai untuk
 * memodifikasi address space yang sedang dihancurkan.
 *
 * Tidak ada CR3 yang ditulis di sini.
 */

/* Batas jumlah address space hidup: satu per process ditambah kernel. */
#define WOS_ASPACE_MAX 33u

#define WOS_ASPACE_SLOT_NONE 0xFFFFFFFFu
#define WOS_ASPACE_SLOT_KERNEL 0xFFFFFFFEu

#define WOS_ASPACE_FREE 0u
#define WOS_ASPACE_LIVE 1u
#define WOS_ASPACE_RETIRED 2u

/*
 * Handle. Tidak ada alamat fisik di sini - hanya identitas slot dan
 * generation. Salinan handle tidak pernah memberi akses kedua ke root.
 */
typedef struct wos_aspace_s {
    uint32_t slot;
    uint32_t gen;
} aspace_t;

typedef struct {
    uint64_t created;
    uint64_t destroyed;
    uint64_t rejected;       /* create/destroy/bind ditolak */
    uint64_t tables_freed;   /* halaman tabel privat yang dikembalikan */
    uint64_t retired_failed; /* teardown internal menolak membebaskan */
    uint64_t ref_blocked;    /* destroy ditolak karena masih direferensikan */
} aspace_stats_t;

/*
 * Inisialisasi sekali. Menyimpan PMM dan mencatat root kernel dari CR3.
 * Harus dipanggil setelah CR3 kernel terpasang (setelah vmm_switch).
 */
void aspace_init(pmm_t *pmm);

/* Root PML4 address space kernel; 0 bila belum diinisialisasi. */
uint64_t aspace_kernel_root(void);

/* Handle tetap untuk address space kernel (permanent, tidak dapat dihancurkan). */
const aspace_t *aspace_kernel(void);

/*
 * Membuat address space baru: satu halaman PML4 dari PMM, dinolkan, lalu
 * PML4[0] dan PML4[511] disalin dari root kernel. Transaksional.
 * 1 = berhasil.
 */
int aspace_create(aspace_t *out);

/*
 * Menghancurkan address space. Urutan: validasi + klaim LIVE -> RETIRED di
 * dalam IF=0, validasi subtree di luar IF=0, lalu pembebasan. Bila validasi
 * gagal, tidak ada yang dibebaskan dan slot kembali LIVE tanpa mengubah
 * generation.
 * 1 = berhasil.
 */
int aspace_destroy(aspace_t *a);

/* 1 bila handle menunjuk address space LIVE (atau handle kernel). */
int aspace_is_valid(const aspace_t *a);

/*
 * Menyelesaikan handle menjadi alamat fisik root. Hanya berhasil untuk slot
 * LIVE dengan generation yang cocok. Inilah satu-satunya produsen root
 * non-aktif; pemanggil tidak boleh menyimpan hasilnya melewati transisi
 * handle ke RETIRED.
 */
int aspace_root_of(const aspace_t *a, uint64_t *root_out);

/* Mengikat task READY ke address space ini. Handle divalidasi lebih dulu. */
int aspace_bind_task(wos_task_id_t id, const aspace_t *a);

/*
 * Internal: memindahkan kepemilikan LIVE -> RETIRED untuk teardown process.
 * N8.4.3.5.4.2: identitas ditentukan HANDLE {slot, generation}, bukan
 * pencarian root. Semua validasi (rentang, generation, LIVE, owner bukan nol
 * dan cocok, root cocok dan bukan kernel) serta transisi berada dalam satu
 * region IF=0. Gagal -> registry tidak berubah. Sukses -> owner_pid
 * dipertahankan sebagai diagnostik dan handle disalin ke *out.
 */
int aspace_claim_teardown(uint32_t slot, uint64_t generation,
                          wos_task_id_t owner_pid, uint64_t expected_root,
                          aspace_t *out);

/*
 * Internal: membebaskan slot RETIRED. Hanya jalur teardown process.
 * owner_pid harus cocok dengan owner yang tercatat di registry; PID salah,
 * generation basi, atau double free ditolak tanpa membebaskan satu halaman
 * pun. Bila pemeriksaan gagal, slot DIBIARKAN RETIRED (leak yang tercatat).
 */
int aspace_free_retired(const aspace_t *a, wos_task_id_t owner_pid);

/*
 * N8.4.3.5.3.2: resolusi handle tanpa menyentuh IF. Pemanggil WAJIB sudah
 * memegang IF=0; dipakai setter CR3 agar resolusi dan penulisan berada dalam
 * satu region.
 */
int aspace_resolve_locked(const aspace_t *a, uint64_t *root_out);

/*
 * Mengklaim address space LIVE yang belum dimiliki untuk satu PID.
 * Menolak: handle tidak sah, generation basi, state bukan LIVE, root kernel,
 * atau slot yang sudah dimiliki. owner_pid hanya ditulis setelah semua
 * validasi lulus. IF=0 dipegang sendiri.
 */
int aspace_claim_owner(const aspace_t *a, wos_task_id_t owner,
                       uint64_t *root_out);

/* Melepas klaim; hanya berhasil bila owner_pid sama persis dengan owner. */
int aspace_release_owner(const aspace_t *a, wos_task_id_t owner);

/*
 * N8.4.3.5.2: snapshot satu slot registry untuk invariant checker.
 * Hanya-baca, tidak mengubah metadata. 1 = slot valid dan terisi.
 */
int aspace_peek(uint32_t slot, uint64_t *root, uint32_t *gen,
                uint8_t *state, wos_task_id_t *owner_pid);

/* Jumlah halaman tabel privat (root + PDPT + PD + PT) di bawah root ini. */
uint32_t aspace_private_tables(uint64_t root_phys);

void aspace_get_stats(aspace_stats_t *out);

/* --- pemindai referensi (disuntikkan) --- */

/*
 * Registry tidak mengetahui tabel task/process. Pemindai didaftarkan oleh
 * kernel dan oleh test. Bila salah satu belum terdaftar, aspace_destroy()
 * MENOLAK: tanpa pemindai, "tidak ada referensi" tidak dapat dibuktikan.
 */
typedef int (*aspace_ref_fn)(uint64_t root_phys);
void aspace_set_ref_scanners(aspace_ref_fn task_fn, aspace_ref_fn proc_fn);

#ifdef WOS_HOST_TEST
/* Host tidak dapat mengeksekusi `mov %cr3`; alokator dan root disuntikkan. */
void aspace_test_init(const paging_alloc_t *al, uint64_t kernel_root,
                      uint64_t active_root);
void aspace_test_set_active(uint64_t active_root);
void aspace_test_reset(void);
/* Menulis metadata slot langsung; hanya untuk kontrol negatif invariant. */
int aspace_test_set_slot(uint32_t slot, uint64_t root, uint32_t gen,
                         uint8_t state, wos_task_id_t owner_pid);
#endif

#endif /* WOS_ASPACE_H */
