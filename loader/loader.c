/*
 * WowokOS Next - EFI Loader (N2 + N3)
 *
 * Tanggung jawab (WOS-N0 rev 0.2 bagian 4):
 *  1. Membaca konfigurasi boot (path kernel).
 *  2. Memuat ELF64 kernel dan memvalidasi header/program header.
 *  3. Memuat segmen PT_LOAD ke p_paddr.
 *  4. Mengumpulkan informasi GOP.
 *  5. Mengumpulkan ACPI RSDP.
 *  6. Mengambil UEFI memory map.
 *  7. Menyiapkan BootInfo.
 *  8. ExitBootServices dengan retry sesuai spesifikasi.
 *  9. Menyerahkan kontrol ke kernel.
 */
#include <stdint.h>

#include "efi.h"
#include "wos/bootinfo.h"

#define KERNEL_VMA 0xFFFFFFFF80000000ULL
#define KERNEL_LMA 0x00200000ULL
#define FB_VIRT_BASE 0xFFFFFFFFA0000000ULL
#define IDENTITY_LIMIT (8ULL << 30) /* 0..8 GiB dipetakan identitas oleh loader */

#define PAGE_MASK 0xFFFULL
#define LARGE_PAGE 0x200000ULL

#define PTE_P 0x001ULL
#define PTE_RW 0x002ULL
#define PTE_PS 0x080ULL
#define PTE_PCD 0x010ULL /* cache disable -> UC */

#define PDPT_KERNEL_IDX 510 /* 0xFFFFFFFF80000000 */
/*
 * 0xFFFFFFFFA0000000 berada di PDPT yang sama dengan kernel (510),
 * tepat 512 MiB di atasnya, yaitu PD index 256. Framebuffer dipetakan
 * di page directory kernel, bukan di PDPT terpisah.
 */
#define FB_PD_INDEX 256

#define EFI_POOL_LOADER_DATA EfiLoaderData

/* ---------------------------------------------------------------- */
/* state                                                             */
/* ---------------------------------------------------------------- */
static EFI_SYSTEM_TABLE *gST;
static EFI_BOOT_SERVICES *gBS;
static EFI_HANDLE gImage;

static CHAR16 g_kernel_path[] = L"\\EFI\\WOWOK\\KERNEL.ELF";

/* ---------------------------------------------------------------- */
/* GUID                                                              */
/* ---------------------------------------------------------------- */
static EFI_GUID g_gop_guid = { 0x9042a9de, 0x23dc, 0x4a38,
                               { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static EFI_GUID g_loaded_image_guid = { 0x5b1b31a1, 0x9562, 0x11d2,
                                        { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID g_sfs_guid = { 0x964e5b22, 0x6459, 0x11d2,
                               { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID g_rsdp20_guid = { 0x8868e871, 0xe4f1, 0x11d3,
                                  { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
static EFI_GUID g_rsdp10_guid = { 0xeb9d2d30, 0x2d88, 0x11d3,
                                  { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };

/* ---------------------------------------------------------------- */
/* util                                                              */
/* ---------------------------------------------------------------- */
static void *memset_(void *d, int c, uint64_t n)
{
    uint8_t *p = (uint8_t *)d;
    while (n--)
        *p++ = (uint8_t)c;
    return d;
}

static void *memcpy_(void *d, const void *s, uint64_t n)
{
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    while (n--)
        *dp++ = *sp++;
    return d;
}

static void efi_puts(const char *s)
{
    static CHAR16 buf[128];
    while (*s) {
        UINTN i = 0;
        while (*s && i < 127)
            buf[i++] = (CHAR16)(uint8_t)*s++;
        buf[i] = 0;
        gST->ConOut->OutputString(gST->ConOut, buf);
    }
}

static void efi_put_hex(uint64_t v)
{
    static const char digits[] = "0123456789abcdef";
    char b[19];
    b[0] = '0';
    b[1] = 'x';
    for (int i = 0; i < 16; i++)
        b[2 + i] = digits[(v >> (60 - 4 * i)) & 0xF];
    b[18] = 0;
    efi_puts(b);
}

static void efi_put_dec(uint64_t v)
{
    char b[21];
    int i = 20;
    b[20] = 0;
    if (v == 0) {
        b[19] = '0';
        i = 19;
    } else {
        while (v) {
            b[--i] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    efi_puts(&b[i]);
}

static void kv(const char *k, uint64_t v)
{
    efi_puts("  ");
    efi_puts(k);
    efi_puts(" = ");
    efi_put_dec(v);
    efi_puts("\r\n");
}

static void kh(const char *k, uint64_t v)
{
    efi_puts("  ");
    efi_puts(k);
    efi_puts(" = ");
    efi_put_hex(v);
    efi_puts("\r\n");
}

static __attribute__((noreturn)) void fail(const char *msg)
{
    efi_puts("\r\n[WOS-LOADER] FATAL: ");
    efi_puts(msg);
    efi_puts("\r\n");
    for (;;)
        __asm__ volatile("hlt");
}

static __attribute__((noreturn)) void fail_status(const char *msg, EFI_STATUS st)
{
    efi_puts("\r\n[WOS-LOADER] FATAL: ");
    efi_puts(msg);
    efi_puts(" (status ");
    efi_put_hex(st);
    efi_puts(")\r\n");
    for (;;)
        __asm__ volatile("hlt");
}

/* ---------------------------------------------------------------- */
/* alokasi                                                           */
/* ---------------------------------------------------------------- */
static void *alloc_pool(UINTN size)
{
    void *buf = 0;
    EFI_STATUS st = gBS->AllocatePool(EFI_POOL_LOADER_DATA, size, &buf);
    if (EFI_IS_ERROR(st) || buf == 0)
        fail_status("AllocatePool gagal", st);
    memset_(buf, 0, size);
    return buf;
}

static void *alloc_pages(UINTN pages)
{
    EFI_PHYSICAL_ADDRESS addr = 0;
    EFI_STATUS st = gBS->AllocatePages(AllocateAnyPages, EFI_POOL_LOADER_DATA, pages, &addr);
    if (EFI_IS_ERROR(st) || addr == 0)
        fail_status("AllocatePages gagal", st);
    if (addr + pages * EFI_PAGE_SIZE > IDENTITY_LIMIT)
        fail("alokasi di luar jendela identitas loader");
    memset_((void *)(uintptr_t)addr, 0, pages * EFI_PAGE_SIZE);
    return (void *)(uintptr_t)addr;
}

/* ---------------------------------------------------------------- */
/* page table                                                        */
/* ---------------------------------------------------------------- */
static uint64_t build_page_tables(uint64_t kernel_size, uint64_t fb_phys, uint64_t fb_size,
                                  uint64_t *out_fb_virt)
{
    uint64_t *pml4 = (uint64_t *)alloc_pages(1);
    uint64_t *pdpt_low = (uint64_t *)alloc_pages(1);

    /* Identitas 0..8 GiB dengan 2 MiB pages. Diperlukan agar loader
     * tetap dapat mengeksekusi kode dan mengakses data setelah CR3
     * diganti (WOS-N0 bagian 4 langkah 4). */
    pml4[0] = (uint64_t)(uintptr_t)pdpt_low | PTE_P | PTE_RW;
    for (uint64_t gb = 0; gb < (IDENTITY_LIMIT >> 30); gb++) {
        uint64_t *pd = (uint64_t *)alloc_pages(1);
        pdpt_low[gb] = (uint64_t)(uintptr_t)pd | PTE_P | PTE_RW;
        for (uint64_t j = 0; j < 512; j++)
            pd[j] = (gb << 30) + (j << 21) | PTE_P | PTE_RW | PTE_PS;
    }

    /* Higher-half: 0xFFFFFFFF80000000 -> KERNEL_LMA */
    uint64_t *pdpt_high = (uint64_t *)alloc_pages(1);
    pml4[511] = (uint64_t)(uintptr_t)pdpt_high | PTE_P | PTE_RW;

    uint64_t *pd_kernel = (uint64_t *)alloc_pages(1);
    pdpt_high[PDPT_KERNEL_IDX] = (uint64_t)(uintptr_t)pd_kernel | PTE_P | PTE_RW;

    uint64_t kpages = (kernel_size + LARGE_PAGE - 1) / LARGE_PAGE;
    if (kpages == 0)
        kpages = 1;
    if (kpages > FB_PD_INDEX)
        fail("image kernel melebihi 512 MiB jendela higher-half");
    for (uint64_t i = 0; i < kpages; i++)
        pd_kernel[i] = (KERNEL_LMA + i * LARGE_PAGE) | PTE_P | PTE_RW | PTE_PS;

    /* Framebuffer: UC (PCD), dialias ke FB_VIRT_BASE dengan offset
     * yang sama seperti alamat fisiknya. */
    *out_fb_virt = 0;
    if (fb_phys != 0 && fb_size != 0) {
        uint64_t off = fb_phys & (LARGE_PAGE - 1);
        uint64_t base = fb_phys - off;
        uint64_t span = fb_size + off;
        uint64_t npages = (span + LARGE_PAGE - 1) / LARGE_PAGE;
        if (FB_PD_INDEX + npages > 512)
            fail("framebuffer melebihi jendela pemetaan 512 MiB");
        for (uint64_t i = 0; i < npages; i++)
            pd_kernel[FB_PD_INDEX + i] =
                (base + i * LARGE_PAGE) | PTE_P | PTE_RW | PTE_PS | PTE_PCD;
        *out_fb_virt = FB_VIRT_BASE + off;
    }

    return (uint64_t)(uintptr_t)pml4;
}

/* ---------------------------------------------------------------- */
/* ELF64                                                             */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} Elf64_Phdr;

#define PT_LOAD 1u
#define EM_X86_64 62u
#define ET_EXEC 2u

typedef struct {
    uint64_t phys_base;
    uint64_t size;
    uint64_t entry;
    uint64_t virt_base;
} loaded_image_t;

static loaded_image_t load_kernel_elf(const uint8_t *file, uint64_t file_size)
{
    loaded_image_t img;
    memset_(&img, 0, sizeof(img));

    if (file_size < sizeof(Elf64_Ehdr))
        fail("file kernel terlalu kecil");
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)file;
    if (eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' || eh->e_ident[2] != 'L' ||
        eh->e_ident[3] != 'F')
        fail("magic ELF tidak valid");
    if (eh->e_ident[4] != 2)
        fail("kernel bukan ELF64");
    if (eh->e_ident[5] != 1)
        fail("kernel bukan little-endian");
    if (eh->e_type != ET_EXEC)
        fail("kernel bukan ET_EXEC");
    if (eh->e_machine != EM_X86_64)
        fail("kernel bukan x86_64");
    if (eh->e_phentsize != sizeof(Elf64_Phdr) || eh->e_phnum == 0)
        fail("program header tidak valid");
    if (eh->e_phoff + (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > file_size)
        fail("program header di luar batas file");

    const Elf64_Phdr *ph = (const Elf64_Phdr *)(file + eh->e_phoff);

    uint64_t lo = ~0ULL, hi = 0;
    uint64_t vlo = ~0ULL;
    int loads = 0;
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        if (ph[i].p_memsz < ph[i].p_filesz)
            fail("p_memsz < p_filesz");
        if (ph[i].p_offset + ph[i].p_filesz > file_size)
            fail("segmen melewati akhir file");
        if (ph[i].p_paddr == 0)
            fail("segmen PT_LOAD tanpa p_paddr");
        if (ph[i].p_paddr + ph[i].p_memsz > IDENTITY_LIMIT)
            fail("segmen di luar jendela identitas loader");
        if (ph[i].p_vaddr < KERNEL_VMA)
            fail("segmen tidak berada di higher-half");
        if (ph[i].p_paddr < lo)
            lo = ph[i].p_paddr;
        if (ph[i].p_paddr + ph[i].p_memsz > hi)
            hi = ph[i].p_paddr + ph[i].p_memsz;
        if (ph[i].p_vaddr < vlo)
            vlo = ph[i].p_vaddr;
        loads++;
    }
    if (loads == 0)
        fail("tidak ada segmen PT_LOAD");

    uint64_t base = lo & ~PAGE_MASK;
    uint64_t end = (hi + PAGE_MASK) & ~PAGE_MASK;
    uint64_t pages = (end - base) / EFI_PAGE_SIZE;

    EFI_PHYSICAL_ADDRESS addr = base;
    EFI_STATUS st = gBS->AllocatePages(AllocateAddress, EFI_POOL_LOADER_DATA, pages, &addr);
    if (EFI_IS_ERROR(st))
        fail_status("gagal reserve alamat fisik kernel", st);
    if (addr != base)
        fail("firmware menggeser alamat fisik kernel");

    memset_((void *)(uintptr_t)base, 0, end - base);

    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        memcpy_((void *)(uintptr_t)ph[i].p_paddr, file + ph[i].p_offset, ph[i].p_filesz);
    }

    img.phys_base = base;
    img.size = end - base;
    img.entry = eh->e_entry;
    img.virt_base = vlo & ~PAGE_MASK;
    return img;
}

/* ---------------------------------------------------------------- */
/* filesystem                                                        */
/* ---------------------------------------------------------------- */
static void *read_file(const CHAR16 *path, uint64_t *out_size)
{
    EFI_LOADED_IMAGE_PROTOCOL *li = 0;
    EFI_STATUS st = gBS->HandleProtocol(gImage, &g_loaded_image_guid, (void **)&li);
    if (EFI_IS_ERROR(st))
        fail_status("LoadedImage protocol tidak tersedia", st);

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = 0;
    st = gBS->HandleProtocol(li->DeviceHandle, &g_sfs_guid, (void **)&fs);
    if (EFI_IS_ERROR(st))
        fail_status("SimpleFileSystem tidak tersedia pada device loader", st);

    EFI_FILE_PROTOCOL *root = 0;
    st = fs->OpenVolume(fs, &root);
    if (EFI_IS_ERROR(st))
        fail_status("OpenVolume gagal", st);

    EFI_FILE_PROTOCOL *fh = 0;
    st = root->Open(root, &fh, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (EFI_IS_ERROR(st))
        fail_status("kernel tidak ditemukan di \\EFI\\WOWOK\\KERNEL.ELF", st);

    uint64_t size = 0;
    fh->SetPosition(fh, 0xFFFFFFFFFFFFFFFFULL);
    fh->GetPosition(fh, &size);
    fh->SetPosition(fh, 0);
    if (size == 0)
        fail("file kernel kosong");

    void *buf = alloc_pool(size);
    UINTN got = size;
    st = fh->Read(fh, &got, buf);
    if (EFI_IS_ERROR(st) || got != size)
        fail_status("pembacaan file kernel gagal", st);
    fh->Close(fh);

    *out_size = size;
    return buf;
}

/* ---------------------------------------------------------------- */
/* GOP                                                               */
/* ---------------------------------------------------------------- */
static wos_framebuffer_t g_fb;

static void collect_gop(void)
{
    memset_(&g_fb, 0, sizeof(g_fb));

    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    EFI_STATUS st = gBS->LocateProtocol(&g_gop_guid, 0, (void **)&gop);
    if (EFI_IS_ERROR(st) || gop == 0 || gop->Mode == 0 || gop->Mode->Info == 0) {
        efi_puts("  [warn] GOP tidak tersedia, boot headless\r\n");
        return;
    }

    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = gop->Mode->Info;
    g_fb.phys_base = gop->Mode->FrameBufferBase;
    g_fb.size = gop->Mode->FrameBufferSize;
    g_fb.width = info->HorizontalResolution;
    g_fb.height = info->VerticalResolution;
    g_fb.pixel_format = info->PixelFormat;
    g_fb.red_mask = info->RedMask;
    g_fb.green_mask = info->GreenMask;
    g_fb.blue_mask = info->BlueMask;
    g_fb.reserved_mask = info->ReservedMask;
    g_fb.pitch = info->PixelsPerScanLine * 4u;

    if (info->PixelFormat == 3 /* PixelBltOnly */) {
        efi_puts("  [warn] GOP PixelBltOnly, framebuffer tidak dapat dipakai\r\n");
        memset_(&g_fb, 0, sizeof(g_fb));
    }
}

/* ---------------------------------------------------------------- */
/* ACPI RSDP                                                         */
/* ---------------------------------------------------------------- */
static uint64_t find_rsdp(void)
{
    for (UINTN i = 0; i < gST->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *ct = &gST->ConfigurationTable[i];
        const uint8_t *g = (const uint8_t *)&ct->VendorGuid;
        const uint8_t *a = (const uint8_t *)&g_rsdp20_guid;
        int eq = 1;
        for (int k = 0; k < 16; k++)
            if (g[k] != a[k])
                eq = 0;
        if (eq)
            return (uint64_t)(uintptr_t)ct->VendorTable;
    }
    /* fallback ACPI 1.0 */
    for (UINTN i = 0; i < gST->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *ct = &gST->ConfigurationTable[i];
        const uint8_t *g = (const uint8_t *)&ct->VendorGuid;
        const uint8_t *a = (const uint8_t *)&g_rsdp10_guid;
        int eq = 1;
        for (int k = 0; k < 16; k++)
            if (g[k] != a[k])
                eq = 0;
        if (eq)
            return (uint64_t)(uintptr_t)ct->VendorTable;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* trampoline                                                        */
/* ---------------------------------------------------------------- */
void wos_jump_to_kernel(uint64_t entry, uint64_t cr3, uint64_t bootinfo, uint64_t rsp)
    __attribute__((noreturn));

/* ---------------------------------------------------------------- */
/* memory map                                                        */
/* ---------------------------------------------------------------- */
static uint32_t map_efi_type(uint32_t t)
{
    switch (t) {
    case EfiLoaderCode:
    case EfiLoaderData:
        return WOS_MEM_LOADER;
    case EfiBootServicesCode:
    case EfiBootServicesData:
        return WOS_MEM_RESERVED;
    case EfiRuntimeServicesCode:
    case EfiRuntimeServicesData:
        return WOS_MEM_RESERVED;
    case EfiConventionalMemory:
        return WOS_MEM_USABLE;
    case EfiUnusableMemory:
        return WOS_MEM_BAD;
    case EfiACPIReclaimMemory:
        return WOS_MEM_ACPI_RECLAIM;
    case EfiACPIMemoryNVS:
        return WOS_MEM_ACPI_NVS;
    case EfiMemoryMappedIO:
    case EfiMemoryMappedIOPortSpace:
        return WOS_MEM_RESERVED;
    case EfiPersistentMemory:
        return WOS_MEM_RESERVED;
    default:
        return WOS_MEM_OTHER;
    }
}

/* Menandai ulang entri memory map yang seluruhnya tercakup dalam
 * sebuah rentang. Region dari AllocatePages selalu page-exact sehingga
 * pencocokan penuh ini cukup; entri yang hanya terpotong sebagian
 * dibiarkan apa adanya. */
static void retype_range(wos_memdesc_t *m, uint64_t n, uint64_t base, uint64_t len,
                         uint32_t type)
{
    if (len == 0)
        return;
    uint64_t end = base + len;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t s = m[i].base;
        uint64_t e = s + m[i].length;
        if (m[i].length == 0 || e <= base || s >= end)
            continue;
        if (s >= base && e <= end)
            m[i].type = type;
    }
}

/* ---------------------------------------------------------------- */
/* entry                                                             */
/* ---------------------------------------------------------------- */
EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    gImage = image;
    gST = st;
    gBS = st->BootServices;

    efi_puts("\r\n");
    efi_puts("=================================================\r\n");
    efi_puts("  WowokOS Next EFI Loader  (N2/N3)\r\n");
    efi_puts("  protocol ");
    efi_put_dec(WOS_PROTOCOL_VERSION);
    efi_puts("\r\n");
    efi_puts("=================================================\r\n");

    /* 1. watchdog firmware: wajib sebelum EBS (WOS-N0 bagian 6). */
    gBS->SetWatchdogTimer(0, 0, 0, 0);

    /* 2. GOP */
    collect_gop();
    if (g_fb.phys_base)
        efi_puts("  [ok] GOP framebuffer tersedia\r\n");
    else
        efi_puts("  [--] tanpa framebuffer linear\r\n");

    /* 3. ACPI */
    uint64_t rsdp = find_rsdp();
    if (rsdp)
        efi_puts("  [ok] ACPI RSDP ditemukan\r\n");
    else
        efi_puts("  [warn] ACPI RSDP tidak ditemukan\r\n");

    /* 4. baca + validasi + muat kernel */
    uint64_t file_size = 0;
    void *file = read_file(g_kernel_path, &file_size);
    efi_puts("  [ok] KERNEL.ELF dibaca, ");
    efi_put_dec(file_size);
    efi_puts(" byte\r\n");

    loaded_image_t img = load_kernel_elf((const uint8_t *)file, file_size);
    efi_puts("  [ok] ELF64 tervalidasi dan dimuat\r\n");
    kh("kernel_phys", img.phys_base);
    kh("kernel_entry", img.entry);
    kv("kernel_size", img.size);

    /* 5. page table milik loader, dialokasikan sebelum memory map final */
    uint64_t fb_virt = 0;
    uint64_t cr3 = build_page_tables(img.size, g_fb.phys_base, g_fb.size, &fb_virt);
    g_fb.virt_base = fb_virt;
    kh("page_table_root", cr3);
    if (fb_virt)
        kh("fb_virt", fb_virt);
    efi_puts("  [ok] page table loader siap\r\n");

    /* 6. BootInfo + stack handoff, juga sebelum memory map final.
     * BootInfo dialokasikan page-aligned agar alignment eksplisit
     * pada struct (16 byte) benar-benar terpenuhi. */
    wos_bootinfo_t *bi =
        (wos_bootinfo_t *)alloc_pages(EFI_SIZE_TO_PAGES(sizeof(wos_bootinfo_t)));

    const uint64_t stack_pages = 16; /* 64 KiB */
    void *stack = alloc_pages(stack_pages);

    /* 7. memory map */
    UINTN map_size = 0, map_key = 0, desc_size = 0;
    uint32_t desc_ver = 0;
    gBS->GetMemoryMap(&map_size, 0, &map_key, &desc_size, &desc_ver);
    map_size += 4096 + 64 * 48;

    void *raw_map = alloc_pool(map_size);

    UINTN cap = (map_size / (desc_size ? desc_size : 48)) + 64;
    wos_memdesc_t *conv =
        (wos_memdesc_t *)alloc_pages(EFI_SIZE_TO_PAGES(cap * sizeof(wos_memdesc_t)));

    uint64_t count = 0;
    int truncated = 0;

    for (;;) {
        UINTN sz = map_size;
        EFI_STATUS st2 = gBS->GetMemoryMap(&sz, (EFI_MEMORY_DESCRIPTOR *)raw_map, &map_key,
                                           &desc_size, &desc_ver);
        if (st2 == EFI_BUFFER_TOO_SMALL)
            fail("buffer memory map kurang (seharusnya tidak terjadi)");
        if (EFI_IS_ERROR(st2))
            fail_status("GetMemoryMap gagal", st2);

        count = sz / desc_size;
        if (count > cap) {
            count = cap;
            truncated = 1;
        }

        for (uint64_t i = 0; i < count; i++) {
            EFI_MEMORY_DESCRIPTOR *d =
                (EFI_MEMORY_DESCRIPTOR *)((uint8_t *)raw_map + i * desc_size);
            conv[i].base = d->PhysicalStart;
            conv[i].length = d->NumberOfPages * EFI_PAGE_SIZE;
            conv[i].type = map_efi_type(d->Type);
            conv[i].attributes = (uint32_t)d->Attribute;
        }

        /* Perbaiki klasifikasi: firmware menandai semuanya sebagai
         * EfiLoaderData / MMIO. Kernel butuh tipe yang benar. */
        retype_range(conv, count, img.phys_base, img.size, WOS_MEM_KERNEL);
        if (g_fb.phys_base && g_fb.size)
            retype_range(conv, count, g_fb.phys_base, g_fb.size, WOS_MEM_FRAMEBUFFER);
        retype_range(conv, count, (uint64_t)(uintptr_t)bi, EFI_PAGE_SIZE, WOS_MEM_BOOTINFO);
        retype_range(conv, count, (uint64_t)(uintptr_t)conv,
                     EFI_SIZE_TO_PAGES(cap * sizeof(wos_memdesc_t)) * EFI_PAGE_SIZE,
                     WOS_MEM_BOOTINFO);

        EFI_STATUS st3 = gBS->ExitBootServices(gImage, map_key);
        if (!EFI_IS_ERROR(st3))
            break;
        if (st3 != EFI_INVALID_PARAMETER)
            fail_status("ExitBootServices gagal", st3);
        /* MapKey berubah: ulangi dengan key baru (WOS-N0 bagian 6). */
    }

    /* 8. isi BootInfo. Tidak ada alokasi lagi setelah titik ini. */
    memset_(bi, 0, sizeof(*bi));
    bi->magic = WOS_BOOTINFO_MAGIC;
    bi->version = WOS_BOOTINFO_VERSION;
    bi->size = (uint32_t)sizeof(wos_bootinfo_t);
    bi->flags = 0;
    if (g_fb.phys_base && g_fb.virt_base)
        bi->flags |= WOS_BI_FLAG_FRAMEBUFFER;
    if (rsdp)
        bi->flags |= WOS_BI_FLAG_ACPI;
    if (truncated)
        bi->flags |= WOS_BI_FLAG_MEMMAP_TRUNCATED;

    bi->memmap_ptr = (uint64_t)(uintptr_t)conv;
    bi->memmap_count = count;
    bi->memmap_desc_size = WOS_MEMDESC_SIZE;
    bi->memmap_src_desc_size = (uint32_t)desc_size;
    bi->memmap_src_desc_version = desc_ver;

    bi->fb = g_fb;
    bi->rsdp_phys = rsdp;

    bi->kernel_phys_base = img.phys_base;
    bi->kernel_virt_base = img.virt_base;
    bi->kernel_size = img.size;
    bi->kernel_entry = img.entry;

    bi->initrd_phys = 0;
    bi->initrd_size = 0;
    bi->initrd_version = 0;

    static const char lname[] = "wos-efi-loader";
    for (int i = 0; i < 32 && lname[i]; i++)
        bi->loader_name[i] = lname[i];
    bi->loader_version = 0x00010000;
    bi->protocol_version = WOS_PROTOCOL_VERSION;

    bi->stack_phys = (uint64_t)(uintptr_t)stack;
    bi->stack_size = stack_pages * EFI_PAGE_SIZE;
    bi->page_table_root = cr3;

    bi->checksum = 0;
    bi->checksum = wos_bootinfo_checksum(bi);

#ifdef WOS_FAULT_BOOTINFO
    /* Fault injection untuk uji negatif CI: membuktikan kernel benar-benar
     * memvalidasi BootInfo dan tidak mencetak BOOTOK saat kontrak dilanggar.
     * Tidak aktif pada build normal. */
    bi->magic = 0;
#endif

    /* 9. serahkan kontrol. RSP 16-byte aligned, IF=0, CR3 = page table loader. */
    uint64_t rsp = (bi->stack_phys + bi->stack_size - 64) & ~0xFULL;

    wos_jump_to_kernel(img.entry, cr3, (uint64_t)(uintptr_t)bi, rsp);
}
