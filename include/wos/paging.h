#ifndef WOS_PAGING_H
#define WOS_PAGING_H

#include <stdint.h>

/*
 * Operasi page table 4-level x86_64 (N7.2, N8.4.4.1).
 *
 * Seluruh API publik menerima ALAMAT FISIK (uint64_t), bukan pointer.
 * Akses ke halaman tabel dilakukan lewat resolver dua fase (N8.4.4.1):
 *   - bootstrap: identity mapping loader (sebelum CR3 berpindah)
 *   - physmap   : direct physical map di PML4[511] (setelah CR3 berpindah)
 * Tidak ada lagi ketergantungan pada identity mapping PML4[0] untuk
 * mengakses halaman page table. Di host test, resolver adalah backend
 * arena yang menerjemahkan alamat fisik simulasi ke pointer host.
 */
#define PTE_P 0x001ULL
#define PTE_RW 0x002ULL
#define PTE_US 0x004ULL
#define PTE_PWT 0x008ULL
#define PTE_PCD 0x010ULL
#define PTE_PS 0x080ULL
#define PTE_NX (1ULL << 63) /* hanya berlaku bila EFER.NXE = 1 */

/* Pada entri 2 MiB, bit 12 adalah PAT — bukan bagian alamat fisik. */
#define PTE_PAT_LARGE (1ULL << 12)

#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL
#define PTE_2M_MASK 0x000FFFFFFFE00000ULL
#define PTE_1G_MASK 0x000FFFFFC0000000ULL

/* Cast eksplisit ke uint64_t: memanggil makro dengan literal int (mis.
 * PML4_INDEX(0)) akan menggeser int sebesar 39 bit — undefined behavior. */
#define PML4_INDEX(va) ((((uint64_t)(va)) >> 39) & 0x1FFULL)
#define PDPT_INDEX(va) ((((uint64_t)(va)) >> 30) & 0x1FFULL)
#define PD_INDEX(va) ((((uint64_t)(va)) >> 21) & 0x1FFULL)
#define PT_INDEX(va) ((((uint64_t)(va)) >> 12) & 0x1FFULL)

/* --- Resolver alamat fisik -> pointer (N8.4.4.1) ---------------------- */
typedef int (*paging_phys_resolve_fn)(void *ctx, uint64_t pa, void **out);
void paging_set_resolver(paging_phys_resolve_fn fn, void *ctx);

/* Menerjemahkan alamat fisik halaman tabel ke pointer yang dapat dibaca.
 * NULL bila resolver belum dipasang atau translasi gagal (tidak pernah
 * mengembalikan pointer semu). */
void *paging_phys_to_ptr(uint64_t pa);

/* Alamat fisik untuk `va` pada root `root_phys`, 0 bila tidak dipetakan. */
uint64_t paging_walk(uint64_t root_phys, uint64_t va);

/* Entri leaf untuk `va` pada root `root_phys`, 0 bila tidak dipetakan. */
uint64_t paging_walk_entry(uint64_t root_phys, uint64_t va);

/*
 * Kebijakan permission image kernel berdasarkan section.
 *   [text_start, rodata_start)  -> read-only, executable
 *   [rodata_start, data_start)  -> read-only, NX
 *   [data_start, kernel_end)    -> writable, NX
 * `nx` = 0 menghasilkan tabel tanpa bit NX (CPU tanpa dukungan NX).
 */
uint64_t paging_kernel_flags(uint64_t va, uint64_t text_start, uint64_t rodata_start,
                             uint64_t data_start, uint64_t kernel_end, int nx);

/*
 * Menghitung halaman page table yang dijangkau dari `root_phys` (PML4 itu
 * sendiri termasuk). Hasil unik disimpan ke `out` sebagai ALAMAT FISIK
 * (bukan pointer virtual physmap) bila tidak NULL; mengembalikan jumlahnya.
 * `cap` membatasi berapa alamat yang ditulis.
 */
uint64_t paging_collect_tables(uint64_t root_phys, uint64_t *out, uint64_t cap);

/*
 * Memecah satu entri 2 MiB pada `pd[index]` menjadi 512 entri 4 KiB di `pt`.
 * Semua atribut dipertahankan (P/RW/US/PWT/PCD/NX); bit PS dibuang dan bit
 * PAT halaman besar (bit 12) tidak dapat dipetakan ke entri 4 KiB tanpa
 * dukungan PAT, sehingga entri seperti itu DITOLAK.
 *
 * 1 bila berhasil, 0 bila entri tidak present, bukan 2 MiB, atau memakai PAT.
 */
int paging_split_large(uint64_t pd_phys, uint64_t index, uint64_t pt_phys);

/*
 * Atribut untuk halaman MMIO perangkat: present, writable, NX, dan
 * PCD|PWT. Kombinasi ini memilih indeks PAT 3; apakah indeks itu benar-benar
 * UC bergantung pada IA32_PAT dan diverifikasi di vmm_map_mmio() lewat
 * pat_mmio_is_uc(), bukan diasumsikan.
 */
/*
 * --- Pemetaan berakar (N8.4.3.2) ---
 *
 * `root_phys` adalah ALAMAT FISIK PML4 yang selaras 4096. Halaman tabel
 * diakses lewat resolver (paging_phys_to_ptr), bukan lewat identity map.
 * Parameter ini bukan pointer sembarang: pemanggil harus memberikan alamat
 * fisik, bukan alamat virtual. Kontrak ini divalidasi (bukan diasumsikan):
 * root 0 atau tidak selaras ditolak.
 *
 * Fungsi di bawah TIDAK PERNAH menulis CR3, tidak melakukan flush, dan tidak
 * menyentuh root lain. Pemanggil yang memetakan ke root AKTIF bertanggung
 * jawab melakukan invalidasi TLB.
 */
typedef struct {
    uint64_t (*alloc)(void *ctx);            /* halaman fisik baru; 0 = gagal */
    void (*release)(void *ctx, uint64_t page); /* kembalikan halaman tabel */
    void *ctx;
} paging_alloc_t;

/*
 * Memetakan satu halaman 4 KiB va -> pa dengan flags pada root tertentu.
 * Level PML4/PDPT/PD dibuat bila belum ada. Entri yang sudah ada TIDAK
 * ditimpa: konflik mengembalikan 0.
 *
 * Bila gagal, seluruh halaman tabel yang dibuat oleh pemanggilan ini
 * dilepas kembali lewat release() dan entri induknya dikosongkan, sehingga
 * tidak ada subtree setengah jadi yang tertinggal.
 * *tables_out (boleh NULL) menerima jumlah halaman tabel yang dibuat.
 */
int paging_map4k_into(uint64_t root_phys, uint64_t va, uint64_t pa, uint64_t flags,
                      const paging_alloc_t *alloc, uint64_t *tables_out);

/*
 * Menghapus satu pemetaan 4 KiB dari root tertentu. Tidak membebaskan
 * halaman data maupun halaman tabel: kepemilikan tidak dapat dibuktikan dari
 * struktur page table saja. 1 = entri dihapus, 0 = tidak ada/ tidak didukung.
 */
int paging_unmap4k_into(uint64_t root_phys, uint64_t va);

/* 1 bila va kanonik untuk long mode 48-bit. */
int paging_va_canonical(uint64_t va);

/*
 * Menelusuri root tertentu. 1 = terpetakan (4 KiB), 0 = tidak.
 * *pa_out menerima alamat fisik, *flags_out atribut entri (termasuk NX).
 */
int paging_walk_root(uint64_t root_phys, uint64_t va, uint64_t *pa_out,
                     uint64_t *flags_out);

uint64_t paging_mmio_flags(int nx);

/* 1 bila entri leaf yang sudah ada menunjuk halaman fisik yang berbeda. */
int paging_leaf_mismatch(uint64_t leaf, uint64_t expect_pa);

#endif /* WOS_PAGING_H */
