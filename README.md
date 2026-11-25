# WowokOS Next — implementasi N1–N5

Implementasi bertahap dari **WOS-N0 rev 0.2**.

| Baseline | Tag |
|---|---|
| N1–N3 (boot sampai `BOOTOK` di higher-half) | `wos-next-n1-n3-bootok` |
| N1–N4 (TerminalWork, font, SPCR) | `wos-next-n1-n4-baseline` |

Status: **lulus di QEMU + OVMF** (`scripts/ci.sh`), belum diuji pada
perangkat keras fisik.

```
EFI firmware -> BOOTX64.EFI -> KERNEL.ELF (higher-half)
             -> TerminalWork -> CPUID/GDT/TSS/IDT -> BOOTOK
```

## Struktur

**Kontrak dan header** (`include/wos/`)

```
bootinfo.h     kontrak BootInfo (source of truth, ber-_Static_assert)
framebuffer.h  renderer linear, sadar format GOP
terminal.h     grid teks, kursor, atribut warna
font.h         font bitmap 8x16
acpi.h         RSDP/XSDT/RSDT + SPCR
serial.h       UART 16550 (port I/O atau MMIO)
console.h      multiplexer serial + framebuffer
cpu.h          CPUID, daftar fitur, baca CR/MSR
gdt.h          GDT 64-bit + TSS
idt.h          IDT + dispatch exception
exception.h    frame register + formatter dump
log.h          level DEBUG/INFO/WARN/ERROR
panic.h        panic framework + gerbang BOOTOK
string.h       deklarasi runtime freestanding
```

**Kernel** (`kernel/src/`)

```
entry.S      entry point + stack kernel sendiri
isr.S        32 stub exception + isr_common
main.c       validasi BootInfo, inisialisasi, dump, fault injection
fb.c         put/fill/scroll, batas + pitch + mask
terminal.c   newline, backspace, tab, scroll, clear, warna
font8x16.c   DIHASILKAN tools/genfont.py — jangan diedit manual
acpi.c       validasi checksum, pencarian tabel, parsing SPCR
serial.c     driver UART, uji loopback
console.c    multiplexer, helper cetak
cpu.c        CPUID, deteksi fitur, laporan aktif/belum aktif
gdt.c        GDT 5 entri + TSS, lgdt/ltr
idt.c        IDT 256 entri, dispatch, penjaga fault bersarang
exception.c  formatter dump (murni, dapat diuji host)
log.c        logging berlevel
panic.c      panic + gerbang milestone boot
string.c     memcpy/memset/memmove/memcmp freestanding
```

**Loader** (`loader/`): `efi.h`, `loader.c`, `trampoline.S`
**Uji** (`tests/`): `test_render.c`, `test_acpi.c`, `test_exception.c`
**Alat** (`tools/`): `genfont.py`, `screenshot.py`
**Skrip** (`scripts/`): `run-qemu.sh`, `ci.sh`, `repro.sh`, `screenshot.sh`

## Build dan uji

```bash
bash build.sh                  # kernel, loader, dan unit test host
bash scripts/run-qemu.sh       # serial ke terminal
bash scripts/ci.sh             # semua uji, log di build/ci/
bash scripts/repro.sh          # uji reproducibility
bash scripts/screenshot.sh     # build/shot/screen.png
```

Fault injection (dipakai CI):

```bash
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_UD bash build.sh   # #UD
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_GP bash build.sh   # #GP
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_PF bash build.sh   # #PF
WOS_SHOT_CFLAGS=-DWOS_FAULT_PF WOS_SHOT_MARKER="==== EXCEPTION ====" bash scripts/screenshot.sh
```

Toolchain: `llvm-mingw` (clang 18 + lld) di `../.toolchain`.

## Pemetaan keputusan WOS-N0 ke implementasi

| Spec | Implementasi |
|---|---|
| Higher-half `0xFFFFFFFF80000000` | `kernel/linker.ld`, `-mcmodel=kernel` |
| Dimuat via `PT_LOAD` + `p_paddr` | `load_kernel_elf()`, `AllocatePages(AllocateAddress)` |
| Page table milik loader | `build_page_tables()`, sebelum memory map final |
| Urutan EBS lalu aktifkan CR3 | `trampoline.S`: `cli` → `mov cr3` → `jmp` |
| BootInfo magic/version/size/checksum | `include/wos/bootinfo.h`, diverifikasi kernel |
| DescriptorSize asli dipertahankan | `memmap_src_desc_size` (48) |
| SetWatchdogTimer sebelum EBS | `efi_main` langkah 1 |
| Retry EBS pada EFI_INVALID_PARAMETER | loop di `efi_main` |
| Runtime services tidak dipakai | `SetVirtualAddressMap` tidak pernah dipanggil |
| GOP: jangan asumsi BGRA | `fb_init()` memakai `PixelFormat` + mask |
| `PixelBitMask` / `PixelBltOnly` | shift dari mask; BltOnly → headless |
| Pitch aktual | semua offset memakai `fb->pitch` |
| Font bitmap embedded | `font8x16.c` (Unifont) |
| Scroll | `fb_scroll_up()` memindahkan baris piksel |
| Warna terminal | palet VGA 16 warna → format GOP aktual |
| Serial bukan selalu 0x3F8 | SPCR + fallback COM1 + uji loopback |
| Serial tanpa GOP | diuji dengan `-vga none` |
| CPUID + feature detection | `cpu.c`, laporan terdeteksi/aktif/belum aktif |
| GDT 64-bit + TSS | `gdt.c`, 5 entri, TSS 104 byte, `ltr` |
| IDT 64-bit | `idt.c`, 256 entri, interrupt gate DPL0 |
| Exception handler | `isr.S` + `exception.c`, dump register + RIP |
| `#PF` mencetak CR2 | baris `cr2` + decode bit error |
| Panic tanpa heap | `panic.c` hanya memakai console |
| Panic tidak mencetak BOOTOK | `boot_can_announce()` + panic berhenti permanen |
| Interrupt global belum aktif | tidak ada `sti` di seluruh kernel |
| `isa-debug-exit` + `BOOTOK` | `scripts/ci.sh` |

## N5: apa yang diaktifkan dan apa yang tidak

N5 **mendeteksi** fitur CPU, tetapi sengaja **tidak** mengaktifkan fitur yang
mengubah semantik memori. Kernel mencetak tiga daftar dari keadaan nyata
(CR0/CR4/EFER/MSR), bukan dari asumsi. Contoh pada `-cpu max`:

```
  terdeteksi  = fpu tsc msr pae apic pge clflush sse sse2 x2apic fsgsbase
                smep smap umip la57 nx syscall 1gb-page
  aktif       = fpu tsc msr pae apic clflush sse sse2 nx 1gb-page
  belum aktif = pge x2apic fsgsbase smep smap umip la57 syscall
```

Alasan penundaan:

| Fitur | Ditunda sampai | Alasan |
|---|---|---|
| NX per-halaman | N7 | butuh page table kernel sendiri dengan bit NX |
| `CR0.WP` | N7 | baru berguna setelah peta kernel read-only |
| SMEP / SMAP | N7 | butuh pemisahan peta user dan kernel |
| PCID | N7 | butuh manajemen ASID |
| SYSCALL/SYSRET | N8 | butuh STAR/LSTAR/FMASK dan stack ring 0 |
| x2APIC | N7 | butuh MADT dan driver LAPIC |
| LA57 | tidak dijadwalkan | 4-level paging cukup untuk rilis awal |

`CR0.WP` pada mesin uji sudah bernilai 1 karena diwarisi dari firmware; kernel
melaporkannya apa adanya, bukan mengklaim telah mengaktifkannya.

## Deviasi dan batasan yang perlu diketahui

1. **Identitas 0–8 GiB** dibangun loader dengan 2 MiB pages; alokasi di atas
   itu ditolak dengan pesan fatal.
2. **Framebuffer dipetakan UC (PCD)**, bukan write-combining (butuh PAT).
3. **Grid terminal dibatasi 320×100 sel** (statis, belum ada heap).
4. **Page table loader** masih `WOS_MEM_LOADER` sampai CR3 diganti di N7.
5. **Belum ada initrd**; field `initrd_*` selalu nol.
6. **UART MMIO** mengasumsikan register 8-bit stride 1.
7. **Interrupt global tidak pernah diaktifkan** — belum ada `sti`, timer,
   maupun driver LAPIC/PIC. Vektor 32–255 menunjuk satu stub "tak terduga"
   yang tetap melaporkan dump sebelum berhenti.
8. **IST tidak dipakai**; TSS hanya menyediakan RSP0 untuk transisi ring 0 (N8).
9. **Tidak ada unwinder**; dump menyebutkan hal ini secara eksplisit.
10. **Verifikasi hanya di QEMU + OVMF**, dengan dua model CPU (`default`, `max`).

## Lisensi font

`kernel/src/font8x16.c` dihasilkan dari **GNU Unifont 16.0.01** (GPLv2+ dengan
*font embedding exception*, juga OFL 1.1). Atribusi: <https://unifoundry.com/unifont/>.
Ganti font dengan menjalankan ulang `tools/genfont.py` memakai .hex lain.

## Langkah berikutnya (N6)

Keyboard dan input subsystem: i8042 PS/2 lebih dulu, dengan risiko perangkat
keras USB-only dicatat sebagai batasan. Setelah itu timer (N7.5) yang
memungkinkan interrupt global dinyalakan dengan aman.
