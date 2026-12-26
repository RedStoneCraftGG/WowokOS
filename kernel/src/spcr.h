#ifndef WOS_SPCR_H
#define WOS_SPCR_H

/*
 * WowokOS Next - alur SPCR dua tahap (N8.4.4.1 revisi R4-R6).
 *
 * Header internal: dipakai acpi.c, console.c, main.c, dan unit test host.
 *
 * Parsing/validasi SPCR murni (tanpa akses register UART). Aktivasi UART
 * SPCR hanya boleh terjadi setelah urutan:
 *   parse -> plan (MMIO plan) -> reserve (PMM) -> map_uc + verify_pte
 *   -> activate.
 * Fungsi activate menolak bila state belum SPCR_FLOW_MAPPED_UC.
 */
#include <stdint.h>

#include "mmio_plan.h"
#include "wos/acpi.h"
#include "wos/pmm.h"

/* Register 16550 yang diakses driver: RBR/THR/DLL..LSR (offset 0..5). */
#define WOS_SPCR_REG_SPAN 6ULL

enum {
    SPCR_FLOW_NONE = 0,
    SPCR_FLOW_PARSED,
    SPCR_FLOW_PLANNED,
    SPCR_FLOW_RESERVED,
    SPCR_FLOW_MAPPED_UC, /* MMIO: peta UC terverifikasi lewat page table */
    SPCR_FLOW_IO_READY,  /* System I/O: siap, TANPA klaim verifikasi UC */
    SPCR_FLOW_ACTIVE
};

typedef struct {
    int (*map_uc)(void *ctx, uint64_t page_base, uint64_t page_len, uint64_t *va_out);
    int (*verify_uc)(void *ctx, uint64_t page_base, uint64_t page_len);
    int (*uart_init)(void *ctx, uint64_t base, int mmio, uint32_t baud, int *present);
    void *ctx;
} spcr_backend_t;

typedef struct {
    wos_spcr_t spcr;
    int state;
    int activated;
} spcr_flow_t;

void spcr_flow_init(spcr_flow_t *f);

/* Validasi tabel SPCR mentah (setelah signature/checksum diverifikasi ACPI).
 * 1 = metadata valid untuk driver 16550 8-bit stride-1. Tidak menyentuh
 * register UART. */
int spcr_parse_table(const uint8_t *t, uint32_t len, wos_spcr_t *out);

int spcr_flow_load(spcr_flow_t *f, const wos_spcr_t *s);
int spcr_flow_parse(spcr_flow_t *f, const uint8_t *t, uint32_t len);

/* Parse + validasi rentang MMIO terhadap memory map (tidak tumpang tindih
 * RAM usable). Dipakai console_platform_init / test seam. */
int spcr_flow_offer_table(spcr_flow_t *f, const uint8_t *t, uint32_t len,
                          const wos_memdesc_t *mm, uint64_t mm_count);

int spcr_flow_plan(spcr_flow_t *f, mmio_page_t *list, int *n, int cap);
int spcr_flow_reserve(spcr_flow_t *f, pmm_t *pmm);
int spcr_flow_map_uc(spcr_flow_t *f, const spcr_backend_t *b);
int spcr_flow_activate(spcr_flow_t *f, const spcr_backend_t *b);

/* ACPI-05: 1 hanya bila SPCR MMIO benar-benar dipetakan dan PTE UC-nya
 * terverifikasi. System I/O selalu 0 (tidak ada PTE MMIO yang diperiksa). */
int spcr_flow_uc_verified(const spcr_flow_t *f);

#endif /* WOS_SPCR_H */
