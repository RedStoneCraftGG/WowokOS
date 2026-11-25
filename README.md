# WowokOS Next — implementasi N1–N4

Implementasi bertahap dari **WOS-N0 rev 0.2**. Baseline N1–N3 dibekukan
pada tag `wos-next-n1-n3-bootok`; N4 menambahkan terminal teks di atas GOP.

Status: **lulus di QEMU + OVMF** (`scripts/ci.sh`), belum diuji pada
perangkat keras fisik.

```
EFI firmware -> BOOTX64.EFI -> KERNEL.ELF (higher-half) -> TerminalWork -> BOOTOK
```

## Struktur

```
include/wos/bootinfo.h     kontrak BootInfo (source of truth, ber-_Static_assert)
include/wos/framebuffer.h  renderer linear, sadar format GOP
include/wos/terminal.h     grid teks, kursor, atribut warna
include/wos/font.h         font bitmap 8x16
include/wos/acpi.h         RSDP/XSDT/RSDT + SPCR
include/wos/serial.h       UART 16550 (port I/O atau MMIO)
include/wos/console.h      multiplexer serial + framebuffer
include/wos/string.h       deklarasi runtime freestanding

kernel/linker.ld           higher-half, AT() untuk p_paddr
kernel/src/entry.S         entry point + stack kernel sendiri
kernel/src/main.c          validasi BootInfo, dump, marker BOOTOK
kernel/src/fb.c            put/fill/scroll, batas + pitch + mask
kernel/src/terminal.c      newline, backspace, tab, scroll, clear, warna
kernel/src/font8x16.c      DIHASILKAN tools/genfont.py — jangan diedit manual
kernel/src/acpi.c          validasi checksum, pencarian tabel, parsing SPCR
kernel/src/serial.c        driver UART, uji loopback
kernel/src/console.c       multiplexer, panic, helper cetak
kernel/src/string.c        memcpy/memset/memmove/memcmp freestanding

loader/efi.h               binding UEFI x64 minimal, ms_abi eksplisit
loader/loader.c            baca ELF, page table, EBS, BootInfo, handoff
loader/trampoline.S        switch CR3 + lompat ke kernel

tests/test_render.c        unit test host: format, pitch, batas, font, scroll
tests/test_acpi.c          unit test host: RSDP/XSDT/RSDT, SPCR
tools/genfont.py           generator font dari Unifont .hex
tools/screenshot.py        screendump lewat QMP

scripts/run-qemu.sh        jalankan interaktif
scripts/ci.sh              build + unit test + 3 boot + assert
scripts/repro.sh           dua clean build, bandingkan artefak dan log
scripts/screenshot.sh      ambil screenshot framebuffer
```

## Build dan uji

```bash
bash build.sh            # kernel, loader, dan unit test host
bash scripts/run-qemu.sh # serial ke terminal
bash scripts/ci.sh       # semua uji, log di build/ci/
bash scripts/repro.sh    # uji reproducibility
bash scripts/screenshot.sh   # build/shot/screen.png
```

Toolchain: `llvm-mingw` (clang 18 + lld) di `../.toolchain`.
Override lewat `WOS_TC`, `WOS_QEMU`, `WOS_OVMF_CODE`, `WOS_OVMF_VARS`.

## Pemetaan keputusan WOS-N0 ke implementasi

| Spec | Implementasi |
|---|---|
| Higher-half `0xFFFFFFFF80000000` | `kernel/linker.ld`, `-mcmodel=kernel` |
| Dimuat via `PT_LOAD` + `p_paddr` | `load_kernel_elf()`, `AllocatePages(AllocateAddress)` |
| Page table milik loader | `build_page_tables()`, dialokasikan sebelum memory map final |
| Urutan EBS lalu aktifkan CR3 | `trampoline.S`: `cli` → `mov cr3` → `jmp` |
| BootInfo magic/version/size/checksum | `include/wos/bootinfo.h`, diverifikasi kernel |
| DescriptorSize asli dipertahankan | field `memmap_src_desc_size` (48) |
| SetWatchdogTimer sebelum EBS | `efi_main` langkah 1 |
| Retry EBS pada EFI_INVALID_PARAMETER | loop di `efi_main` |
| Runtime services tidak dipakai | `SetVirtualAddressMap` tidak pernah dipanggil |
| GOP: jangan asumsi BGRA | `fb_init()` memakai `PixelFormat` + mask dari firmware |
| `PixelBitMask` | shift/bit dihitung dari mask, diuji dengan RGB565 |
| `PixelBltOnly` | `fb_init()` mengembalikan 0, kernel lanjut headless |
| Pitch aktual, bukan width*4 | semua offset memakai `fb->pitch`, diuji dengan pitch berpadding |
| Font bitmap embedded | `font8x16.c` (Unifont), tanpa font firmware |
| Scroll | `fb_scroll_up()` memindahkan baris piksel, bukan menggambar ulang |
| Warna terminal | palet VGA 16 warna dipetakan ke format GOP aktual |
| Serial bukan selalu 0x3F8 | SPCR dibaca; fallback COM1 + uji loopback |
| Serial tanpa GOP | `-vga none` diuji: BOOTOK tetap tercetak |
| `isa-debug-exit` + `BOOTOK` | `scripts/ci.sh` |

## Deviasi dan batasan yang perlu diketahui

1. **Identitas 0–8 GiB** dibangun loader dengan 2 MiB pages; alokasi di atas
   itu ditolak dengan pesan fatal.
2. **Framebuffer dipetakan UC (PCD)**, bukan write-combining. WC butuh PAT.
3. **Grid terminal dibatasi 320×100 sel** (statis, tanpa heap). Framebuffer
   lebih besar dari 2560×1600 akan dipotong di pojok kiri atas.
4. **Page table loader** masih `WOS_MEM_LOADER` sampai kernel mengganti CR3 di N7.
5. **Belum ada initrd**; field `initrd_*` selalu nol.
6. **UART MMIO** mengasumsikan register 8-bit stride 1; varian stride 32-bit
   (umum di ARM) belum didukung.
7. **Checksum RSDP dan tabel ACPI divalidasi**, tetapi isi MADT/FADT belum dipakai.
8. **Terminal bukan desktop**: tidak ada jendela, compositor, atau input.
9. **Verifikasi hanya di QEMU + OVMF**; boot sukses di QEMU tidak membuktikan
   kompatibilitas perangkat keras.

## Lisensi font

`kernel/src/font8x16.c` dihasilkan dari **GNU Unifont 16.0.01**, yang
dilisensikan GPLv2+ dengan *font embedding exception* dan juga tersedia
di bawah OFL 1.1. Atribusi dan teks lisensi: <https://unifoundry.com/unifont/>.
Jika proyek memilih lisensi lain, font dapat diganti dengan menjalankan
ulang `tools/genfont.py` memakai sumber .hex lain.

## Langkah berikutnya (N5)

CPUID, logging berlevel, GDT, IDT, dan exception handler — termasuk
menampilkan dump exception ke TerminalWork, bukan hanya serial.
