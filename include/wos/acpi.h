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
} wos_spcr_t;

/* Memvalidasi signature + checksum RSDP, lalu memilih XSDT/RSDT. */
int acpi_init(wos_acpi_t *a, uint64_t rsdp_phys);

/* Mencari tabel dengan signature tertentu; checksum tabel ikut divalidasi. */
const void *acpi_find(const wos_acpi_t *a, const char sig[4]);

/* Membaca SPCR bila ada. out->present = 0 bila tabel tidak ditemukan. */
void acpi_read_spcr(const wos_acpi_t *a, wos_spcr_t *out);

#endif /* WOS_ACPI_H */
