#ifndef WOS_MADT_H
#define WOS_MADT_H

#include <stdint.h>

/*
 * Parser MADT / ACPI APIC table (N7.5a).
 *
 * Murni: hanya membaca buffer yang diberikan, sehingga dapat diuji di host
 * (tests/test_acpi.c). Semua panjang sub-entri divalidasi sebelum dipakai,
 * dan entri tak dikenal dilewati berdasarkan panjangnya, bukan diasumsikan.
 */

#define WOS_MADT_MAX_LAPIC 8
#define WOS_MADT_MAX_IOAPIC 4
#define WOS_MADT_MAX_ISO 16

#define WOS_MADT_TYPE_LAPIC 0
#define WOS_MADT_TYPE_IOAPIC 1
#define WOS_MADT_TYPE_ISO 2
#define WOS_MADT_TYPE_LAPIC_OVERRIDE 5

/* Nilai mengikuti bit MADT; 0 berarti "ikut default bus". */
#define WOS_MADT_POLARITY_DEFAULT 0
#define WOS_MADT_POLARITY_HIGH 1
#define WOS_MADT_POLARITY_LOW 3

#define WOS_MADT_TRIGGER_DEFAULT 0
#define WOS_MADT_TRIGGER_EDGE 1
#define WOS_MADT_TRIGGER_LEVEL 3

typedef struct {
    uint8_t processor_id;
    uint8_t apic_id;
    uint32_t flags;
} madt_lapic_t;

typedef struct {
    uint8_t id;
    uint32_t address;
    uint32_t gsi_base;
} madt_ioapic_t;

typedef struct {
    uint8_t bus;
    uint8_t source; /* IRQ sumber (ISA) */
    uint32_t gsi;
    uint16_t flags;
    int polarity;
    int trigger;
} madt_iso_t;

typedef struct {
    uint32_t local_apic_address;
    uint32_t flags;
    int lapic_count;
    madt_lapic_t lapic[WOS_MADT_MAX_LAPIC];
    int ioapic_count;
    madt_ioapic_t ioapic[WOS_MADT_MAX_IOAPIC];
    int iso_count;
    madt_iso_t iso[WOS_MADT_MAX_ISO];
    uint32_t unknown_entries;
    int address_overridden;
} madt_info_t;

/* 1 bila tabel valid dan selesai diparse. 0 bila signature/panjang/checksum
 * salah atau ada sub-entri dengan panjang tidak masuk akal. */
int madt_parse(madt_info_t *out, const void *table, uint32_t length);

const char *madt_polarity_name(int polarity);
const char *madt_trigger_name(int trigger);

#endif /* WOS_MADT_H */
