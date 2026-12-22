#ifndef WOS_ACPI_H
#define WOS_ACPI_H

#include <stdint.h>

typedef struct wos_acpi {
    uint64_t rsdp_phys;
    uint64_t sdt_phys;  /* kandidat utama (XSDT bila valid, jika tidak RSDT) */
    uint64_t xsdt_phys; /* 0 bila tidak ada/tidak valid */
    uint64_t rsdt_phys; /* 0 bila tidak ada/tidak valid */
    int use_xsdt;
    int valid;
} wos_acpi_t;

typedef struct wos_spcr {
    int present;
    uint64_t base;
    int mmio; /* 1 = memory-mapped, 0 = port I/O */
    uint32_t baud;
    uint8_t interface_type;
    uint8_t irq;

    /* N8.4.4.1 revisi (R4-R6): metadata GAS dan rentang register. */
    uint64_t reg_len;    /* byte register yang diakses driver (6) */
    uint64_t page_base;  /* base dibulatkan ke bawah per halaman (MMIO) */
    uint64_t page_len;   /* panjang halaman tercakup [base, base+reg_len) */
    uint8_t space_id;    /* GAS address space: 0=memory, 1=system I/O */
    uint8_t access_size; /* GAS access size (1=byte) */
} wos_spcr_t;

/* Memvalidasi signature + checksum RSDP, lalu memilih XSDT/RSDT. */
int acpi_init(wos_acpi_t *a, uint64_t rsdp_phys);

/* Mencari tabel dengan signature tertentu; checksum tabel ikut divalidasi. */
const void *acpi_find(const wos_acpi_t *a, const char sig[4]);

/* Membaca dan memvalidasi SPCR (interface + GAS). out->present = 0 bila
 * tabel tidak ditemukan atau metadata tidak didukung driver. Tidak pernah
 * mengakses register UART. */
void acpi_read_spcr(const wos_acpi_t *a, wos_spcr_t *out);

#endif /* WOS_ACPI_H */
