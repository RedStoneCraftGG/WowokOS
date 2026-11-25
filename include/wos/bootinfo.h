/*
 * WowokOS Next - BootInfo ABI
 * Dokumen referensi: WOS-N0 rev 0.2, bagian 5 (BootInfo ABI)
 *
 * Header ini adalah SOURCE OF TRUTH untuk layout BootInfo.
 * Dokumen WOS-N0 hanya menetapkan semantik; offset/ukuran diverifikasi
 * lewat _Static_assert di bawah.
 *
 * Aturan:
 *  - magic wajib cocok.
 *  - major version yang tidak dikenal ditolak oleh kernel.
 *  - `size` diperiksa sebelum membaca field apa pun di luar header awal.
 *  - checksum dihitung dengan field `checksum` dalam keadaan nol.
 *  - semua pointer di dalam struct adalah alamat VIRTUAL yang valid
 *    pada saat handoff. Alamat fisik diberi akhiran `_phys`.
 */
#ifndef WOS_BOOTINFO_H
#define WOS_BOOTINFO_H

#include <stdint.h>
#include <stddef.h>

#define WOS_BOOTINFO_MAGIC 0x574F5342494E4631ULL /* "WOSBINF1" */

#define WOS_BOOTINFO_VERSION_MAJOR 1u
#define WOS_BOOTINFO_VERSION_MINOR 0u
#define WOS_BOOTINFO_VERSION \
    ((WOS_BOOTINFO_VERSION_MAJOR << 16) | WOS_BOOTINFO_VERSION_MINOR)

#define WOS_PROTOCOL_VERSION 1u

/* flags BootInfo */
#define WOS_BI_FLAG_FRAMEBUFFER (1u << 0)
#define WOS_BI_FLAG_SERIAL      (1u << 1)
#define WOS_BI_FLAG_ACPI        (1u << 2)
#define WOS_BI_FLAG_INITRD      (1u << 3)
#define WOS_BI_FLAG_MEMMAP_TRUNCATED (1u << 4)

/* Tipe entri memory map. Sengaja TIDAK memakai nilai EFI_* agar kernel
 * tidak bergantung pada tipe internal UEFI. Loader melakukan translasi. */
#define WOS_MEM_USABLE        1u /* RAM yang boleh dipakai allocator */
#define WOS_MEM_RESERVED      2u /* dipakai firmware / tidak boleh disentuh */
#define WOS_MEM_ACPI_RECLAIM  3u /* bisa di-reclaim setelah parsing ACPI */
#define WOS_MEM_ACPI_NVS      4u /* NVS, jangan dipakai untuk data biasa */
#define WOS_MEM_BAD           5u /* rusak / tidak dapat dipakai */
#define WOS_MEM_LOADER        6u /* kode/data/stack loader, bisa dibebaskan */
#define WOS_MEM_KERNEL        7u /* image kernel (ELF PT_LOAD) */
#define WOS_MEM_BOOTINFO      8u /* BootInfo + memory map + page table awal */
#define WOS_MEM_FRAMEBUFFER   9u /* MMIO GOP framebuffer */
#define WOS_MEM_OTHER         10u

typedef struct wos_memdesc {
    uint64_t base;       /* alamat fisik */
    uint64_t length;     /* byte */
    uint32_t type;       /* WOS_MEM_* */
    uint32_t attributes; /* atribut asal firmware, 0 jika tidak diketahui */
} wos_memdesc_t;

#define WOS_MEMDESC_SIZE 24u

/* Format piksel, disalin dari EFI_GRAPHICS_OUTPUT_PIXEL_FORMAT. */
#define WOS_PIXEL_RGB_RESERVED_8BIT 0u
#define WOS_PIXEL_BGR_RESERVED_8BIT 1u
#define WOS_PIXEL_BIT_MASK          2u
#define WOS_PIXEL_BLT_ONLY          3u

typedef struct wos_framebuffer {
    uint64_t phys_base;   /* alamat fisik framebuffer */
    uint64_t virt_base;   /* alamat virtual yang dipetakan loader, 0 = tidak dipetakan */
    uint64_t size;        /* ukuran region yang dipetakan, byte */
    uint32_t width;
    uint32_t height;
    uint32_t pitch;       /* byte per baris */
    uint32_t pixel_format;/* WOS_PIXEL_* */
    uint32_t red_mask;
    uint32_t green_mask;
    uint32_t blue_mask;
    uint32_t reserved_mask;
} wos_framebuffer_t;

typedef struct wos_bootinfo {
    /* --- header wajib (urutan tetap, jangan diubah) --- */
    uint64_t magic;    /* 0x00 */
    uint32_t version;  /* 0x08 major<<16 | minor */
    uint32_t size;     /* 0x0C sizeof(wos_bootinfo_t) menurut loader */
    uint32_t checksum; /* 0x10 dihitung dengan field ini = 0 */
    uint32_t flags;    /* 0x14 WOS_BI_FLAG_* */

    /* --- memory map --- */
    uint64_t memmap_ptr;        /* pointer virtual ke wos_memdesc_t[] */
    uint64_t memmap_count;      /* jumlah entri */
    uint32_t memmap_desc_size;  /* sizeof(wos_memdesc_t) */
    uint32_t memmap_src_desc_size;    /* DescriptorSize asli dari UEFI */
    uint32_t memmap_src_desc_version; /* DescriptorVersion asli dari UEFI */
    uint32_t memmap_reserved;

    /* --- framebuffer --- */
    wos_framebuffer_t fb;

    /* --- ACPI --- */
    uint64_t rsdp_phys; /* 0 jika tidak ditemukan */

    /* --- kernel image --- */
    uint64_t kernel_phys_base;
    uint64_t kernel_virt_base;
    uint64_t kernel_size;
    uint64_t kernel_entry;

    /* --- initrd --- */
    uint64_t initrd_phys;
    uint64_t initrd_size;
    uint32_t initrd_version;
    uint32_t initrd_reserved;

    /* --- loader / protokol --- */
    char     loader_name[32];
    uint32_t loader_version;
    uint32_t protocol_version;

    /* --- handoff --- */
    uint64_t stack_phys;      /* dasar stack handoff yang diberikan loader */
    uint64_t stack_size;
    uint64_t page_table_root; /* nilai CR3 yang aktif saat handoff */
    uint64_t handoff_reserved;
} __attribute__((aligned(16))) wos_bootinfo_t;

_Static_assert(sizeof(wos_memdesc_t) == WOS_MEMDESC_SIZE, "wos_memdesc_t harus 24 byte");
_Static_assert(offsetof(wos_bootinfo_t, magic) == 0x00, "layout magic");
_Static_assert(offsetof(wos_bootinfo_t, version) == 0x08, "layout version");
_Static_assert(offsetof(wos_bootinfo_t, size) == 0x0C, "layout size");
_Static_assert(offsetof(wos_bootinfo_t, checksum) == 0x10, "layout checksum");
_Static_assert(offsetof(wos_bootinfo_t, flags) == 0x14, "layout flags");
_Static_assert(offsetof(wos_bootinfo_t, memmap_ptr) == 0x18, "layout memmap_ptr");

static inline uint32_t wos_bootinfo_checksum(const wos_bootinfo_t *bi)
{
    const uint32_t *p = (const uint32_t *)bi;
    uint32_t n = bi->size / 4u;
    uint32_t sum = 0;
    uint32_t saved = bi->checksum;
    ((wos_bootinfo_t *)bi)->checksum = 0;
    for (uint32_t i = 0; i < n; i++)
        sum += p[i];
    ((wos_bootinfo_t *)bi)->checksum = saved;
    return sum;
}

#endif /* WOS_BOOTINFO_H */
