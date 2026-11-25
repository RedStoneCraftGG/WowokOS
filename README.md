# WowokOS Next — implementasi N1–N3

Vertical slice pertama dari **WOS-N0 rev 0.2**. Tujuannya membuktikan
kriteria keberhasilan bagian 8 pada dokumen tersebut, bukan membangun
kernel lengkap.

Status: **lulus di QEMU + OVMF** (`scripts/ci.sh`), belum diuji pada
perangkat keras fisik.

```
EFI firmware -> BOOTX64.EFI -> KERNEL.ELF (higher-half) -> BOOTOK
```

## Struktur

```
include/wos/bootinfo.h   kontrak BootInfo (source of truth, ber-_Static_assert)
include/wos/console.h    API console kernel
include/wos/io.h         port I/O + halt
kernel/linker.ld         higher-half, AT() untuk p_paddr
kernel/src/entry.S       entry point + stack kernel sendiri
kernel/src/main.c        validasi BootInfo, dump, marker BOOTOK
kernel/src/console.c     serial COM1 (115200 8N1, uji loopback)
kernel/src/string.c      memcpy/memset/memmove/memcmp freestanding
loader/efi.h             binding UEFI x64 minimal, ms_abi eksplisit
loader/loader.c          baca ELF, page table, EBS, BootInfo, handoff
loader/trampoline.S      switch CR3 + lompat ke kernel
scripts/run-qemu.sh      jalankan interaktif
scripts/ci.sh            build + boot + assert
```

## Build dan uji

```bash
bash build.sh            # -> build/KERNEL.ELF, build/esp/EFI/{BOOT,WOWOK}
bash scripts/run-qemu.sh # serial ke terminal
bash scripts/ci.sh       # build + boot + assert, log di build/ci/serial.log
```

Toolchain yang dipakai: `llvm-mingw` (clang 18 + lld) di `../.toolchain`.
Override lewat `WOS_TC`, `WOS_QEMU`, `WOS_OVMF_CODE`, `WOS_OVMF_VARS`.

## Pemetaan keputusan WOS-N0 ke implementasi

| Spec | Implementasi |
|---|---|
| Higher-half `0xFFFFFFFF80000000` | `kernel/linker.ld`, `-mcmodel=kernel` |
| Dimuat via `PT_LOAD` + `p_paddr` | `load_kernel_elf()`, `AllocatePages(AllocateAddress)` |
| Page table milik loader | `build_page_tables()`, dialokasikan sebelum memory map final |
| Urutan EBS lalu aktifkan CR3 | `trampoline.S`: `cli` → `mov cr3` → `jmp` |
| BootInfo magic/version/size/checksum | `include/wos/bootinfo.h`, diverifikasi kernel |
| DescriptorSize asli dipertahankan | field `memmap_src_desc_size` (48), tidak di-hardcode |
| Entri memory map tidak berurutan | kernel tidak mengasumsikan urutan |
| SetWatchdogTimer sebelum EBS | `efi_main` langkah 1 |
| Retry EBS pada EFI_INVALID_PARAMETER | loop di `efi_main` |
| Runtime services tidak dipakai | `SetVirtualAddressMap` tidak pernah dipanggil |
| GOP: jangan asumsi BGRA, tangani BltOnly | `collect_gop()` + `PixelFormat` disalin apa adanya |
| Bitmap font embedded | belum (N4) |
| Serial bukan selalu 0x3F8 | kernel memakai COM1 + uji loopback; SPCR belum dibaca (N4) |
| ACPI RSDP divalidasi | RSDP ditemukan lewat config table; validasi checksum di N5 |
| SYSCALL/SYSRET | belum (N8) |
| `isa-debug-exit` + `BOOTOK` + OVMF_VARS per run | `scripts/ci.sh` |

## Deviasi dan batasan yang perlu diketahui

1. **Identitas 0..8 GiB** dibangun loader dengan 2 MiB pages. Cukup untuk
   transisi, tetapi belum memetakan seluruh RAM pada mesin >8 GiB.
   Loader akan berhenti dengan pesan jelas bila alokasi jatuh di luar jendela itu.
2. **Framebuffer dipetakan UC (PCD)**, bukan write-combining. WC butuh PAT
   yang belum dikonfigurasi; sesuai spec UC adalah fallback yang sah.
3. **Page table loader tetap ditandai `WOS_MEM_LOADER`.** Kernel harus
   menganggapnya hidup sampai CR3 diganti di N7.
4. **`.bss` dan stack kernel** berada dalam satu `PT_LOAD` dengan `p_filesz = 0`;
   loader sudah menolkan seluruh rentang sebelum menyalin segmen.
5. **Belum ada initrd**, `initrd_*` selalu nol dan flag tidak diset.
6. **Entry kernel memindahkan RSP ke stack milik kernel** segera setelah
   masuk; kontrak handoff tetap dipenuhi pada titik lompatan.
7. **Verifikasi hanya di QEMU + OVMF 11.1 / edk2-stable202605.** Boot sukses
   di QEMU tidak membuktikan kompatibilitas perangkat keras fisik.

## Langkah berikutnya (N4)

GOP TerminalWork + bitmap font 8×16, lalu `console` menjadi multiplexer
serial + framebuffer, dan SPCR dipakai untuk menemukan port serial.
