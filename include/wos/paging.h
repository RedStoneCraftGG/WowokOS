#ifndef WOS_PAGING_H
#define WOS_PAGING_H

#include <stdint.h>

/*
 * Operasi page table 4-level x86_64 (N7.2).
 *
 * Murni: bekerja pada pointer yang diberikan pemanggil. Di kernel, entri
 * berisi alamat fisik yang sama dengan alamat virtual selama identity
 * mapping masih aktif — dan memang itu alasan identity mapping
 * dipertahankan pada migrasi pertama N7.2. Di host, entri berisi pointer
 * memori biasa, sehingga fungsi ini dapat diuji tanpa QEMU.
 */
#define PTE_P 0x001ULL
#define PTE_RW 0x002ULL
#define PTE_US 0x004ULL
#define PTE_PWT 0x008ULL
#define PTE_PCD 0x010ULL
#define PTE_PS 0x080ULL
#define PTE_NX (1ULL << 63) /* hanya berlaku bila EFER.NXE = 1 */

#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL
#define PTE_2M_MASK 0x000FFFFFFFE00000ULL
#define PTE_1G_MASK 0x000FFFFFC0000000ULL

/* Cast eksplisit ke uint64_t: memanggil makro dengan literal int (mis.
 * PML4_INDEX(0)) akan menggeser int sebesar 39 bit — undefined behavior. */
#define PML4_INDEX(va) ((((uint64_t)(va)) >> 39) & 0x1FFULL)
#define PDPT_INDEX(va) ((((uint64_t)(va)) >> 30) & 0x1FFULL)
#define PD_INDEX(va) ((((uint64_t)(va)) >> 21) & 0x1FFULL)
#define PT_INDEX(va) ((((uint64_t)(va)) >> 12) & 0x1FFULL)

/* Alamat fisik untuk `va`, 0 bila tidak dipetakan. */
uint64_t paging_walk(const uint64_t *pml4, uint64_t va);

/* Entri leaf untuk `va` (termasuk bit permission), 0 bila tidak dipetakan. */
uint64_t paging_walk_entry(const uint64_t *pml4, uint64_t va);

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
 * Menghitung halaman page table yang dijangkau dari `pml4` (PML4 itu sendiri
 * termasuk). Hasil unik disimpan ke `out` bila tidak NULL; mengembalikan
 * jumlahnya. `cap` membatasi berapa alamat yang ditulis.
 */
uint64_t paging_collect_tables(const uint64_t *pml4, uint64_t *out, uint64_t cap);

#endif /* WOS_PAGING_H */
