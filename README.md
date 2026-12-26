# WowokOS Next — implementasi N1–N7 (bertahap)

Implementasi bertahap dari **WOS-N0 rev 0.2**.

| Baseline | Tag |
|---|---|
| N1–N3 (boot sampai `BOOTOK` di higher-half) | `wos-next-n1-n3-bootok` |
| N1–N4 (TerminalWork, font, SPCR) | `wos-next-n1-n4-baseline` |
| N1–N6 (keyboard dan input) | `wos-next-n1-n6-baseline` |

Status: **lulus di QEMU + OVMF** (`scripts/ci.sh`), belum diuji pada
perangkat keras fisik.

```
EFI firmware -> BOOTX64.EFI -> KERNEL.ELF (higher-half) -> TerminalWork
             -> CPUID/GDT/TSS/IDT -> i8042 + keyboard -> shell -> BOOTOK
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
ps2.h          controller i8042 (polling)
keyboard.h     decoder scancode set 1, keycode, modifier
kbqueue.h      queue event + penghitung overflow
input.h        perekat controller -> decoder -> queue
linein.h       editor baris: backspace, tab, riwayat
shell.h        dispatch perintah
pmm.h          page allocator fisik (bitmap 2 bit/halaman)
mem.h          glue PMM tingkat kernel
paging.h       walker page table 4-level + collect tabel
vmm.h          page table milik kernel, migrasi CR3, map rentang baru
heap.h         allocator free-list (murni, dapat diuji host)
kmem.h         API kernel: kmalloc/kfree/kcalloc
madt.h         parser MADT/APIC (murni, dapat diuji host)
irq.h          rentang vektor, remap PIC, jalur EOI/spurious
apic.h         LAPIC xAPIC + I/O APIC lewat akses register abstrak
irqroute.h     tabel IRQ -> GSI -> vektor (murni)
apic_hw.h      glue kernel: MMIO, init LAPIC/IOAPIC, dump
timer.h        LAPIC timer: kalibrasi, tick, state
irq_dispatch.h dispatcher vektor + registrasi handler (netral)
irqres.h       registry kepemilikan GSI/vector + akuntansi
string.h       runtime freestanding (mem*, strlen, strncmp)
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
ps2.c        controller i8042: self-test, config, scancode set
scancode.c   decoder set 1: make/break, E0, modifier, caps (murni)
kbqueue.c    ring buffer event + overflow (murni)
input.c      polling: controller -> decoder -> queue
linein.c     editor baris + riwayat + completion
shell.c      perintah help/echo/clear/cpu/mem/hist/version
pmm.c        bitmap allocator: alloc/contig/free + deteksi double-free (murni)
mem.c        bitmap statis 512 KiB, self-test PMM
paging.c     walker page table (murni, dapat diuji host)
vmm.c        bangun/validasi/migrasi page table kernel, vmm_map_range
heap.c       allocator free-list: split/coalesce/validasi (murni)
kmem.c       instance heap global + self-test boot
madt.c       parser MADT defensif (murni)
irq.c        remap + mask PIC, EOI, hitungan spurious
apic.c       LAPIC/IOAPIC init lewat akses register abstrak (murni)
irqroute.c   routing IRQ -> GSI -> vektor, deteksi konflik (murni)
apic_hw.c    pemetaan MMIO (PAT indeks 3), orkestrasi init, dump register
timer.c      aritmetika kalibrasi (murni, dapat diuji host)
timer_hw.c   PIT, LAPIC timer, ISR, penghitung tick
irq_stubs.S  stub interrupt 0x31 / 0x40 / 0xFF / sentinel stray
irq_dispatch.c  routing vektor -> handler, kebijakan stray/spurious
irqres.c        klaim resource, kebijakan vector, akuntansi, deteksi storm
string.c     runtime freestanding
```

**Loader** (`loader/`): `efi.h`, `loader.c`, `trampoline.S`
**Uji** (`tests/`): `test_render.c`, `test_acpi.c`, `test_exception.c`,
`test_scancode.c`, `test_kbqueue.c`, `test_pmm.c`, `test_paging.c`,
`test_heap.c`, `test_apic.c`, `test_pat.c`, `test_timer.c`
**Alat** (`tools/`): `genfont.py`, `screenshot.py`, `keytest.py`
**Skrip** (`scripts/`): `run-qemu.sh`, `ci.sh`, `repro.sh`, `screenshot.sh`,
`input-test.sh`

## Build dan uji

```bash
bash build.sh                  # kernel, loader, dan unit test host
bash scripts/run-qemu.sh       # serial ke terminal
bash scripts/ci.sh             # semua uji, log di build/ci/
bash scripts/repro.sh          # uji reproducibility
bash scripts/input-test.sh     # sesi keyboard lewat QMP send-key
bash scripts/screenshot.sh     # build/shot/screen.png
WOS_SHOT_INPUT=1 bash scripts/screenshot.sh   # screenshot setelah sesi keyboard
```

Fault injection (dipakai CI):

```bash
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_UD bash build.sh      # #UD
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_GP bash build.sh      # #GP
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_PF bash build.sh      # #PF
WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_NO_PS2 bash build.sh  # tanpa i8042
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
| Deteksi i8042 | `ps2_init()`: status 0xFF, self-test 0xAA/0x55, test port 1 |
| Konfigurasi scancode set | minta set 1; fallback translation controller |
| Decoder make/break | `scancode.c`, termasuk prefix 0xE0 dan Pause 0xE1 |
| Modifier Shift/Ctrl/Alt/Caps | bit fisik + turunan, caps XOR shift |
| Event queue + overflow | `kbqueue.c`, penghitung `dropped` |
| Polling karena IF=0 | `input_poll()` dari loop idle, tanpa IRQ1 |
| Tanpa i8042 tetap boot | `-DWOS_FAULT_NO_PS2` diuji, status dilaporkan |
| Parsing memory map BootInfo | `pmm_init()` menerima array `wos_memdesc_t` |
| Reserved region dikecualikan | hanya `WOS_MEM_USABLE` yang allocatable; <1 MiB selalu reserved |
| Statistik halaman | total/usable/reserved/allocated/free di `pmm_t` |
| Page table milik kernel | `vmm_build()` dari halaman PMM, tercatat ALLOCATED |
| Migrasi CR3 aman | validasi sebelum switch, verifikasi sesudahnya |
| NX per halaman | `PTE_NX` pada halaman 4 KiB image kernel dan seluruh identity |
| `CR0.WP` | diaktifkan lalu diverifikasi lewat `cpu_read_cr0()` |
| `.text` read-only + executable | `paging_kernel_flags()` per section |
| `.rodata` read-only + NX | idem |
| `.data`/`.bss`/stack writable + NX | idem |
| Audit alias W^X | alias identity jendela kernel diberi permission sama, selalu NX |
| Heap dengan rentang VA eksplisit | `WOS_HEAP_VMA` 0xFFFFFFFF88000000, 2 MiB |
| Backing heap dari PMM | `vmm_map_range()` memetakan 512 halaman RW+NX |
| Split/coalesce | `heap_alloc`/`heap_free` dengan boundary tag |
| Ukuran nol eksplisit | `heap_alloc(h, 0)` mengembalikan NULL dan dihitung `fail_calls` |
| Tanpa heap di jalur panic | `panic.c`, `idt.c`, `exception.c` tidak memanggil kmalloc |
| MADT defensif | `madt_parse()` memvalidasi signature, panjang, checksum, tiap sub-entri |
| Rentang vektor bebas tabrakan | 0x20–0x2F PIC, 0x30–0x7F perangkat, 0xFF spurious |
| PIC di-remap dan dimask | `irq_init()`, IMR dibaca kembali = 0xFF |
| EOI dan spurious | `irq_eoi()` dan `irq_spurious()` dengan penghitung terpisah |
| xAPIC, bukan x2APIC | `apic_platform_check()` menolak x2APIC secara eksplisit |
| APIC ID divalidasi | register MMIO vs CPUID.1:EBX[31:24] vs MADT |
| MMIO PAT-selected UC tanpa alias | halaman 2 MiB dipecah; hanya halaman APIC jadi PCD\|PWT |
| Redirection entry dimask saat init | 24/24 diverifikasi dengan readback (N7.5b) |
| Konflik routing ditolak | GSI/vektor duplikat ditandai, tidak "diperbaiki" |
| Kalibrasi timer tanpa asumsi | PIT 8254 sebagai referensi, dua jendela harus sepakat |
| Sumber interrupt yang aktif | LAPIC timer (LVT) + I/O APIC entry 1 (IRQ1); sisanya masked |
| PIC tetap dimask | `IMR=0xFF` dibaca ulang setelah IRQ1 aktif |
| IRQ12 / entry 12 masked | bit IRQ12 dipaksa 0; redirection 12 tidak pernah ditulis |
| EOI per interrupt | `timer_eoi_matches` + hitungan EOI di build trace |
| Stray tidak mematikan kernel | stub generik menghitung, EOI, lalu kembali |
| IRQ1 interrupt-driven | i8042 bit IRQ1 + redirection GSI 1, polling berhenti |
| Satu pemilik EOI | handler memegang EOI; dispatcher tidak menambah EOI |
| IRQ12 tidak pernah aktif | bit IRQ12 dipaksa 0 dan diverifikasi readback |
| Fallback polling | IRQ1 gagal → controller dikembalikan, entry tetap dimask |
| Kepemilikan GSI/vector | `irqres_claim()` menolak GSI/vector yang sudah dimiliki |
| Kebijakan vector | exception, PIC, timer, spurious tidak dapat dialokasikan |
| Akuntansi per sumber | `irq`/`eoi` per resource, saturating window counter |
| Deteksi storm | sampling di konteks kernel, ambang 2000 per 100 tick |
| `isa-debug-exit` + `BOOTOK` | `scripts/ci.sh` |

## N6: keyboard dan input

Alur data dipisah menjadi empat lapis yang dapat diuji sendiri-sendiri:

```
i8042 (ps2.c)  ->  byte  ->  decoder (scancode.c)  ->  queue (kbqueue.c)
                                                          |
                                              editor baris (linein.c) -> shell.c
```

- **Controller**: IRQ1 dan IRQ12 dimatikan pada configuration byte, translation
  dimatikan, keyboard diminta memakai scancode set 1. Bila permintaan itu
  gagal, translation diaktifkan sehingga decoder tetap menerima kode set 1.
  Semua penantian memakai timeout; port yang tidak ada (status `0xFF`) atau
  gagal self-test dilaporkan sebagai "tidak tersedia", bukan hang.
- **Decoder**: make/break, prefix `0xE0` (panah, Ctrl/Alt kanan, keypad),
  urutan Pause `0xE1` diabaikan, `0xFA/0xFE/0xFF/0x00` diabaikan.
  Caps lock hanya memengaruhi huruf dan bekerja sebagai XOR terhadap Shift.
- **Queue**: ring buffer 64 event dengan penghitung `dropped`; bila penuh,
  event dibuang dan dilaporkan ke layar, bukan menimpa data lama.
- **Terminal input**: prompt `wos> `, backspace, Enter, Tab (completion unik),
  panah atas/bawah (riwayat 8 entri), peringatan buffer penuh pada 127 karakter.

Perintah: `help`, `echo`, `clear`, `cpu`, `mem`, `hist`, `version`.

**Tidak ada `sti` di N6.** IRQ1 tidak diaktifkan karena interrupt subsystem
dan jalur EOI baru ada di N7. Karena `hlt` dengan IF=0 tidak akan pernah
bangun, loop idle saat itu memakai `pause` + polling, bukan `hlt`. (Sejak
N7.6a loop idle memakai `HLT` bila seluruh syarat wake-up terpenuhi — lihat
bagian N7.6a.)

## N7.1: physical memory manager

Bitmap **2 bit per halaman** — bukan 1 bit — supaya double-free dapat
dideteksi: `free` hanya sah bila status halaman benar-benar `ALLOCATED`.

| Status | Arti |
|---|---|
| `00` | bebas, boleh dialokasikan |
| `01` | reserved (firmware, MMIO, kernel, loader, area <1 MiB) |
| `10` | sedang dialokasikan |

Keputusan penting:

- **Hanya `WOS_MEM_USABLE` yang dialokasikan.** `WOS_MEM_LOADER` sengaja
  diperlakukan reserved karena page table loader masih dipakai sampai CR3
  dimigrasikan di N7.2. Membebaskannya lebih awal akan membuat kernel
  kehilangan halaman yang sedang menopang dirinya sendiri.
- **Halaman di bawah 1 MiB tidak pernah diberikan** (IVT, BDA, area firmware).
- **Reserved menang atas usable** bila entri memory map bertumpang tindih:
  pass pertama membuka rentang usable, pass kedua menutup kembali rentang
  non-usable.
- **Batas 8 GiB**, sama dengan jendela identitas loader. RAM di atas itu
  belum didukung dan tidak diklaim.
- Bitmap 512 KiB berada di `.bss` image kernel, sehingga otomatis termasuk
  region `WOS_MEM_KERNEL` dan tidak mungkin diberikan oleh allocator.

Alokasi memakai **next-fit** agar `free` diikuti `alloc` mengembalikan halaman
yang sama, dan `alloc_contig` mencari rentang berurutan tanpa melewati batas
region.

## N7.2: kernel-owned paging

Kernel membangun page table sendiri dari halaman PMM lalu memigrasikan CR3.

| Isi page table baru | Jumlah halaman |
|---|---|
| PML4 | 1 |
| PDPT identitas + 8 page directory (0–8 GiB) | 9 |
| PDPT higher-half + PD kernel/framebuffer | 2 |
| **Total** | **12** |

**Identity mapping 0–8 GiB sengaja DIPERTAHANKAN.** Alasannya teknis, bukan
kemalasan: BootInfo, memory map, dan RSDP masih diakses lewat alamat fisik,
dan halaman page table baru sendiri juga harus tetap dapat ditulis selama
konstruksi. Menghapusnya sekarang berarti memutus jalur yang masih dipakai.

Prosedur migrasi:

1. `vmm_build()` — alokasikan 12 halaman dari PMM, isi pemetaan.
2. `vmm_validate()` — **sebelum** CR3 dipindahkan: entry kernel, stack saat
   ini, BootInfo, memory map, RSDP, framebuffer, satu contoh identity, dan
   bahwa ke-12 halaman tabel benar-benar berstatus `ALLOCATED` di PMM.
3. `vmm_switch()` — satu instruksi `mov cr3`.
4. `vmm_post_check()` — CR3 baru, tulis/baca variabel kernel, baca BootInfo,
   baca memory map, sentuh satu piksel framebuffer.

**Page table loader: 12 halaman teridentifikasi, TIDAK dibebaskan.**
Halaman itu ditandai `WOS_MEM_LOADER` sehingga PMM memperlakukannya sebagai
reserved; tidak ada jalur reclaim yang terverifikasi di tahap ini, dan
membebaskannya akan melemahkan invarian "reserved tidak pernah dialokasikan"
yang dibangun di N7.1. Identifikasi dilakukan dengan menelusuri CR3 lama
sebelum migrasi.

## N7.3: memory protection

**Keadaan register setelah konfigurasi** (dibaca ulang, bukan diasumsikan):

| Register | Nilai | Arti |
|---|---|---|
| `EFER` | `0x0000000000000d00` | LME=1, LMA=1, **NXE=1** |
| `CR0` | `0x0000000080010033` | PG, PE, **WP=1**, NE, MP |

CPU pada mesin uji sudah memiliki `EFER.NXE` dan `CR0.WP` dari firmware,
sehingga kernel tidak perlu menulis ulang (`prot_nxe_set_now = 0`,
`prot_wp_set_now = 0`). Yang penting: nilainya **diverifikasi setelah
konfigurasi**, karena dukungan CPUID tidak berarti fitur sudah aktif.

Permission per region (halaman 4 KiB, bukan 2 MiB, agar bisa dibedakan):

| Region | Halaman | Permission |
|---|---|---|
| `.text` | 10 | `P`, read-only, executable |
| `.rodata` | 3 | `P`, read-only, NX |
| `.data` + `.bss` + stack kernel | 155 | `P\|RW`, NX |
| Framebuffer | 2 (2 MiB) | `P\|RW\|PCD`, NX → indeks PAT 2 = UC- |
| Page table (via identity) | 14 | `P\|RW`, NX |
| Identity 0–8 GiB lainnya | — | `P\|RW\|PS`, NX |

**Audit alias W^X.** Identity mapping 0–8 GiB tetap ada, dan itu sempat
membuat proteksi tidak berarti: alamat fisik kernel (`0x200000`) masih
dipetakan RWX lewat identity, jadi menulis `.text` lewat alamat fisik akan
berhasil meski higher-half-nya read-only. Perbaikannya: jendela identity
yang menutupi image kernel diganti halaman 4 KiB dengan permission yang sama
seperti higher-half, ditambah NX tanpa kecuali (eksekusi hanya lewat
higher-half). `vmm_validate()` menolak migrasi bila alias `.text` masih
writable atau masih executable.

**Fault injection** (tiga build terpisah):

| Kasus | CR2 | Error code | Arti |
|---|---|---|---|
| eksekusi `.rodata` | `0xFFFFFFFF8000A000` | `P=1 W=0 I=1` | proteksi, bukan halaman hilang |
| tulis `.text` | `0xFFFFFFFF80000000` | `P=1 W=1 I=0` | pelanggaran write |
| akses VA tak dipetakan | `0xFFFFFFFF90000000` | `P=0 W=1 I=0` | halaman memang tidak ada |

Ketiganya menghasilkan dump register lengkap di serial **dan** TerminalWork,
exit 65, dan tidak pernah diikuti `BOOTOK`. Baca sah dari `.text` dan
`.rodata` (`vmm_read_check()`) tetap berhasil di bawah proteksi.

## N7.4: kernel heap

| Properti | Nilai |
|---|---|
| Rentang virtual | `0xFFFFFFFF88000000` – `0xFFFFFFFF88200000` |
| Ukuran | 2 MiB (2097152 byte) |
| Halaman PMM | 512 |
| Halaman page table | 1 |
| Overhead per blok | 32 byte header |
| Alignment payload | 16 byte (memenuhi 8 dan 16) |
| Strategi | free-list first-fit + boundary tag |

Allocator memakai **boundary tag** (`size`, `prev_size`, `magic`, `free`) sehingga
coalesce bisa dilakukan ke kiri maupun kanan, dan `magic` membuat double-free
serta pointer asing terdeteksi alih-alih merusak metadata.

Perilaku penting:

- **Ukuran nol** mengembalikan NULL secara eksplisit; tidak ada blok yang dibuat.
- **Overflow** pada pembulatan ukuran dan penambahan header diperiksa sebelum
  pencarian blok, sehingga permintaan `~0ULL` gagal tanpa menyentuh metadata.
- **Exhaustion** hanya membaca metadata; kegagalan tidak meninggalkan state
  setengah jadi.
- **Fragmentasi eksternal** diuji: lubang-lubang 1024 byte yang berjumlah besar
  tetap tidak dapat memenuhi permintaan 4096 byte yang utuh.
- **Statistik** tidak disimpan sebagai penghitung yang bisa melenceng, tetapi
  dihitung ulang oleh `heap_check()` yang menelusuri seluruh blok dan
  memverifikasi magic, rantai `prev_size`, total ukuran, dan tidak adanya dua
  blok bebas bersebelahan.

**Heap tidak dipakai di jalur kritis.** `panic.c`, `idt.c` (dispatch exception),
dan `exception.c` tidak memanggil `kmalloc`; `kheap_ready()` menjadi gerbang
agar heap tidak dipakai sebelum `heap_init` selesai.

## N7.5a: fondasi interrupt controller

**Rentang vektor** — exception CPU tidak boleh tertimpa:

| Rentang | Pemakaian |
|---|---|
| `0x00`–`0x1F` | exception CPU (32 stub sejak N5) |
| `0x20`–`0x2F` | IRQ0–15 lewat PIC 8259 (fallback legacy) |
| `0x30`–`0x7F` | vektor perangkat lewat I/O APIC (N7.5b) |
| `0xFF` | vektor spurious LAPIC |

**MADT** diparse secara defensif: signature `APIC`, panjang header harus sama
dengan panjang yang diberikan, checksum dihitung ulang, dan setiap sub-entri
divalidasi panjangnya sebelum dilangkahi. Entri dengan panjang `0` atau yang
melewati akhir tabel membuat parsing **berhenti dengan status gagal**, bukan
melangkah ke memori acak. Entri tak dikenal dilewati berdasarkan panjangnya
dan dihitung.

Dari QEMU q35/OVMF:

```
madt_lapic_address = 0xfee00000   madt_flags = 0x1
lapic[0] processor=0 apic_id=0 flags=0x1
ioapic[0] id=0 addr=0xfec00000 gsi_base=0
iso[0] irq=0  gsi=2  polarity=default     trigger=default
iso[1] irq=5  gsi=5  polarity=active-high trigger=level
iso[2] irq=9  gsi=9  polarity=active-high trigger=level
iso[3] irq=10 gsi=10 polarity=active-high trigger=level
iso[4] irq=11 gsi=11 polarity=active-high trigger=level
madt_unknown_entries = 1
```

**PIC** di-remap ke `0x20`/`0x28` lalu seluruh IRQ di-mask; IMR dibaca kembali
dan harus `0xFF`. **Tidak ada `sti`** — dan itu diverifikasi dari RFLAGS, bukan
diasumsikan:

```
irq_pic_masked = 1        irq_pic1_imr = 0xff   irq_pic2_imr = 0xff
irq_eoi_count = 2         irq_spurious_count = 1
irq_global_enabled = 0
```

`irq_eoi_count` dan `irq_spurious_count` berasal dari self-test yang memanggil
jalur EOI secara langsung (IRQ0 dan IRQ14 → master+slave) dan satu spurious.
Spurious **tidak** mengirim EOI, sesuai perilaku 8259/LAPIC.

## N7.5b: Local APIC dan I/O APIC

### Strategi pemetaan MMIO

`0xFEC00000` (I/O APIC) dan `0xFEE00000` (Local APIC) **sudah** berada di
dalam jendela identitas 0–8 GiB, dan jendela itu memakai halaman 2 MiB.
Ada dua pilihan yang tampak wajar, dan keduanya salah:

1. **Memetakan ulang APIC ke VA baru dengan PCD.** Ini membuat dua pemetaan
   untuk satu alamat fisik dengan cache type berbeda (WB di identity, UC di
   VA baru). Alias seperti itu dapat menghasilkan akses dengan atribut yang
   tidak konsisten dan justru dilarang oleh requirement.
2. **Membiarkannya WB.** Akses MMIO dengan cache write-back bisa membaca nilai
   basi dari cache, dan write bisa tertahan — register APIC bukan memori biasa.

Yang dipakai: **halaman 2 MiB yang menaungi APIC dipecah di tempat** menjadi
512 entri 4 KiB dengan atribut identik (`paging_split_large`), lalu **hanya
halaman register APIC** diubah menjadi UC pada level PAT (`PCD|PWT`, yang
memilih indeks PAT 3). Jadi:

- tetap satu pemetaan per alamat fisik — tidak ada alias;
- halaman lain di region 2 MiB itu tidak berubah atributnya;
- `vmm_map_mmio()` memverifikasi setiap entri hasil: `P`, bukan `PS`,
  `PCD|PWT` terpasang, dan alamat fisiknya sama. Kalau ada entri lama yang
  menunjuk alamat fisik lain, pemetaan **ditolak**, bukan ditimpa.

`PCD=1 PWT=1` memilih indeks PAT 3; pada tabel default indeks itu UC, dan
nilainya diverifikasi saat boot, bukan diasumsikan. Entri 2 MiB yang memakai bit PAT (bit 12)
ditolak oleh `paging_split_large()`, karena bit itu tidak dapat dipindahkan ke
entri 4 KiB (di sana bit 12 adalah bagian alamat).

### Local APIC

```
apic_base_msr = 0xfee00900          (EN=1, x2APIC=0, BSP=1)
apic_lapic_id = 0                  apic_lapic_version = 0x14   max_lvt = 5
apic_lapic_svr = 0xff              apic_lapic_enabled = 0
apic_lapic_tpr = 0xff              apic_lapic_lvt_masked = 6
```

Urutan inisialisasi sengaja: **mask seluruh LVT → TPR = 0xFF → program
spurious vector**. Bit `SVR.EN` **tidak** diset. Membiarkan APIC
software-disabled adalah pilihan sadar: mengaktifkannya berarti membuka jalur
interrupt yang handler-nya belum ada. `lapic_enable()` sudah tersedia dan
diuji, tetapi hanya akan dipanggil di N7.5c setelah timer siap.

### I/O APIC

```
ioapic[0] id=0 madt_id=0 id_match=1 version=0x20 gsi_base=0 redir=24 masked=24
```

Jumlah entry berasal dari register Version (`(ver >> 16) & 0xFF` + 1), bukan
diasumsikan 24. Seluruh 24 entry dimask dan **dibaca kembali**; readback yang
tidak menunjukkan bit mask membuat inisialisasi gagal. Entry yang dimask diberi
vector `0xFF`, sehingga kalau suatu saat tidak sengaja di-unmask, interrupt
diperlakukan sebagai spurious — bukan dikirim ke vektor tanpa handler.

### Routing IRQ → GSI → vektor

```
route[0]  irq=0  gsi=2  vector=0x30 ioapic=0 redir=2  status=ok
route[1]  irq=1  gsi=1  vector=0x31 ioapic=0 redir=1  status=ok
route[2]  irq=2  gsi=2  vector=0x32 ioapic=-  redir=0  status=cascade
route[5]  irq=5  gsi=5  vector=0x35 ioapic=0 redir=5  status=ok  (active-high, level)
irq_route_valid = 15   cascade = 1   no_gsi = 0   conflicts = 0
```

IRQ2 adalah jalur kaskade PIC, jadi tidak dirutekan lewat I/O APIC kecuali
MADT memberi override eksplisit untuknya. Tanpa aturan itu, IRQ2 akan memetakan
ke GSI2 dan **berbenturan dengan IRQ0 yang di-override ke GSI2** — konflik
palsu yang akan menyembunyikan masalah nyata.

Konflik GSI atau vektor tidak diperbaiki diam-diam: route ditandai
`konflik-gsi`/`konflik-vektor` dan dihitung.


### Verifikasi PAT (review N7.5b)

**Batas klaim — penting.** Yang diperiksa di sini adalah **tipe memori yang
dipilih PAT** (atribut level halaman). Tipe memori **efektif** adalah hasil
kombinasi tipe itu dengan MTRR, dan **MTRR belum dibaca maupun divalidasi**.
Log mencetak `mtrr_audited = 0` supaya angka-angka di bawah tidak disalahbaca
sebagai audit tipe efektif.

Klaim "MMIO UC" tidak boleh berhenti pada bit `PCD|PWT`. `IA32_PAT` (MSR
`0x277`) bisa saja berisi tabel lain, dan kombinasi `PCD=1 PWT=1 PAT=0`
memilih **indeks 3**. Kernel membaca MSR itu dan men-decode delapan entrinya
sebelum mengklaim apa pun:

```
pat_msr = 0x0007040600070406     pat_default_value = 1     pat_synthetic = 0
pat[0] = 6 WB    pat[1] = 4 WT    pat[2] = 7 UC-   pat[3] = 0 UC
pat[4] = 6 WB    pat[5] = 4 WT    pat[6] = 7 UC-   pat[7] = 0 UC
pat_mmio_index = 3   pat_mmio_type = UC   pat_mmio_uc = 1

cache_kernel_index = 0  cache_kernel_type = WB
cache_heap_index   = 0  cache_heap_type   = WB
cache_ram_index    = 0  cache_ram_type    = WB
cache_fb_index     = 2  cache_fb_type     = UC-
mtrr_audited = 0
cache_audit_ok = 1
```

Indeks dipilih dengan `indeks = PWT | (PCD<<1) | (PAT<<2)`, di mana bit PAT
adalah bit 7 untuk halaman 4 KiB dan bit 12 untuk halaman 2 MiB. Kernel
memeriksa **dua kali**: sebelum memetakan (`vmm_map_mmio` menolak bila indeks 3
bukan UC) dan sesudahnya (tipe yang dipilih PAT dihitung dari entri PTE hasil,
bukan dari niat).

Karena tipe pilihan PAT untuk APIC adalah UC, dan menurut aturan kombinasi
arsitektural UC mendominasi MTRR, tipe efektif rentang itu tidak dapat menjadi
cacheable. Itu **sifat aturan kombinasi**, bukan hasil pembacaan MTRR — MTRR
tetap belum diaudit. Untuk framebuffer (UC-), tipe efektif memang bergantung
MTRR dan tidak diklaim di sini.

Kalau indeks 3 bukan UC, kernel **tidak** mengubah `IA32_PAT` — mengubahnya
akan mengubah tipe cache pemetaan lain secara global. Yang dilakukan: pemetaan
MMIO ditolak, APIC dianggap tidak siap, dan PIC tetap dipakai dalam keadaan
dimask. Build `-DWOS_FAULT_PAT_NONUC` mensintesis PAT dengan entri 3 = WC
(tanpa menulis MSR) dan membuktikan jalur itu:

```
pat_synthetic = 1     pat[3] = 1 WC     pat_mmio_uc = 0
[error] vmm: PAT indeks 3 bukan UC; pemetaan MMIO ditolak
apic_mmio_failed = 1  apic_ready = 0    apic_fallback_pic = 1    BOOTOK
```

**Temuan review:** dokumentasi sebelumnya menyebut framebuffer "UC (PCD)".
Dengan PAT default, `PCD=1 PWT=0` adalah indeks 2 = **UC-**, bukan UC. Klaim
itu dikoreksi; pemetaannya sendiri tidak diubah karena tidak diperlukan.

### Fallback

Kalau APIC tidak tersedia, gagal divalidasi, atau pemetaan MMIO gagal, kernel
**tetap boot**: `apic_fallback_pic = 1`, PIC tetap di-remap dan tetap dimask,
tidak ada interrupt yang diaktifkan. Dua build fault injection membuktikannya
(`WOS_FAULT_APIC_NONE`, `WOS_FAULT_APIC_MMIO`).

## N7.5c: LAPIC timer

### Rancangan

| Keputusan | Pilihan | Alasan |
|---|---|---|
| Referensi waktu | PIT 8254 channel 2, mode 0 | 1.193182 MHz adalah sifat perangkat 8254, bukan asumsi QEMU |
| Mode timer | periodic | ISR tidak perlu memprogram ulang initial count |
| Pembagi | 16 | initial count tetap muat 32-bit hingga bus 2 GHz |
| Frekuensi tick | 100 Hz | 10 ms; cukup halus untuk tick counter, murah untuk ISR |
| Vektor | `0x40` | di luar 0x30–0x3F milik routing ISA, di bawah 0x7F |
| Verifikasi | tick datang + EOI per interrupt + laju 500 ms | tiga lapis, bukan satu |

**Kalibrasi.** Counter LAPIC dijalankan pada dua jendela independen (20 ms dan
40 ms). Kedua hasil harus sepakat dalam 10%; kalau tidak, referensinya dianggap
cacat dan timer tidak dinyalakan. Frekuensi hasil ukur juga harus berada di
1 MHz–2 GHz — batas kewajaran, bukan nilai yang diharapkan.

**Aktivasi** berurutan dan eksplisit:

1. handler timer, spurious, dan stray dipasang di IDT;
2. LVT timer diprogram (vektor 0x40, periodic, tidak dimask);
3. initial count ditulis;
4. LAPIC diaktifkan software (`SVR.EN`);
5. TPR diturunkan ke 0;
6. **`sti`** — satu-satunya di kernel;
7. tunggu tick pertama, lalu ukur laju 500 ms.

Sebelum langkah 6, PIC masih `IMR=0xFF`, 24 redirection entry I/O APIC masih
dimask, dan seluruh LVT lain masih dimask.

**EOI dan spurious.** ISR timer menulis EOI LAPIC setelah menambah penghitung.
Spurious (`0xFF`) dihitung dan **tidak** di-EOI, sesuai perilaku LAPIC.
Interrupt tak dikenal memakai stub dengan sentinel `0x100`: dihitung, EOI
kedua controller, lalu kembali — kernel tidak berhenti. Karena stub generik
tidak membawa nomor vektor asli, ISR membaca LAPIC ISR untuk menebaknya dan
menyimpannya di `timer_stray_vector` (hanya pada stray pertama).

### Hasil

```
timer_target_hz = 100     timer_divide = 16     timer_vector = 0x40
timer_ready = 1           timer_verified = 1    timer_if = 1
timer_eoi_matches = 1     timer_spurious = 0    timer_stray = 0
timer_bad_frames = 0      timer_pic_masked = 1
timer_ioapic_masked = 24  timer_ioapic_total = 24
```

`timer_ioapic_masked = 24` adalah **snapshot sebelum IRQ1 diaktifkan**: dump ini
dicetak di `timer_init`, sebelum N7.5d membuka entry 1. Setelah N7.5d, keadaan
akhirnya 1 entry unmasked dan 23 masked (lihat bagian N7.5d).

Build `-DWOS_TIMER_TRACE` menambahkan angka yang memang berubah antar-run:

```
timer_clock_hz = 62520000      (62.5 MHz setelah divide 16)
timer_initial = 625200
timer_measured_hz = 62..100    timer_verify_delta = 31..51
timer_rate_ok = 0/1            (diagnostik, bukan gerbang)
timer_ticks = 33..51  timer_irq_count = 33..51  timer_eoi_count = 33..51
timer_port61_before/after      (audit PIT)
```

Rentang 62–100 Hz itu **bukan** ketidakstabilan kernel: frekuensi yang
dikonfigurasi tepat 100 Hz (initial count = clock/100), tetapi di bawah TCG
QEMU dapat menunda pengiriman timer periodik ketika host sibuk, sehingga
interrupt yang benar-benar terkirim lebih sedikit. `timer_rate_ok` (85–115 Hz)
karena itu hanya diagnostik di build trace; gerbang boot memakai ambang lebar
25–400 Hz supaya beban host tidak membuat kernel gagal boot.

Angka-angka itu **tidak** dicetak pada build normal, karena kalau dicetak log
serial tidak lagi identik antar-boot dan reproducibility kehilangan maknanya.

### Fallback

| Kondisi | Perilaku |
|---|---|
| APIC tidak siap | `timer_failure = 1`, tidak ada `sti`, IF=0 |
| PIT tidak menanggapi | `timer_failure = 2`, IF=0 |
| Kalibrasi tidak konsisten | `timer_failure = 3`, IF=0 |
| Initial count nol | `timer_failure = 5`, IF=0 |
| Tidak ada tick setelah STI | `timer_failure = 6`, timer dimask lagi, IF=0 |
| Laju di luar 25–400 Hz | `timer_failure = 7`, timer dimask lagi, IF=0 |

Laju 85–115 Hz **bukan** gerbang boot: nilai itu hanya `timer_rate_ok` yang
dicetak di build trace. Laju terukur 62–100 Hz di QEMU TCG tetap dianggap sehat
dan timer terus berjalan; ambang 25–400 Hz hanya menangkap kesalahan orde
besaran. Tidak ada jalur yang mematikan timer karena host sedang sibuk.

Semua jalur tetap menghasilkan `BOOTOK` dengan PIC dimask dan tanpa interrupt.

### Tiga bug yang ditemukan saat pengujian

1. **Jendela 200 ms dijepit PIT.** `pit_count_for_us(200000)` menghasilkan
   65535 (maksimum 16-bit) = 54.9 ms, tetapi pengali tetap 5. Laju terbaca
   25 Hz. Diperbaiki dengan menunggu bertahap 50 ms.
2. **OUT basi setelah hitungan selesai.** Tunggu berikutnya melihat OUT masih
   tinggi dari pengukuran sebelumnya dan selesai seketika, sehingga jendela
   menjadi jauh lebih pendek. Diperbaiki dengan menunggu OUT turun lebih dulu.
3. **Jendela 50 ms terlalu pendek.** Pada 100 Hz hanya 4–5 tick yang jatuh di
   dalamnya, sehingga laju terbaca 80–100 Hz karena kuantisasi fase. Jendela
   diperpanjang ke 500 ms; hasilnya stabil 98–100 Hz.

## N7.5d: IRQ1 keyboard

### Alur

```
keyboard -> i8042 output buffer (0x60)
         -> IRQ1 -> I/O APIC GSI 1 (redirection 1)
         -> LAPIC vector 0x31 -> IDT -> isr_stub_irq1
         -> irq_dispatch -> input_irq1_handler
         -> baca 0x60 -> kb_decode -> kbq_push -> EOI LAPIC
         -> shell_task: input_get (critical section) -> linein
```

`interrupt_dispatch()` dipindahkan dari `timer_hw.c` ke `irq_dispatch.c`
netral. Setiap modul mendaftar lewat `irq_attach(vector, handler)`; handler
memegang EOI-nya sendiri sehingga tidak ada EOI ganda. Spurious `0xFF`
dihitung tanpa EOI, vektor tanpa handler menjadi stray yang di-EOI sekali.

### Urutan aktivasi

1. `input_init()` N6: controller, scancode set, queue, decoder, scanning
2. timer LAPIC berjalan (IF=1, jalur EOI siap)
3. `idt_set_handler(0x31, isr_stub_irq1)` + `irq_attach`
4. redirection entry GSI 1 diprogram **masked**, diverifikasi readback
5. i8042: bit IRQ1 diset, bit IRQ12 dipaksa 0, readback diverifikasi
6. `ps2_flush()`
7. mode input menjadi interrupt → **polling berhenti**
8. redirection entry di-**unmask** (langkah terakhir), diverifikasi ulang

Kegagalan pada langkah mana pun: IRQ1 dimatikan lagi di i8042, redirection
entry tetap masked, mode kembali polling.

### ISR

Budget 16 byte, tanpa loop tak terbatas, tanpa heap/log. Setiap byte dibaca
dari `0x60` **sebelum** EOI. Data aux (bit 5 status) dibaca lalu dibuang agar
tidak menyumbat output buffer; IRQ12 tetap tidak diaktifkan.

Buffer output i8042 hanya menampung satu byte, jadi budget 16 praktis tidak
pernah habis. Kalau terjadi juga, dihitung sebagai `input_overrun` dan **tidak**
di-loop terus: interrupt edge tidak dijamin datang lagi untuk byte tertinggal.

### Sinkronisasi

`input_get()` masuk critical section yang menyimpan RFLAGS lalu `cli`, dan
memulihkannya dengan nilai itu — bukan `sti` buta. Self-test saat aktivasi
memverifikasi dua kasus: IF semula 1 kembali 1, IF semula 0 tetap 0.

Decoder dan port `0x60` hanya disentuh produsen aktif: ISR dalam mode
interrupt, kernel dalam mode polling. Kedua mode tidak pernah bersamaan.

### Hasil

```
mode = interrupt (IRQ1 -> vektor 0x31, GSI 1, redirection 1)
i8042_irq1 = 1     i8042_irq12 = 0     input_irq_lock_ok = 1
```

Keadaan mask setelah aktivasi IRQ1:

| Sumber | Status |
|---|---|
| LAPIC timer, LVT entry timer (vektor 0x40) | aktif (unmasked) |
| I/O APIC redirection 1 — IRQ1, GSI 1 | **unmasked** |
| I/O APIC redirection 0, 2–23 | masked |
| I/O APIC redirection 12 — IRQ12 | masked |
| LVT LAPIC lain (thermal, perf, LINT0/1, error) | masked |
| PIC master dan slave | `IMR = 0xFF` |

Entry 1 dibuka lewat `apic_ioapic_route(..., unmask=1)`, yang membaca ulang
entry dan menolak bila bit mask masih set atau field lain tidak sesuai. 23
entry lain tidak pernah ditulis setelah `ioapic_init` memask semuanya.

Sesi keyboard nyata (QMP `send-key`, 230+ tombol):

```
input_mode = interrupt      input_irq_count = 462
input_irq_eoi = 462         input_irq_matches = 1
input_mouse_dropped = 0     input_overrun = 0
timer_ticks = 1353
```

Timer tetap berjalan selama sesi keyboard, EOI cocok satu-satu dengan
interrupt, dan tidak ada byte yang tertinggal.

### Temuan penting

**Respons perintah i8042 berbagi output buffer dengan scancode.** Setelah
IRQ1 di-unmask, membaca configuration byte (`0x20`) memicu IRQ1 dan byte
responsnya direbut ISR — pembacaan di kernel gagal. Karena itu seluruh
readback controller dilakukan **selagi redirection entry masih dimask**, dan
hasilnya di-cache untuk ditampilkan. Ini juga alasan urutan aktivasi
menempatkan unmask di langkah terakhir.

## N7.5e: manajemen resource IRQ

### Audit kondisi awal

| Temuan | Dampak |
|---|---|
| `irq_attach()` menimpa handler lama tanpa pemeriksaan | driver kedua bisa membajak vector |
| Tidak ada pencatatan siapa memiliki GSI/vector | konflik tidak terdeteksi |
| Vector reserved bisa saja didaftarkan | exception/PIC/timer dapat tertimpa |
| Tidak ada akuntansi per sumber | hanya timer yang punya counter |
| Tidak ada deteksi storm | interrupt abnormal tidak terlihat |

Yang **sudah** benar dan dipertahankan: pemetaan IRQ1 → GSI 1 → vector `0x31`,
timer → `0x40`, spurious → `0xFF`, EOI satu pemilik, dan fallback N7.5d.

### Registry

`irqres.c` menyimpan maksimum 8 sumber. Setiap sumber mencatat owner, GSI,
vector, polarity, trigger, I/O APIC, redirection index, status handler, status
routing, serta penghitung `irq`/`eoi`/`window`/`storm`.

Urutan yang dijaga:

```
irqres_claim()        -> validasi + reservasi (belum aktif)
irq_attach()          -> handler terpasang      (mark_handler)
apic_ioapic_route(0)  -> entry diprogram masked
i8042 / driver init
irqres_mark_routed()  -> hanya setelah unmask + readback cocok
```

Kegagalan pada tahap mana pun memanggil `irqres_release()`, sehingga GSI dan
vector kembali bebas dan resource lama tidak tersentuh.

### Kebijakan vector

| Rentang | Perlakuan |
|---|---|
| `0x00`–`0x1F` | reserved (exception) |
| `0x20`–`0x2F` | reserved (kompatibilitas PIC) |
| `0x30`–`0x3F` | perangkat (routing ISA) |
| `0x40` | reserved untuk LAPIC timer |
| `0x41`–`0x7F` | perangkat bebas |
| `0xFF` | reserved (spurious) |

Timer memakai `irqres_claim_local()` karena sumbernya lokal (tanpa GSI dan
tanpa redirection entry); vektor reserved lain tetap ditolak jalur itu.

### Validasi routing

- GSI harus berada dalam rentang salah satu I/O APIC, dan `ioapic`/`redir`
  yang disebut pemanggil harus cocok dengan hasil pencarian — bukan dipercaya.
- Polarity dan trigger hanya menerima nilai MADT yang dikenal.
- `apic_ioapic_route()` memverifikasi readback: vector, bit mask, polarity,
  trigger, delivery mode, destination mode, dan destination APIC ID.
- Routing gagal tetap masked dan dihitung di `irq_route_failures`.

### Akuntansi dan storm

ISR hanya menambah `irqs` dan `eois` — tanpa heap, log, atau loop. Deteksi
storm berjalan di konteks kernel (`shell_task`): setiap 100 tick timer,
`window_irqs` dibandingkan dengan ambang 2000. Pengetikan cepat (~60 IRQ/s)
tidak pernah mendekati ambang. Counter jendela **saturasi**, bukan wrap — wrap
ke nol akan menyembunyikan storm.

Tindakan hanya pencatatan; tidak ada masking otomatis maupun auto-disable.

### Hasil

```
-- irq resources --
  irqres[0] owner=lapic-timer gsi=- vector=0x40 handler=1 routed=0
  irqres[1] owner=i8042-kbd gsi=1 vector=0x31 handler=1 routed=1
  irq_route_failures = 0
```

Sesi keyboard (529 tombol termasuk burst 300 karakter):

```
input_irq_count = 1064   input_irq_eoi = 1064
input_queue_pushed = 1060   input_queue_dropped = 0   input_overrun = 0
irqres[0] lapic-timer irq=1187 eoi=1187 storm=0
irqres[1] i8042-kbd   irq=1064 eoi=1064 storm=0
```

### Pengerasan N7.5e.1

Review N7.5e menemukan tujuh hal; enam diperbaiki di sini tanpa mengubah
vector, ambang storm, maupun mekanisme EOI.

| Temuan | Perbaikan |
|---|---|
| assert CI konflik memakai snapshot **sebelum** injeksi | injeksi memisahkan konflik GSI dan konflik vector, mencetak `irq_conflict_done` lalu `irqres_post[...]`; CI memeriksa snapshot pasca-injeksi dan urutan barisnya |
| `irqres_claim()` menerima `NO_GSI` untuk vector perangkat apa pun | jalur itu ditolak; sumber lokal wajib `irqres_claim_local()` (tetap hanya `0x40`) |
| rollback IRQ1 meninggalkan entri IDT di `isr_stub_irq1` | rollback memulihkan `isr_stub_stray` setelah handler dilepas |
| kegagalan lanjut timer membocorkan slot dan bisa meninggalkan timer aktif | `timer_rollback()` bersama: `cli` + mask LVT + `initial=0`, lepas handler, IDT ke stray, lepas resource |
| `window_irqs` dibaca lalu dinolkan tanpa proteksi | critical section `irq_save`/`irq_restore` di `irqres_poll()`; IF diverifikasi oleh `irqres_lock_selftest()` |
| nilai balik `set_ioapics`/`mark_handler`/`mark_routed` diabaikan | diperiksa; kegagalan diperlakukan sebagai kegagalan aktivasi dan menjalankan rollback |

Urutan rollback IRQ1 (tidak ada interrupt yang bisa masuk ke handler yang
sudah dilepas):

```
mask redirection entry -> matikan IRQ1 di i8042 -> irq_attach(NULL)
-> IDT ke isr_stub_stray -> irqres_release() -> mode = polling
```

`irqres_lock_selftest()` dijalankan setelah timer: keadaan IF semula 0 tetap 0,
keadaan semula 1 kembali 1, dan `irqres_poll()` tidak pernah membuka interrupt.

### Pengerasan N7.5e.2

Self-test N7.5e.1 membungkus `irqres_poll()` dengan `cli`, sehingga poll selalu
berjalan pada IF=0 dan dapat keluar lewat early return — `irqres_lock_ok = 1`
karena itu belum membuktikan apa pun. Perbaikannya:

- **Jendela dipaksa deterministik.** Satu panggilan baseline menetapkan
  `g_last_poll == now`, lalu panggilan uji memakai selisih tepat satu jendela
  (100 tick). Early return tidak mungkin terjadi.
- **Eksekusi critical section dibuktikan penghitung** `g_poll_windows` yang
  bertambah di dalam bagian kritis, bukan sekadar "fungsi bisa dipanggil".
  Biayanya satu increment per jendela (maksimal 1/detik) dan bukan di ISR.
- **Dua kasus terpisah.** IF=1 diuji hanya bila pemanggil memang berjalan
  dengan IF=1 (tidak ada `sti` baru); IF=0 selalu diuji. Hasilnya dilaporkan
  per kasus (`irqres_lock_if1_tested/ok`, `irqres_lock_if0_tested/ok`,
  `irqres_lock_cs_runs`).
- **Sentinel waktu diperbaiki.** `g_last_poll == 0` dulu berarti "belum pernah
  sampling", padahal tick 0 adalah waktu yang sah saat timer mati; akibatnya
  `poll()` tidak pernah masuk critical section di boot `tcal`. Sekarang
  penandanya `g_poll_started` yang terpisah dari nilai waktu.

Hasil: boot normal `cs_runs = 2` (IF=1 lalu IF=0), boot `tcal` `cs_runs = 1`
(IF=0 saja, `if1_tested = 0`).

## N7.5f: work queue kernel generik

Produsen (ISR atau konteks kernel) memasukkan pekerjaan ke ring buffer FIFO
statis; worker di loop idle mengambilnya dan menjalankan callback **di konteks
kernel normal**. Callback tidak pernah dijalankan di ISR, di dalam
`interrupt_dispatch()`, di jalur EOI, di exception handler, atau di dalam
critical section queue.

| Properti | Nilai |
|---|---|
| Kapasitas | 64 entri, statis (`KWORK_QUEUE_CAPACITY`) |
| Struktur | ring buffer FIFO, head/tail/count |
| Budget default | 8 callback per iterasi loop (`KWORK_DEFAULT_BUDGET`) |
| Overflow | entri baru ditolak (`rejected_full`), entri lama utuh |
| Alokasi | tidak ada — queue statis, tanpa heap |
| Blocking | tidak ada |
| Prioritas / coalescing / cancellation | tidak ada |
| SMP | tidak ada |
| Scheduler / kernel thread | tidak ada |

### API

```c
int      kwork_init(void);
int      kwork_schedule(kwork_callback_t callback, void *context);
uint32_t kwork_run(uint32_t budget);
int      kwork_pending(void);
void     kwork_get_stats(kwork_stats_t *stats);
```

- `kwork_init()` adalah inisialisasi **satu kali**. Panggilan pertama
  mengosongkan queue dan statistik. Panggilan berikutnya idempoten: sukses,
  tetapi tidak menghapus entri yang menunggu, tidak mereset statistik, dan
  tidak mengganggu worker yang sedang berjalan — pekerjaan yang sudah diterima
  tidak boleh hilang diam-diam. `kwork_init()` bukan mekanisme reset; host test
  memakai `kwork_test_reset()` yang tidak ada di build kernel.
- `kwork_schedule()` aman dari ISR maupun konteks kernel. Menolak callback
  NULL, queue yang belum diinisialisasi, dan queue penuh — tanpa mengubah
  entri yang ada dan tanpa alokasi.
- `kwork_run(budget)` hanya boleh dari konteks bootstrap/normal. Ditolak bila
  dipanggil dari konteks interrupt, bila IF=0, bila worker lain sedang aktif
  (rekursif), atau bila dipanggil dari **konteks task**. Penolakan konteks
  task mencegah task "meminjam" worker: callback yang memblokir akan membuat
  frame `kwork_run()` beku di stack task dan `g_worker_active` tertinggal
  aktif. Callback dijalankan tanpa memegang lock queue dan tanpa interrupt
  dimatikan, sehingga callback boleh menjadwalkan kerja baru.
- `kwork_pending()` dan `kwork_get_stats()` memberikan snapshot konsisten.

### Konteks interrupt

`IF=0` **bukan** penanda konteks interrupt: kode kernel normal juga mematikan
interrupt di critical section. Penandanya `irq_in_interrupt_context()`, yaitu
kedalaman `interrupt_dispatch()`. Exception CPU tidak melewati jalur itu dan
tidak diubah oleh milestone ini.

`kwork_run()` tetap menolak IF=0 sebagai pagar tambahan, walau bukan bukti
konteks interrupt.

### Kepemilikan `context`

Queue hanya menyimpan pointer; objek tidak disalin dan tidak dibebaskan.
Pemanggil memiliki masa hidup objek dan harus menjaminnya tetap valid sampai
callback selesai. **Pointer ke variabel lokal stack tidak aman** kecuali masa
hidupnya lebih luar daripada `kwork_run()`. `context` boleh NULL.

### Statistik

`scheduled` menghitung entri yang **diterima**; percobaan yang ditolak dicatat
terpisah di `rejected_full` dan `rejected_invalid`. `executed` bertambah saat
callback diambil dari queue (tepat sebelum dipanggil), sehingga identitas
`scheduled == executed + pending` berlaku pada setiap snapshot — termasuk saat
callback sedang berjalan. `scheduled + rejected_full` = seluruh percobaan
enqueue. `high_watermark` adalah jumlah entri tertunda maksimum yang pernah
tercapai dan tidak turun saat queue dikuras.

### Demonstrasi ISR → worker

ISR LAPIC timer menjadwalkan satu pekerjaan pada tick 300 (sekali saja), lalu
tidak pernah lagi. Callback hanya mencatat konteks — tanpa log maupun alokasi
di dalam ISR. Urutan EOI timer tidak berubah; penjadwalan dilakukan setelah
EOI.

```
kwork_demo_scheduled = 1      kwork_demo_sched_tick = 300
kwork_demo_runs = 1           kwork_demo_run_tick = 300
kwork_demo_in_interrupt = 0   kwork_demo_if = 1
```

`in_interrupt = 0` dan `IF = 1` membuktikan callback berjalan di konteks kernel
normal, bukan di dalam ISR.

### Pengerasan N7.5f.1

| Temuan | Perbaikan |
|---|---|
| Shim host test hanya menghitung save/restore, tidak mensimulasikan IF | shim sekarang menyimpan IF, memaksa 0, dan memulihkan dari flags seperti `popfq`; diuji untuk IF awal 1, IF awal 0, dan save/restore bersarang |
| Worker mengambil tiga critical section saat queue kosong | jalur kosong (dan budget 0) hanya mengambil **satu** critical section, tanpa membalik `worker_active`; `run_calls` tetap dihitung untuk setiap pemanggilan |
| `kwork_init()` ulang dapat menghapus pekerjaan yang sudah diterima | inisialisasi satu kali; panggilan ulang idempoten dan tidak menyentuh queue, statistik, maupun worker yang aktif |

Jumlah critical section pada `kwork_run()` dengan queue kosong: **3 → 1**
(entry, pemeriksaan kosong, clear `worker_active` menjadi satu pemeriksaan).
Diuji eksplisit lewat penghitung shim (`g_test_saves == 1`).

## N7.6a: loop idle dan HLT

Loop idle berhenti melakukan busy-wait. Urutan per iterasi tetap: input
(polling bila IRQ1 tidak aktif) → work queue budget 8 → idle.

### Syarat HLT

| Syarat | Alasan |
|---|---|
| `IF=1` | `hlt` dengan IF=0 tidak akan pernah bangun |
| timer LAPIC berjalan | satu-satunya sumber wake-up periodik |
| tidak ada pekerjaan tertunda | pekerjaan harus diproses sebelum tidur |
| bukan konteks interrupt | callback/worker tidak boleh berjalan dari ISR |

Bila salah satu tidak terpenuhi, `idle_step()` mengembalikan 0 dan loop
memakai `pause` seperti sebelumnya. Timer gagal berarti IF=0, sehingga HLT
tidak pernah dieksekusi.

### Check-and-sleep

```c
uint64_t flags = irq_save();          /* cli, simpan RFLAGS */
if (!idle_decide(if_was, timer_running(), kwork_pending(), 0)) {
    irq_restore(flags);               /* tidak tidur, IF dipulihkan */
    return 0;
}
__asm__ volatile("sti; hlt" ::: "memory");
irq_restore(flags);                   /* flags.IF = 1 */
```

`cli` menutup celah bagi ISR untuk mengubah state antara pemeriksaan dan
tidur. `sti; hlt` dieksekusi berurutan tanpa instruksi di antaranya: STI punya
jendela bayangan satu instruksi, jadi interrupt yang datang tepat setelahnya
belum dilayani saat HLT berjalan dan langsung membangkitkan CPU. Tidak ada
pola "periksa, buka interrupt, tidur" yang dapat kehilangan wakeup.

### Penghitung diagnostik

| Penghitung | Satuan | Arti |
|---|---|---|
| `idle_hlt_count` | event | berapa kali `hlt` benar-benar dieksekusi |
| `idle_wakeup_count` | event | berapa kali `hlt` selesai; selalu sama dengan `hlt_count` |
| `idle_poll_fallback_count` | iterasi | loop tidak tidur karena timer tidak berjalan |
| `idle_if_invalid_count` | iterasi | loop tidak tidur karena timer berjalan tetapi IF tidak memenuhi syarat (anomali) |

Dua penghitung terakhir dihitung **per iterasi loop**, bukan per event: nilainya
bertambah setiap loop memutuskan untuk tidak tidur, sehingga jauh lebih besar
daripada jumlah tick.

Perintah `idle` mencetak penghitung itu beserta keputusan saat ini
(`idle_can_hlt`). Boot dump juga mencetak blok `-- idle --` sebelum loop
dimulai, sehingga terlihat apakah syarat HLT terpenuhi di platform tersebut.

## N7.6b.1: model task, stack, dan initial context

Fondasi task management. **Belum ada scheduler, ready queue, context switch,
yield, atau eksekusi task** — tidak ada task yang pernah berjalan pada
milestone ini.

### TCB dan task ID

TCB disimpan di array statis `g_tasks[32]`; tidak ada alokasi heap untuk
metadata. State: `UNUSED`, `READY`, `RUNNING`, `TERMINATED`, dan `BLOCKED`
(reserved, belum dipakai).

| Field | Isi |
|---|---|
| `state` | state task |
| `generation` | penghitung pemakaian slot |
| `id` | `(generation << 8) \| slot` |
| `name[16]` | salinan nama, selalu NUL-terminated |
| `entry`, `context` | fungsi masuk dan pointer opaque milik pemanggil |
| `stack_alloc`, `stack_alloc_size` | awal alokasi (canary) dan ukuran total |
| `stack_top`, `stack_size` | alamat tertinggi (16-aligned) dan ukuran efektif |
| `canary` | nilai canary task ini |
| `ctx` | `wos_task_context_t` |

ID 0 tidak pernah valid dan berarti "tidak ada task". Generation 56 bit
(maksimum `0x00FFFFFFFFFFFFFF`) bertambah setiap slot dipakai ulang, sehingga
ID lama tidak pernah cocok lagi dengan task baru (`slot_by_id` membandingkan
ID penuh, bukan hanya nomor slot).

Generation **tidak pernah wraparound**. Slot yang mencapai generation
maksimum lalu dilepas akan **dipensiunkan permanen** (`retired`): tidak dipilih
lagi oleh `task_create()`, tidak dihidupkan kembali oleh `task_init()`, dan ID
lamanya tetap tidak valid. Slot lain yang belum pensiun tetap dapat dipakai
ulang seperti biasa. Jumlah slot pensiun terlihat di `task_retired`.

Bootstrap/idle bukan task: `task_current_id()` mengembalikan 0 selama tidak
ada task berstatus `RUNNING`.

### Stack

| Batas | Nilai | Alasan |
|---|---|---|
| default | 16 KiB | cukup untuk task kernel yang memakai printf/heap |
| minimum | 4 KiB | canary 16 B + frame ABI + beberapa frame pemanggilan |
| maksimum | 32 KiB | 32 task x 32 KiB = 1 MiB = setengah heap 2 MiB |

Ukuran 0 berarti default. Nilai di luar rentang ditolak **sebelum** penambahan
apa pun, jadi tidak ada overflow aritmetika.

`stack_size` yang diminta dibulatkan **ke atas** ke kelipatan 16; angka itulah
yang disimpan di TCB dan dilaporkan `task_get_info()` sebagai ukuran efektif:

| Diminta | Efektif |
|---|---|
| 4096 | 4096 |
| 4097 | 4112 |
| 4100 | 4112 |
| 16001 | 16016 |
| 32767 | 32768 |
| 32769 | ditolak (di atas MAX) |

Karena MAX (32768) kelipatan 16, pembulatan tidak pernah melewati MAX. Stack
dialokasikan lewat `kmalloc()` (bukan PMM) sebesar `canary + ukuran efektif`,
lalu:

```
alloc (16-aligned)          top = align_down(alloc + total, 16)
+----------------+-----------------------------+
| canary 2 word  |  stack (tumbuh ke bawah)    |
+----------------+-----------------------------+
                  ^ stack_alloc + 16            ^ stack_top
```

`stack_top - (stack_alloc + 16) == ukuran efektif` tepat, sehingga pembulatan
alignment tidak mempersempit stack. Bila allocator tidak memberi alignment
16 byte, permintaan ditolak — bukan diam-diam diperkecil.

Kegagalan (slot penuh atau alokasi gagal) membebaskan stack dan
mengembalikan slot ke `UNUSED`; tidak ada task setengah jadi yang terlihat
karena `state` baru berubah ke `READY` setelah semua field siap.

### Canary

Dua word di awal alokasi, nilainya `seed ^ (slot+1) << 32 ^ generation`
sehingga berbeda antar task dan antar pemakaian slot. `task_stack_ok(id)`
membaca tepat dua word itu — tidak pernah melewati alokasi.

Canary hanya mendeteksi kerusakan yang **mencapai** area canary, yaitu
overflow yang cukup dalam. Canary bukan proteksi terhadap semua overflow, dan
milestone ini tidak menambahkan guard page lewat VMM.

### Initial context

```c
typedef struct {
    uint64_t r15, r14, r13, r12, rbx, rbp;  /* offset 0..40 */
    uint64_t rsp;                            /* 48 */
    uint64_t rip;                            /* 56 */
    uint64_t rflags;                         /* 64 */
    uint64_t rdi;                            /* 72 — argumen entry */
} wos_task_context_t;                        /* 80 byte, tanpa padding */
```

- `r15..rbp = 0` eksplisit, `rflags = 0x202` (IF=1), `rip = entry`,
  `rdi = context`.
- `rsp = stack_top - 8` dan `stack_top % 16 == 0`, sehingga entry melihat
  `rsp % 16 == 8` persis seperti setelah `call` (ABI System V).
- Slot return address di `[rsp]` diisi 0 sebagai placeholder. N7.6b.2 wajib
  menggantinya dengan trampoline exit sebelum task pertama dijalankan.

Desain yang dipilih: context eksplisit di TCB, bukan frame palsu di stack.
Switch nanti cukup menyimpan/memulihkan 10 field 8-byte lalu `jmp` ke `rip`;
tidak ada padding tersembunyi dan seluruh isi context dapat diperiksa dari
host test. Alternatif "push register ke stack lalu tukar rsp" lebih ringkas
di assembly tetapi menyembunyikan state di dalam stack task, sehingga lebih
sulit diaudit dan diuji.

### API

```c
int          task_init(void);
wos_task_id_t task_create(const char *name, wos_task_entry_t entry,
                          void *context, uint32_t stack_size);
int          task_release(wos_task_id_t id);
wos_task_id_t task_current_id(void);
int          task_stack_ok(wos_task_id_t id);
void         task_get_stats(wos_task_stats_t *out);
int          task_get_info(wos_task_id_t id, wos_task_info_t *out);
```

`task_release()` adalah primitif pengelolaan slot (membebaskan stack dan
menandai slot `UNUSED`), bukan task exit: tidak ada perpindahan context.

## N7.6b.2: context switch, entry trampoline, dan task exit

Fondasi agar sebuah task benar-benar berjalan di stack-nya sendiri lalu
berakhir dengan aman. **Belum ada scheduler**: tidak ada pemilihan task
berikutnya, round-robin, yield, atau preemption.

### Context switch

`kernel/src/task_switch.S`:

```asm
task_switch:                      ; rdi = from, rsi = to
    cli                           ; 1. interrupt mati selama switch
    movl $1, task_switch_guard(%rip)
    mov %r15, 0(%rdi) ... mov %rbp, 40(%rdi)
    mov %rsp, 48(%rdi)
    lea .Lresume(%rip), %rax ; mov %rax, 56(%rdi)
    pushfq ; popq %rax ; mov %rax, 64(%rdi)
    movq $0, 72(%rdi)             ; rdi caller-saved

    mov 0(%rsi), %r15 ... mov 40(%rsi), %rbp
    mov 64(%rsi), %rax
    btrq $9, %rax                 ; 2. RFLAGS tanpa IF
    pushq %rax ; popfq            ;    masih di stack LAMA
    mov 72(%rsi), %rdi
    mov 48(%rsi), %rsp            ; 3. tukar stack
    mov 56(%rsi), %rax
    movl $0, task_switch_guard(%rip)
    sti                           ; 4. buka interrupt paling akhir
    jmp *%rax                     ;    shadow STI menutup jendela
.Lresume:
    ret
```

Urutannya disengaja:

1. `cli` adalah instruksi pertama, jadi tidak ada interrupt maskable yang
   dapat berjalan di atas context yang setengah dipulihkan.
2. RFLAGS tujuan dipulihkan **sebelum** rsp ditukar dan dengan bit IF
   dibersihkan (`btrq $9`). `pushq/popfq` karenanya memakai stack lama yang
   masih valid — tidak ada penulisan ke red zone context tujuan.
3. rsp dan rip tujuan dipasang setelah seluruh register pulih.
4. `sti` baru dijalankan setelah context tujuan utuh. Jendela bayangan STI
   menunda pengenalan interrupt sampai setelah `jmp`, sehingga interrupt
   pertama sudah berjalan di atas context yang lengkap.

Konsekuensi: IF selalu 1 setelah switch. Invarian kernel: setiap context task
dibuat dengan IF=1 dan switch hanya dipanggil dari normal context dengan IF=1
(diperiksa `task_run_once()` dan `task_exit()`).

- Hanya register callee-saved ABI yang disimpan; sisanya caller-saved.
- Context yang dilanjutkan kembali ke `.Lresume` lalu `ret` ke pemanggil.
- Offset dijaga `_Static_assert` di `task.c`; struktur 80 byte tanpa padding.

Context switch hanya dari normal context dengan IF=1: `task_run_once()` dan
`task_exit()` menolak konteks interrupt dan IF=0.

### Entry trampoline

Initial `rip` sekarang menunjuk `task_entry_trampoline`, bukan entry function:

```c
static void task_entry_trampoline(void *context)
{
    task_slot_t *t = slot_by_id(task_current_id());
    t->entry(context);      /* entry function biasa */
    task_exit();            /* noreturn */
}
```

Trampoline masuk lewat `jmp` dengan `rsp % 16 == 8` (state pasca-`call`), jadi
memanggil `entry` memenuhi ABI tanpa penyesuaian. Slot `[rsp]` masih 0 tetapi
tidak pernah di-pop; tidak ada jalur normal yang `ret` ke alamat nol.

### Lifecycle

```
READY --task_run_once()--> RUNNING --entry selesai--> task_exit()
      --> TERMINATED --task_reap() dari bootstrap--> UNUSED (generation tetap)
```

`task_exit()` menandai `TERMINATED` lalu berpindah ke bootstrap. Stack **tidak**
dibebaskan di sana: CPU masih memakainya. `task_reap()` dipanggil dari bootstrap
(loop utama), memvalidasi canary, membebaskan stack, dan mengembalikan slot ke
`UNUSED` — sekali saja, karena slot yang sudah `UNUSED` tidak ditemukan lagi.

### FPU/SSE/AVX

Context switch **tidak** menyimpan state FPU/SIMD. Audit:

- tidak ada `float`/`double` di sumber kernel;
- build lama tidak menghasilkan satu pun instruksi `%xmm` (diperiksa dengan
  `objdump` pada `KERNEL.ELF`);
- build sekarang memakai `-mgeneral-regs-only`, sehingga compiler tidak dapat
  menghasilkan instruksi x87/SSE/AVX.

Konsekuensinya: task **tidak** memiliki isolasi FPU/SIMD. Task yang memakai
FP/vektor akan merusak state context lain. Kebijakan: task tidak boleh memakai
FP/SIMD sampai ada desain penyimpanan state terpisah.

### Hasil runtime

Boot menjalankan dua task 4 KiB, masing-masing: masuk trampoline, memanggil
entry (yang memanggil helper C), lalu `task_exit()` dan di-reap bootstrap.

```
task_created = 4          task_exited = 2          task_reaped = 2
task_selftest_runs = 2    task_selftest_ctx_ok = 1
task_selftest_in_task_stack = 1   task_selftest_boot_intact = 1
task_selftest_canary_ok = 1       task_selftest_terminated = 1
task_selftest_stack_at_exit = 4112  (belum dibebaskan saat exit)
task_selftest_id_changed = 1
task_selftest_stack_addr = 0xffffffff88000ff8   (heap)
task_selftest_boot_addr  = 0xffffffff800b7d00   (stack kernel)
```

### Pengerasan N7.6b.2.1

| Uji | Bukti runtime |
|---|---|
| V01 tidak ada interrupt di tengah switch | `task_switch_guard` dinaikkan setelah `cli` dan diturunkan sebelum `sti`; ISR membacanya. Boot normal: `task_switch_violations = 0` untuk 28 switch (4 self-test + 24 demo scheduler) |
| detektor V01 benar-benar bekerja | build `-DWOS_FAULT_SWITCH_WINDOW` sengaja membuka jendela IF=1 → `violations > 0` |
| cakupan observer V01 | **timer-only by design**: jendela switch berjalan dengan IF=0, jadi hanya interrupt yang (keliru) diizinkan masuk yang dapat melihat guard; timer 100 Hz adalah pengamat dengan laju tertinggi. IRQ1 tidak menambah kemampuan deteksi dan tidak dipasangi observer |
| V02 interrupt aktif setelah switch | `task_selftest_task_if = 1`, `task_selftest_boot_if = 1` |
| V03 alignment di pintu trampoline | `task_switch_trampoline_rsp = 0x…28` (%16 == 8) |
| V04 alignment saat entry memanggil C | `task_switch_entry_rsp = 0x…e8` (%16 == 8) |
| V06 exit dari bootstrap ditolak | build `-DWOS_FAULT_TASK_EXIT_BOOT` → panic `task_exit dari konteks tidak valid`, exit 65, tanpa BOOTOK |

## N7.6b.3: scheduler cooperative round-robin

Task kini benar-benar bergantian. Bootstrap tetap menjadi satu-satunya titik
koordinasi: task tidak pernah berpindah langsung ke task lain.

### Ready queue

Ring buffer statis berisi ID task, kapasitas 32, FIFO.

| Invariant | Penjaga |
|---|---|
| hanya task READY yang berada di queue | `rq_push` dipanggil saat create/yield; `rq_pop` memvalidasi state |
| satu task paling banyak satu entri | flag `slot->queued` |
| RUNNING/TERMINATED/UNUSED tidak pernah masuk | transisi state di `task_yield`/`task_exit`/`task_release` |
| entri basi tidak menjalankan task lama | `rq_pop` membandingkan ID penuh (termasuk generation) dan melewati entri yang tidak cocok |
| queue penuh aman | `rq_push` mengembalikan 0; pembuatan task dibatalkan seluruhnya |
| queue kosong tanpa panic | `rq_pop` mengembalikan 0, bootstrap tetap berjalan |

`task_release()` menghapus ID dari queue sebelum membebaskan slot, sehingga
tidak ada entri basi yang tertinggal.

### `task_yield()`

Hanya sah dari task RUNNING, bukan ISR, dan hanya saat IF=1. Task dipindah ke
**belakang** queue, lalu berpindah ke bootstrap. Bila tidak ada task READY
lain, yield menjadi no-op yang aman (tanpa context switch).

### Dispatch

`task_dispatch()` hanya berjalan di bootstrap:

1. ambil satu task READY (FIFO),
2. tandai RUNNING, switch ke task,
3. task berjalan sampai `task_yield()` atau `task_exit()`,
4. kontrol kembali ke bootstrap; bila task TERMINATED, langsung di-reap.

Loop kernel menjalankan **satu slice per iterasi**:

```c
shell_task();
kwork_run(8);
if (!task_dispatch()) {          /* ada task? jalankan satu slice */
    if (!idle_step()) pause;     /* tidak ada task: idle/HLT seperti N7.6a */
}
```

Dengan begitu work queue dan input tetap mendapat giliran di antara slice, dan
HLT hanya dipakai ketika benar-benar tidak ada task siap.

### Demo runtime

Boot menjalankan tiga task, masing-masing tiga iterasi dengan `task_yield()`.
Baris berikut berasal dari task yang benar-benar dieksekusi:

```
[task] A1
[task] B1
[task] C1
[task] A2
[task] B2
[task] C2
[task] A3
[task] B3
[task] C3
```

```
task_demo_ok = 1        task_demo_slices = 12     task_yields = 9
task_demo_ran_a = 3     task_demo_ran_b = 3       task_demo_ran_c = 3
task_demo_callee_saved = 1     task_queued = 0
task_created = 7        task_exited = 5           task_reaped = 5
```

## N7.6b.4: hardening lifecycle scheduler

Audit dan penguatan siklus hidup task; tidak ada fitur scheduler baru.

### Invariant lifecycle

| Transisi | Jalur satu-satunya |
|---|---|
| UNUSED → READY | `task_create()` (slot + stack + canary + context siap, lalu enqueue) |
| READY → RUNNING | `rq_pop()` — bersamaan dengan pengeluaran dari queue |
| RUNNING → READY | `task_yield()` (masuk belakang FIFO) |
| RUNNING → TERMINATED | `task_exit()` (tidak pernah kembali READY) |
| TERMINATED → UNUSED | `task_reap()` dari bootstrap |

`BLOCKED` tetap reserved dan tidak pernah dipakai.

Invariant yang dijaga:

- task `READY` selalu berada di queue (transisi ke `RUNNING` terjadi saat pop,
  sehingga tidak ada jendela "READY tapi tidak antre");
- task `RUNNING` dan `TERMINATED` tidak pernah berada di queue;
- slot `UNUSED` tidak memiliki stack;
- task `READY`/`RUNNING` memiliki stack dan ukuran dalam batas;
- satu task paling banyak satu entri queue;
- ID lama tidak pernah cocok dengan slot yang sudah dipakai ulang.

`task_check_invariants()` memeriksa semuanya dan mengembalikan kode
pelanggaran (0 = konsisten). Dipanggil setelah demo saat boot (`task_invariants
= 0`) dan ribuan kali di stress test host. Tidak untuk dipanggil dari ISR.

### Pembuatan task saat scheduler aktif

- Dari bootstrap maupun dari dalam task `RUNNING`: keduanya didukung. Task baru
  masuk **belakang** FIFO dan tidak menggantikan task yang sedang berjalan.
- Dari ISR: ditolak.
- Queue penuh atau alokasi gagal: pembuatan dibatalkan seluruhnya (slot
  kembali `UNUSED`, stack dibebaskan, tidak ada entri queue).

### Queue penuh dan kosong

- Penuh: `rq_push` menolak; dengan 32 slot kondisi ini hanya mungkin bila
  seluruh slot terpakai, dan pembuatan task memang sudah gagal lebih dulu.
- Kosong: `rq_pop` mengembalikan 0; bootstrap tetap berjalan dan kembali ke
  loop idle. Tidak ada panic dan tidak ada busy-loop tambahan.
- Entri basi (state berubah di luar jalur normal) dilewati saat pop dan tidak
  pernah menjalankan task lama.

### Reclamation

Hanya dari bootstrap (`task_current_id() == 0`). Canary divalidasi sebelum
`free`; kegagalan canary tetap membebaskan memori (milik kernel) dan dihitung
di `canary_failures`. Slot menjadi `UNUSED` sebelum `free`, sehingga reap
berulang tidak membebaskan dua kali.

### Pengerasan N7.6b.4.1

`task_run_once()` dipakai dua jalur: dispatcher (task sudah dikeluarkan
`rq_pop()`) dan self-test (task masih di queue karena `task_create()`
langsung meng-enqueue). Jalur kedua meninggalkan task berstatus `RUNNING`
sekaligus antre, dan setelah `task_exit()` menjadi `TERMINATED` di queue
sampai di-reap; `task_yield()` dari task seperti itu juga ditolak karena
`rq_push()` menganggapnya duplikat.

Perbaikan dilakukan di `task_run_once()` — bukan di self-test — karena
primitive itu harus konsisten untuk pemanggil mana pun:

```c
if (t->queued) {          /* jalur langsung tanpa rq_pop */
    rq_remove(id);
    t->queued = 0;
}
t->state = WOS_TASK_RUNNING;
```

Pada jalur dispatcher blok ini tidak berefek (`queued` sudah 0). Self-test
kini juga membuktikan yield dari task yang dimulai lewat `run_once()`:
slice pertama berakhir di `task_yield()`, task kembali `READY` dan antre,
lalu dispatcher melanjutkannya tepat setelah yield sampai `task_exit()`.

### Hasil stress test

- 40 siklus × 8 task = 320 pembuatan/penghapusan, dua putaran yield + satu
  putaran exit per siklus.
- `task_check_invariants()` dipanggil 960 kali selama stress: selalu 0.
- `stack_bytes` dan `live_bytes` kembali ke nilai awal setiap siklus; tidak ada
  kebocoran heap.
- Setelah stress: `used = 0`, `queued = 0`, `created = reaped = 320`.

## N7.6c.2: kontrak callback work queue dan scheduler

Callback work queue berjalan di normal context (IF=1, bukan ISR, bukan task),
tetapi **bukan** bootstrap: ia berjalan di tengah `kwork_run()`. Karena itu
kontraknya dibatasi dan sekarang ditegakkan, bukan hanya didokumentasikan.

| Operasi | Dari callback | Alasan |
|---|---|---|
| `task_create()` | **boleh** | task baru masuk ready queue normal dan dijalankan dispatch berikutnya |
| `task_dispatch()` | ditolak | akan menjalankan task di tengah worker |
| `task_run_once()` | ditolak | idem, termasuk melewati ready queue |
| `task_yield()` | ditolak | `g_in_task == 0`, callback bukan task |
| `task_exit()` | panic | `task_current_id() == 0`, bukan task RUNNING |
| `task_reap()` | ditolak | callback bukan bootstrap; stack task TERMINATED tidak boleh dibebaskan dari sini |

Penegakannya:

```c
/* kwork.c */
int kwork_in_callback(void) { return g_worker_active ? 1 : 0; }

/* task.c — task_dispatch(), task_run_once(), dan task_reap() */
if (kwork_in_callback())
    return 0;
```

Guard diperiksa **sebelum** dequeue, perubahan state, perubahan metadata slot,
atau context switch, sehingga penolakan tidak meninggalkan efek samping apa
pun — termasuk pada `task_reap()`: tidak ada slot yang di-`memset`, tidak ada
`g_reaped`/`g_stack_bytes` yang bergerak, dan tidak ada `kfree()`. Setelah
`kwork_run()` selesai, accessor kembali 0 dan dispatch serta reclamation normal
bekerja seperti biasa.

Kepemilikan tetap: shell/input, work queue, dispatch, reclamation, dan
idle/HLT semuanya dijalankan bootstrap.

## N7.6c.3: deferred work → task

Integrasi ini tidak menambah scheduler kedua. Yang dipakai adalah jalur yang
sudah ada, dan pembagian perannya tetap:

```
kwork_schedule()            produsen (boleh ISR / konteks kernel)
      ↓  entri FIFO statis
kwork_run()                 worker: konteks normal, tanpa lock, IF=1
      ↓  callback
task_create()               satu-satunya operasi task yang diizinkan
      ↓  READY + antre
task_dispatch()             bootstrap, satu slice per panggilan
      ↓
task_yield() / task_exit()  lifecycle scheduler yang sudah ada
      ↓
task_reap()                 bootstrap, setelah task berakhir
```

Aturannya:

- Callback **boleh** `task_create()`; task baru masuk ready queue normal.
- Callback **tidak** menjalankan task: `task_dispatch()`, `task_run_once()`,
  `task_yield()`, `task_exit()`, dan `task_reap()` ditolak oleh implementasi
  (N7.6c.2/N7.6c.2.1), bukan hanya oleh konvensi.
- Bootstrap tetap pemilik dispatch dan reclamation.
- Satu iterasi main loop tetap menjalankan **maksimal satu** task slice
  (`if (!task_dispatch())`), jadi callback tidak pernah menambah slice.

Bukti runtime (`task_demo_deferred()` di `main.c`, dijalankan setelah dump boot
supaya snapshot "belum ada callback sebelum loop utama" tetap sah):

```
[kwork] deferred: callback mulai
[kwork] deferred: callback selesai, 2 task READY
[task] D1
[task] E1
[task] D2
[task] E2
```

Callback selesai lebih dulu — dua task masih READY dan `def_callback_ran_at_end = 0`.
Setelah itu bootstrap menjalankan 6 slice (D/E masing-masing 2 yield + 1 exit),
lalu `def_reaped = 2`, `def_queued_after = 0`, `def_used_after = 0`,
`def_stack_bytes_after = 0`, `def_invariants = 0`.

Heap diukur di tiga titik: `def_heap_before` (0), `def_heap_peak` (0x2020 =
2 × 4112 byte stack saat callback berjalan), dan `def_heap_after` (0). Jadi
reclamation benar-benar mengembalikan seluruh alokasi stack.

## N7.6c.4: input event untuk task

Model delivery: **fan-out di sisi produsen**, bukan konsumen.

```
IRQ1 / input_poll  →  decoder  →  g_queue (input service)
                                    ├── shell_task() → linein → command   (tetap)
                                    └── task_input_push() → antrean tap  (salinan)
                                                              ↓
                                                    task_poll_input() (dari task)
```

Alasannya: shell menguras `g_queue` setiap iterasi loop. Kalau task ikut
membaca queue yang sama, ia akan mencuri event dari shell, dan kalau tap
dipasang di sisi konsumen, event hanya sampai ke task ketika shell kebetulan
memintanya. Dengan menyalin di titik produksi, kedua konsumen melihat event
yang sama, shell tidak berubah sama sekali, dan event tetap tersimpan saat
tidak ada task yang berjalan.

### API

| Fungsi | Konteks | Kontrak |
|---|---|---|
| `task_input_push(const wos_task_input_t *ev)` | ISR atau konteks kernel | menyalin event ke antrean tap; tanpa alokasi, aman dari ISR |
| `task_poll_input(wos_task_input_t *out)` | **hanya task** | non-blocking; 1 = event diambil, 0 = kosong atau konteks ditolak |
| `task_input_pending()` / `_delivered()` / `_dropped()` | konteks kernel | snapshot penghitung |

`task_poll_input()` menolak (mengembalikan 0 **tanpa** mengonsumsi event) bila
dipanggil dari ISR, dari bootstrap (`task_current_id() == 0`), dari callback
work queue, atau bila `out` NULL.

Event yang disampaikan:

```c
typedef struct {
    uint16_t key;    /* WOS_KEY_* */
    char ch;         /* 0 bila tombol tidak menghasilkan karakter */
    uint8_t mods;    /* WOS_MOD_* saat event terjadi */
    uint8_t pressed; /* 1 = make, 0 = break */
} wos_task_input_t;
```

### Kepemilikan dan backlog

- Antrean input task adalah **satu antrean global**, bukan antrean per-task.
  Tidak ada salinan di TCB dan tidak ada reservasi per task.
- `task_poll_input()` mengambil **satu** event secara FIFO. Setiap event hanya
  dikonsumsi oleh **satu** task — tidak ada broadcast.
- Bila beberapa task melakukan polling, event menjadi milik task yang lebih
  dahulu melakukan pop. Task yang yield di tengah pemrosesan dapat kehilangan
  sisa event ke task lain.
- Antrean **tidak di-reset** saat task dibuat, jadi task baru dapat menerima
  event yang sudah masuk sebelum task tersebut ada. Isi antrean berarti
  "hingga 32 event yang masih tersimpan".
- Event yang sama juga diterima shell lewat antrean input shell. Itu
  konsekuensi fan-out di sisi produsen, bukan broadcast di dalam antrean task:
  shell dan task membaca dua antrean berbeda.

### Kapasitas dan overflow

- Kapasitas tetap **32 event**, alokasi statis, FIFO.
- Penuh → event **baru** dibuang dan dihitung di `task_input_dropped()`; event
  lama yang belum dikonsumsi tetap dipertahankan (drop-newest). Antrean tidak
  bergeser ke event yang lebih baru: selama isinya belum dikuras, ketikan
  berikutnya ikut dibuang. Satu tombol menghasilkan dua event (make + break),
  jadi 32 slot menampung 16 tombol yang belum dikonsumsi.
- Shell tidak terpengaruh overflow ini: antrean shell punya kapasitas dan
  penghitungnya sendiri (64), dan tetap dilaporkan seperti baseline.

### Hubungan dengan shell

Shell tetap konsumen utama dan tidak berubah: `shell_task()` masih memanggil
`input_get()` dan `linein_feed()` seperti sebelumnya. Task tidak pernah
memanggil `input_get()`, jadi tidak ada event yang dicuri.

Perintah `inputtask` adalah **demo/diagnostik** untuk menguji API input task —
bukan mekanisme input utama kernel dan bukan jalur yang dipakai shell. Perintah
ini hanya membuat satu task pembaca; task itu membaca salinan dari antrean tap,
mencetak event, lalu keluar dan direap bootstrap.

Contoh keluaran sesi QMP (kernel tanpa hook exit):

```
[input-task] stat used=0 stack_bytes=0 reaped=9 pending=19 dropped=0
[input-task] dibuat
[input-task] #1 key=28 ch=i mods=0 down=1
[input-task] #2 key=28 ch=. mods=0 down=0
...
[input-task] selesai: 20 event
```

`ch=.` adalah event break (tombol dilepas) yang tidak menghasilkan karakter.

## N7.7.2: wait queue dan blocking

Fondasi sinkronisasi: task dapat menidurkan diri (BLOCKED) dan dibangunkan
oleh task lain atau oleh ISR. Belum ada mutex/semaphore/event — hanya
primitifnya.

```
task_wait_on(wq, pred)         task RUNNING
      │ cli                        │
      │ pred true?  ─── ya ───────►│ return 1 (tidak tidur)
      │ tidak                      │
      │ tautkan ke wq + BLOCKED    │
      │ task_switch_blocked()      │  IF=0 -> bootstrap (IF=1)
      ▼                            │
   BLOCKED ──task_wake()──► READY ─┘  bootstrap dispatch
```

### API

| Fungsi | Konteks | Kontrak |
|---|---|---|
| `wos_waitq_init(wq)` | ISR/bootstrap/task | 1 = aktif; 0 = NULL, masih ada waiter, atau pensiun |
| `task_block_on(wq)` | **task** (IF=1) | 1 = tidur lalu bangun; 0 = konteks salah → tidak pernah tidur |
| `task_wait_on(wq, pred, arg)` | **task** (IF=1) | 1 = predikat benar; loop mengevaluasi ulang setelah setiap resume |
| `task_wake(id)` | semua konteks | 1 = BLOCKED→READY; 0 = ID basi / bukan BLOCKED |
| `task_wake_one(wq)` | semua konteks | 1 = waiter terdepan bangun |
| `task_wake_all(wq)` | semua konteks | jumlah waiter yang bangun |

Predikat dijalankan **di dalam critical section**, wajib murni dan idempoten:
tidak mengubah state resource, tidak mengalokasi, tidak memblokir. Wake bukan
jaminan kondisi terpenuhi — `task_wait_on()` selalu mengevaluasi ulang.

Nilai `0` dari `task_wait_on()` berarti task **tidak pernah tidur**: konteks
tidak didukung, `wq`/`pred` NULL, atau queue sudah dipensiunkan.

### Kebijakan `task_release()` dan batas invariant

`task_release()` melepas waiter dari rantai **berdasarkan indeks slot**, tanpa
memvalidasi ulang `magic`/`serial` queue, lalu baru membersihkan TCB. Alasannya:
release adalah jalur pembersihan, dan serial hanya dapat berubah saat masih ada
waiter melalui korupsi memori. Dengan mencari slot di rantai, release tetap
membersihkan tanpa meninggalkan waiter yatim; rantai yang benar-benar rusak
berhenti di `wq_corrupt()` (panic), bukan menulis di luar array. Konsekuensinya,
mismatch identitas pada jalur ini tidak dilaporkan sebagai korupsi — berbeda
dari `task_wake*()`.

`task_check_invariants()` memvalidasi entri yang **terdaftar** di rantai
(kode 16–20) dan hubungan BLOCKED ↔ queue (kode 17), tetapi tidak menjamin
deteksi setiap orphan yang sudah tidak terdaftar bila `count` kebetulan tetap
cocok dengan panjang rantai. Kondisi itu hanya mungkin lewat korupsi memori.

### Lifecycle queue

| Keadaan | `magic` | `serial` | `init` |
|---|---|---|---|
| Belum init | 0 | 0 | diterima → aktif, serial 1 |
| Aktif | `WOS_WAITQ_MAGIC` | ≥1 | `count == 0` → serial++; `count > 0` → tolak |
| Pensiun | `WOS_WAITQ_DEAD` | maksimum | **tolak permanen** |

Serial `uint32_t` tidak pernah wrap: mencapai `WOS_WAITQ_SERIAL_MAX`
memensiunkan queue. Objek statis memakai `WOS_WAITQ_INIT`; objek otomatis
wajib di-zero-initialize lalu `wos_waitq_init()`.

### Urutan wake dan invariant

`unlink wait queue → rq_push → state = READY`, semuanya dalam satu `cli`.
Kegagalan `rq_push` dianggap korupsi (panic), bukan rollback yang mengubah
FIFO. Wake ganda adalah no-op.

Sebelum menautkan waiter baru, `wq_append_locked()` memvalidasi `head`/`tail`
terhadap `WOS_TASK_MAX`, menolak indeks nol pada queue non-kosong, lalu
memeriksa seluruh rantai (panjang == `count`, tanpa duplikat, identitas waiter
cocok, `tail` menunjuk waiter terakhir). Struktur yang tidak konsisten berhenti
di panic sebelum ada mutasi — bukan menimpa `head` dan meninggalkan waiter
yatim.

Invariant baru: 16 waiter valid, 17 BLOCKED ⟺ punya wait queue (dan tidak
antre), 18 `count` == panjang rantai, 19 tanpa duplikat, 20 `wq_next`/`magic`
sah.

### Idle/HLT

`idle_step()` memeriksa `task_ready_count()` **di dalam** critical section
sebelum `sti; hlt`. Wake yang terjadi setelah `task_dispatch()` mengembalikan
0 tetapi sebelum tidur terlihat oleh pemeriksaan itu; wake setelah `sti`
membangunkan HLT lewat interrupt tertunda.

### Bukti runtime

```
-- block/wake --
blk_simple_blocks = 1        blk_simple_if_after = 1
blk_reblock_ran = 1          blk_isr_wake_state = 1
blk_isr_ran = 1              blk_isr_if_after = 1
blk_blocks_total = 4         blk_hlt_during_block = 1
blk_invariants = 0           blk_wq_corruption = 0
blk_switch_contract_errors = 0   blk_ok = 1
```

Demo dijalankan setelah dump boot, sehingga snapshot N7.6 (created 9, reaped 7,
yields 10, switch 34) tetap sah pada titik cetaknya.

## N7.7.3.2: mutex dan counting semaphore

Dibangun di atas wait queue N7.7.2 tanpa mengubahnya. Fast path memakai satu
critical section; jalur menunggu memakai `task_wait_on()` yang mengevaluasi
predikat di dalam critical section yang sama dengan transisi BLOCKED.

### API

| Fungsi | Konteks | Ringkas |
|---|---|---|
| `wos_mutex_init` / `wos_sem_init` | **bootstrap/task** (bukan ISR/callback) | 1 = siap |
| `wos_mutex_try_lock` / `wos_mutex_lock` | **task saja** | 1 = didapat; `lock` menunggu tanpa batas |
| `wos_mutex_unlock` | **task, owner** | 1 = dilepas + satu waiter dibangunkan |
| `wos_sem_try_wait` / `wos_sem_wait` | **task saja** | 1 = token diambil |
| `wos_sem_post` | **ISR/bootstrap/callback/task** | 1 = token ditambah |

`wos_mutex_audit()` / `wos_sem_audit()` mengembalikan 0 bila sehat,
`WOS_SYNC_AUDIT_CTX` (-1) bila dipanggil dari ISR, dan kode >0 bila ada temuan.
Audit bersifat **best-effort**, bukan snapshot atomik: bagian owner/count
dibaca dalam satu critical section, bagian queue diperiksa setelahnya.

### Aturan perilaku

- **Non-recursive.** `lock`/`try_lock` saat `owner == current` mengembalikan 0
  tanpa menunggu (self-lock ditolak, bukan deadlock).
- **Tanpa ownership handoff.** `unlock` mengosongkan owner lalu membangunkan
  satu waiter; waiter bersaing lagi seperti task lain.
- **Owner adalah `wos_task_id_t`** (bergeneration); ID 0 tidak pernah menjadi
  owner. Unlock non-owner dan double unlock mengembalikan 0.
- **Task tidak boleh `task_exit()` saat memegang mutex.** Tidak ada cleanup
  otomatis; mutex akan terkunci selamanya.
- **Semaphore**: `0 <= count <= max`; binary = `max == 1`. Setiap `post` yang
  berhasil memanggil `task_wake_one()` (no-op bila kosong) — bukan hanya pada
  transisi 0→1. Overflow (`count == max`) mengembalikan 0, `count` tetap, dan
  `overflows` bertambah.
- **Konservasi token**: `initial + posts - waits == count` selama tidak ada
  re-init; diuji dengan nilai terbatas, bukan sebagai invariant tanpa batas.

### Lifecycle objek

- Objek statis/tertanam; hidup selama ada waiter.
- Re-init hanya bila objek tidak aktif: mutex menolak bila `owner != 0` atau
  masih ada waiter; semaphore menolak bila `count != 0` atau masih ada waiter.
- Queue yang **pensiun** (serial mencapai maksimum) tidak dihidupkan kembali.
  Operasi fast path tetap berhasil (tidak menyentuh queue), operasi yang harus
  memblokir mengembalikan 0.

### Bukti runtime

```
-- sync (mutex + semaphore) --
sync_init_ok = 1             sync_skipped = 0
sync_mutex_total = 12        sync_mutex_locks = 12
sync_mutex_contention = 2    sync_sem_consumed = 4
sync_sem_left = 0            sync_sem_posts = 4
sync_isr_post_state = 1      sync_isr_ran = 1
sync_waiter_blocked = 1      sync_hlt_ok = 1
sync_invariants = 0          sync_ok = 1
```

Waiter dipastikan BLOCKED sebelum ISR di-arm, dan ISR di-arm untuk dua tick ke
depan sehingga minimal satu HLT terjadi sebelum post — `sync_hlt_ok` karena itu
deterministik, bukan bergantung timing. Pada build `tcal` (IF tidak tersedia)
demo ditandai `sync_skipped = 1` dan `sync_ok = 0`, sehingga "dilewati" dapat
dibedakan dari "gagal inisialisasi".

Demo berjalan setelah dump boot, sehingga snapshot statistik sebelumnya tetap
sah. Semua angka di atas berasal dari QEMU+OVMF; validasi hardware fisik dan
VMware UEFI belum dilakukan.

## N7.7.4.2: manual-reset event

Event manual-reset adalah **kondisi sticky**: level `signaled` bertahan sampai
di-reset eksplisit. Ini satu-satunya primitif yang tidak dapat dinyatakan
dengan mutex maupun semaphore — broadcast tanpa konsumsi dan tanpa owner.

```c
typedef struct {
    wos_waitq_t wq;
    uint32_t signaled;   /* 0/1 */
    uint32_t signals, resets, wakes;  /* diagnostik, saturasi */
} wos_event_t;

#define WOS_EVENT_INIT { WOS_WAITQ_INIT, 0, 0, 0, 0 }
```

| Fungsi | Konteks | Ringkas |
|---|---|---|
| `wos_event_init` | bootstrap/task | 1 = siap; 0 = NULL / ISR / callback / queue pensiun / masih aktif |
| `wos_event_signal` | **semua** (termasuk ISR) | 1 = level dinyalakan + `wake_all` |
| `wos_event_reset` | **semua** | 1 = level dimatikan, tanpa wake |
| `wos_event_try_wait` | task saja | 1 = level menyala (tidak mengonsumsi) |
| `wos_event_wait` | task saja | 1 = level menyala, langsung atau setelah menunggu |
| `wos_event_audit` | task/bootstrap | 0 sehat, >0 temuan, `WOS_SYNC_AUDIT_CTX` dari ISR |

### Semantik level-triggered

`wait` memakai `task_wait_on()` dengan predikat `signaled != 0`, dan predikat
itu **dievaluasi ulang setelah resume**. Konsekuensinya:

- `signal()` membangunkan **semua** waiter; level tetap menyala, jadi waiter
  berikutnya langsung lolos.
- Signal tanpa waiter tetap tersimpan — tidak ada lost wake-up.
- `signal()` **selalu** memanggil `wake_all`, bukan hanya pada transisi 0→1.
- **`signal()` lalu `reset()` sebelum waiter berjalan membuat waiter kembali
  BLOCKED.** Ini disengaja (level, bukan edge) dan diuji di host maupun QEMU.

### Perbedaan dengan semaphore

| Aspek | Event manual-reset | Counting semaphore |
|---|---|---|
| Level/token | level bertahan | token dikonsumsi |
| Wake | semua waiter | satu waiter per post |
| Owner | tidak ada | tidak ada |
| Penggunaan | kondisi "siap" yang bertahan | antrean sumber daya |

Untuk bangun sekali-kali (auto-reset), gunakan `wos_sem_init(&s, 1, 1)` —
karena itu auto-reset tidak diimplementasikan terpisah.

### Critical section dan ISR

`signal` dan `reset` memakai pola `irq_save`/`irq_restore` yang sama dengan
`sync.c`: set level, perbarui counter, panggil `task_wake_all()`, lalu pulihkan
IF pemanggil. Tidak ada `sti` tanpa syarat, dan `task_wake_all()` tidak
melakukan context switch sehingga aman dari ISR. `wait`/`try_wait` menolak
konteks ISR, bootstrap, dan callback.

### Bukti runtime

```
-- event (manual-reset) --
ev_two_blocked = 1     ev_two_ready = 2      ev_two_ran = 2
ev_waiter_blocked = 1  ev_isr_signal_state = 1  ev_isr_ran = 1
ev_reset_blocks = 2    ev_reset_ran = 1      ev_hlt_ok = 1
ev_two_signals = 1     ev_two_wakes = 2      ev_ok = 1
```

### Batasan

- Tidak ada timeout, `wait_any`, multi-bit, atau prioritas.
- Tidak ada auto-reset (gunakan semaphore `max = 1`).
- Broadcast membangunkan sampai 31 task sekaligus tanpa prioritas.
- Queue pensiun: `signal` menyalakan level tetapi tidak dapat membangunkan.
- QEMU+OVMF saja; hardware fisik dan VMware UEFI belum divalidasi.

## N7.7.5.2: IPC queue non-blocking

Bounded message queue dengan storage milik pemanggil. Bagian ini membahas
API **non-blocking** (`try_send`/`try_receive`); `send`/`receive` yang
memblokir ada di bagian N7.7.5.3 di bawah. Integrasi ISR menyusul di
N7.7.5.4.

```c
#define WOS_IPC_CAPACITY_MAX 64
#define WOS_IPC_PAYLOAD_MAX 32

typedef struct __attribute__((aligned(8))) {
    uint32_t type;   /* opaque bagi kernel */
    uint32_t len;    /* 0..32 */
    uint8_t  data[WOS_IPC_PAYLOAD_MAX];
} wos_msg_t;         /* 40 byte */

typedef struct {
    wos_waitq_t rx_wq, tx_wq;
    wos_msg_t *slots; uint32_t capacity;
    uint32_t head, tail, count;
    uint32_t sent, received, waits_rx, waits_tx;
} wos_ipc_t;
```

| Fungsi | Konteks | Ringkas |
|---|---|---|
| `wos_ipc_init(q, slots, cap)` | bootstrap/task | 1 = siap; 0 = NULL, cap di luar 1..64, ISR/callback, queue pensiun/sibuk |
| `wos_ipc_try_send(q, msg)` | semua (lihat catatan ISR) | 1 = masuk; 0 = penuh, `len > 32`, belum siap |
| `wos_ipc_try_receive(q, out)` | semua | 1 = satu pesan disalin; 0 = kosong, belum siap |
| `wos_ipc_audit(q)` | task/bootstrap | 0 sehat, >0 temuan, `WOS_IPC_AUDIT_CTX` dari ISR |

### Kapasitas, pesan, dan ownership

- Kapasitas 1..64; **mailbox = kapasitas 1**.
- Pesan 40 byte; `len` menyatakan byte payload yang bermakna. Byte di atas
  `len` pada `out->data` **tidak diubah** saat receive.
- Storage `wos_msg_t slots[N]` disediakan pemanggil dan harus hidup selama
  queue dipakai. Kernel tidak menyimpan pointer payload pengirim: `send`
  menyalin, sehingga buffer pengirim bebas dipakai ulang segera setelahnya.
- `len == 0` sah (payload kosong). `len > 32` ditolak tanpa mutasi.
- Validitas alamat selain NULL adalah tanggung jawab pemanggil.

**Precondition `slots` — tanggung jawab pemanggil, tidak dapat divalidasi:**

| Syarat | Konsekuensi bila dilanggar |
|---|---|
| Array `wos_msg_t` valid dengan **sekurang-kurangnya `capacity` elemen** | kernel menulis hingga `slots[capacity - 1]` → menulis di luar objek pemanggil |
| Alignment memenuhi `_Alignof(wos_msg_t)` (8 byte) | akses tidak selaras |
| Hidup selama queue dipakai | pointer menggantung |

Ukuran array tidak dapat diperiksa API secara portabel (C tidak membawa
panjang array), jadi `wos_ipc_init()` hanya memvalidasi `slots != NULL` dan
rentang `capacity`. Buffer byte yang sekadar di-cast menjadi `wos_msg_t *`
tanpa jaminan alignment tidak didukung.

**Precondition overlap — juga tidak diperiksa runtime:**

`msg` (try_send) dan `out` (try_receive) tidak boleh overlap dengan objek
`wos_ipc_t`, array `slots`, atau slot yang sedang diakses. Salinan memakai
`memcpy`, sehingga overlap berarti perilaku tidak terdefinisi. API tidak
memeriksa overlap dan tidak mengklaim melakukannya.

### Inisialisasi transaksional

`wos_ipc_init()` melakukan **pre-flight** kedua wait queue di dalam critical
section yang sama dengan commit:

| Keadaan queue | Diterima? |
|---|---|
| `magic == 0` (fresh) | ya |
| `magic == MAGIC`, `count == 0`, `serial < WOS_WAITQ_SERIAL_MAX` | ya |
| `magic == MAGIC`, `count != 0` (ada waiter) | tidak |
| `magic == DEAD` atau magic asing | tidak |
| `serial == WOS_WAITQ_SERIAL_MAX` | tidak (akan pensiun) |

Selain pre-flight per-queue, `wos_ipc_init()` menolak **mixed state** — satu
queue aktif sementara yang lain belum — tanpa memutasi objek. Keadaan itu
tidak pernah dihasilkan API ini; menilainya sebagai objek fresh akan membuang
pesan yang masih tercatat. Objek aktif yang masih berisi pesan (`count != 0`)
juga ditolak. Jadi hanya dua keadaan yang boleh di-init: kedua queue fresh
(zero-initialized) atau kedua queue aktif dengan `count == 0`.

Karena semua jalur kegagalan `wos_waitq_init()` tersaring lebih dulu, kegagalan
tidak pernah meninggalkan queue yang sudah di-init: **tidak ada partial
initialization**. Objek yang gagal tetap tidak siap dan semua operasi menolak.
Zero-initialization wajib; tidak ada initializer macro karena `slots` harus
disediakan pemanggil.

### Readiness

Aktif hanya bila `slots != NULL`, `1 <= capacity <= 64`, dan **kedua** queue
`MAGIC`. Kedua queue `DEAD` berarti retired: `try_*` tetap berjalan (fast path
tidak menyentuh wait queue), sedangkan operasi yang harus memblokir akan
ditolak pada N7.7.5.3. Keadaan campuran atau magic asing → tidak siap, semua
operasi mengembalikan 0.

### Invariant ring

- `count == capacity` ⟺ `head == tail` (penuh).
- `count < capacity` ⟹ `count == (tail + capacity - head) % capacity`.
- `head < capacity`, `tail < capacity`, `count <= capacity`.

Indeks memakai `if (++idx == capacity) idx = 0;` — tanpa modulo dan tanpa
overflow. Sebelum storage diakses, state ring divalidasi; ring rusak berhenti
di panic (kebijakan corruption kernel), bukan akses di luar array.

### Bukti runtime

```
-- ipc (non-blocking) --
ipc_sent = 3          ipc_received = 3
ipc_order_ok = 3      ipc_payload_ok = 3
ipc_count_left = 0    ipc_queue_sent = 3
ipc_queue_received = 3  ipc_audit = 0
ipc_invariants = 0    ipc_ok = 1
```

### Batasan

- `send`/`receive` blocking tersedia pada N7.7.5.3; integrasi IRQ1 nyata
  (jalur `try_send` dari handler) tersedia pada N7.7.5.4.
- `try_send` aman dipanggil dari ISR (tanpa block, tanpa alokasi, O(1)); jalur
  IRQ1 diuji di QEMU pada N7.7.5.4.
- Tanpa `close`/`destroy`/`peek`/timeout.
- `waits_rx`/`waits_tx` diisi oleh `receive`/`send` blocking (N7.7.5.3).

## N7.7.5.3: IPC blocking send/receive

```c
int wos_ipc_send(wos_ipc_t *q, const wos_msg_t *msg);
int wos_ipc_receive(wos_ipc_t *q, wos_msg_t *out);
```

| Fungsi | Konteks | Ringkas |
|---|---|---|
| `wos_ipc_send` | **task saja** | 1 = pesan masuk (langsung atau setelah menunggu); 0 = argumen/objek tidak sah, atau pensiun |
| `wos_ipc_receive` | **task saja** | 1 = satu pesan disalin; 0 = idem |

Keduanya menolak ISR, bootstrap, dan callback work queue (0). Konteks lain
memakai `try_send`/`try_receive` yang tidak pernah menunggu.

### Urutan operasi

```
loop:
  cli
    state = ipc_state(q)          -- NONE: return 0 (belum siap)
    validate_ring(q)              -- korupsi: panic
    bila ada ruang / ada pesan:
        commit (salin + indeks + counter) + wake_one(queue lawan)
        sti; return 1
    bila RETIRED: sti; return 0   -- queue pensiun tidak bisa dibangunkan
    waits_tx++ / waits_rx++
  sti
  task_wait_on(tx_wq | rx_wq, predikat, q)   -- predikat di dalam CS
  -- resume: ulangi loop, JANGAN percaya wake
```

Empat jaminan:

1. **Tidak ada lost wake-up.** Predikat (`count < capacity` / `count > 0`)
   dievaluasi `task_wait_on()` di dalam critical section yang sama dengan
   transisi BLOCKED.
2. **Wake bukan penyerahan resource.** Setelah bangun, kondisi queue
   diperiksa ulang di dalam CS baru; bila sudah diambil pihak lain, task
   kembali BLOCKED.
3. **ISR dapat menyerobot slot.** `try_send` sah dari ISR, sehingga ISR bisa
   mengisi slot di antara wake dan commit sender. Karena commit selalu
   memeriksa ulang `count`, tidak ada pesan tertimpa dan `count` tidak
   melewati `capacity`.
4. **Objek pensiun tidak pernah ditunggu.** Fast path tetap berhasil; bila
   operasi harus menunggu, hasilnya 0 — `wake_one` pada queue `DEAD` adalah
   no-op, jadi menunggu berarti menggantung.

### Diagnostik

`waits_tx` dan `waits_rx` menghitung **percobaan menunggu** (bertambah satu
setiap kali task akan memblokir), dengan saturasi `UINT32_MAX`. Keduanya tidak
memengaruhi `count`, indeks, atau nilai balik.

### Bukti runtime ISR refill race

Skenario QEMU (deterministik, bukan bergantung timing):

1. Queue kapasitas 1 diisi satu pesan.
2. Sender memanggil `wos_ipc_send()` → BLOCKED pada `tx_wq`.
3. Receiver menerima pesan → slot bebas → sender menjadi READY.
4. Receiver **tetap RUNNING** dan meng-arm timer ISR; ISR memanggil
   `try_send()` sehingga slot terisi lagi.
5. Receiver baru keluar setelah ISR benar-benar menulis.
6. Sender di-dispatch, memeriksa ulang, menemukan queue penuh → BLOCKED lagi
   (`blocks` bertambah dua).
7. Receiver kedua membebaskan slot; sender akhirnya berhasil.

```
ipc_rcv_blocked = 1      ipc_rcv_hlt = 1        ipc_rcv_ran = 1
ipc_rcv_type_ok = 1      ipc_rcv_if_after = 1   ipc_snd_blocked = 1
ipc_isr_send_state = 1   ipc_snd_reblocked = 1  ipc_snd_final = 1
ipc_snd_if_after = 1     ipc_blk_fifo_ok = 1    ipc_blk_ok = 1
```

`ipc_isr_send_state = 1` adalah nilai balik `try_send` **dari dalam ISR**:
1 berarti ISR benar-benar menulis ke slot yang baru dibebaskan (bukan ditolak
karena penuh).

### Batasan

- Tidak ada timeout: task dapat menunggu tanpa batas bila tidak ada lawan.
- Tanpa handoff: waiter yang bangun bersaing lewat ready queue; pendatang
  baru boleh menyerobot (barging) dan waiter lama kembali ke ekor.
- Blocking dari ISR/bootstrap/callback tidak didukung (memakai `try_*`).
- Queue pensiun: fast path jalan, operasi yang perlu menunggu gagal.
- QEMU+OVMF saja; hardware fisik dan VMware UEFI belum divalidasi.

## N7.7.5.4: keyboard IRQ1 -> IPC

IRQ1 (dan jalur polling) menerbitkan setiap event keyboard ke queue IPC yang
di-attach secara opsional. Tanpa attachment, modul ini **no-op total**: shell,
task input tap, dan akuntansi IRQ tidak berubah.

```c
int input_ipc_attach(wos_ipc_t *q);
int input_ipc_publish(const kb_event_t *ev);
int input_ipc_attached(void);
uint32_t input_ipc_published(void);
uint32_t input_ipc_dropped(void);
```

| Fungsi | Konteks | Ringkas |
|---|---|---|
| `input_ipc_attach` | bootstrap/task | 1 = terpasang; 0 = NULL, queue belum aktif, capacity tidak sah, atau sudah ada queue lain |
| `input_ipc_publish` | **ISR dan task** | 1 = pesan masuk; 0 = tanpa attachment, NULL, atau queue penuh (dihitung drop) |

### Kontrak pesan

```c
#define WOS_IPC_TYPE_KBD 0x4B424431u   /* 'KBD1' */

typedef struct {
    uint16_t key;    /* WOS_KEY_* */
    char     ch;     /* 0 bila tombol tidak menghasilkan karakter */
    uint8_t  mods;   /* WOS_MOD_* */
    uint8_t  pressed;/* 1 = make, 0 = break */
} wos_ipc_kbd_t;     /* 6 byte; len pesan = sizeof */
```

Seluruh informasi `kb_event_t` dipertahankan, jadi konsumen dapat membedakan
make/break, modifier, dan tombol non-karakter (F1, panah). Payload jauh di bawah
`WOS_IPC_PAYLOAD_MAX` (32). Salinan penuh: produsen boleh memakai ulang buffer
lokal segera setelah `input_ipc_publish()` kembali.

### Drop accounting

`input_ipc_dropped()` menghitung percobaan publikasi yang gagal **hanya ketika
sebuah queue terpasang** dan **hanya** ketika queue penuh. Tanpa attachment
tidak ada penghitungan sama sekali. Penghitung dimiliki subsistem input, bukan
`wos_ipc_t`, dan saturasi di `UINT32_MAX`.

Queue penuh **tidak** mengubah pengiriman keyboard ke shell: event tetap masuk
`kbq_push` dan tap task seperti sebelumnya; hanya salinan IPC yang dibuang.

### Lifetime dan konkurensi

- Queue + storage wajib berumur statis dan tidak boleh di-init ulang, dibebaskan,
  atau dipakai ulang selama terpasang. `wos_ipc_init()` **tidak** dapat
  mendeteksi hubungan attachment (lihat precondition kepemilikan di `ipc.h`).
- Attachment bersifat permanen: tidak ada detach, dan queue kedua ditolak.
- Pointer queue dipublikasikan di bawah `irq_save()`; IRQ1 tidak dapat menyela
  saat itu, sehingga tidak ada pointer setengah jadi yang terlihat.
- Sebelum pointer dipublikasikan, `input_ipc_attach()` memvalidasi queue lewat
  `wos_ipc_audit()`: storage, capacity, kedua magic, dan metadata ring
  (`count`/`head`/`tail`, relasi modulo, `head == tail` saat penuh, `len` slot).
  Queue rusak ditolak di sini, bukan menjadi panic di dalam IRQ1 pada
  publikasi pertama.

### Demo

```
ipckbd            # init + attach queue kapasitas 1 (tanpa konsumen)
ipckbd run        # buat konsumen (maksimum 2), tunggu sampai BLOCKED
ipckbd stat       # q=<isi queue> pub=<terbit> drop=<dibuang>
```

Setiap event dicetak sebagai `[ipckbd#<n>] ev key=.. ch=.. mods=.. down=..`.

Slot konsumen dihitung dari **task yang masih hidup** (`task_get_info()` +
generation), bukan penghitung yang bisa basi: konsumen yang TERMINATED/direap
melepas slotnya, dan percobaan melebihi batas (2) ditolak dengan
`consumer sudah maksimum`.

### Bukti runtime (QEMU+OVMF, QMP send-key)

| Bukti | Nilai |
|---|---|
| Attach | `[ipckbd] attached cap=1` |
| Drop saat penuh | `q=1` + `drop>=4` (tanpa konsumen, F1/F2/F3) |
| Receiver BLOCKED sebelum IRQ | `[ipckbd] ready blocked=1` lalu `blocked=2` |
| IRQ1 membangunkan receiver | `[ipckbd#n] ev ... ch=a/b`, make+break |
| Urutan | baris `ready blocked=2` < baris event pertama |
| Dua receiver | `[ipckbd#1]` dan `[ipckbd#2]` sama-sama menerima |
| Akuntansi IRQ1 | `input_irq_matches = 1`, `input_overrun = 0` |

### Batasan

- Hanya `try_send` dari ISR; blocking IPC tetap task-only.
- Queue penuh = drop, tanpa backpressure ke driver.
- Satu attachment permanen; tidak ada detach/close.
- QEMU+OVMF saja; hardware fisik dan VMware UEFI belum divalidasi.

## N7.7.5.6: stress IPC (2 produsen / 2 konsumen) dan penutupan integrasi

Demo boot tambahan (setelah demo blocking, dilewati saat IF=0) yang menguji
jalur blocking di bawah context switch nyata:

- Queue kapasitas 2, 2 produsen × 4 pesan = **8 pesan aplikasi**, 2 konsumen.
- Fase 1: kedua produsen mengisi queue sampai penuh lalu **keduanya BLOCKED
  sebelum konsumen dibuat** (`ipc_stress_blocked`, `ipc_stress_full`).
- Fase 2: dua konsumen bergabung dan mengalirkan sisa pesan lewat `wake_one`.
- Fase 3: konsumen yang masih menunggu dibangunkan dengan satu token berhenti
  per waiter, supaya semua task berakhir dan direap (tidak ada task BLOCKED
  permanen).

Identitas pesan: `type = 0x5000 + prod*16 + seq`, payload `{prod, seq}`.
Konsumen memverifikasi identitas, FIFO **per produsen**, dan menolak duplikat;
urutan antar-produsen tidak diasumsikan.

Setiap konsumen memanggil `task_yield()` setelah memproses satu pesan. Tanpa
itu satu konsumen dapat menguras kedua slot sekaligus (kapasitas 2) sehingga
konsumen lain tidak pernah kebagian — perilaku yang sah secara FIFO, tetapi
membuat "kedua konsumen berpartisipasi" tidak deterministik. `task_yield()`
di sini **hanya** membuat jadwal demo deterministik; ia tidak menetapkan
jaminan fairness IPC secara umum, dan scheduler tetap round-robin kooperatif
tanpa preemption.

| Metrik | Nilai yang diharapkan |
|---|---|
| `ipc_stress_blocked` / `ipc_stress_full` | 1 / 1 |
| `ipc_stress_sent` / `ipc_stress_received` | 8 / 8 |
| `ipc_stress_consumers` (`c0`/`c1`) | 2 (4/4) |
| `ipc_stress_fifo_ok` / `dup` / `bad` | 1 / 0 / 0 |
| `ipc_stress_count_left` | 0 |
| `ipc_stress_qsent` / `qrecv` | 10 / 10 (8 pesan + 2 token) |
| `ipc_stress_used` / `stack` / `queued` | 0 / 0 / 0 |
| `ipc_stress_invariants` / `audit` | 0 / 0 |

Konservasi yang diuji adalah `sent == received + count` pada penghitung pesan
nyata (8 == 8 + 0); token berhenti dihitung terpisah di `qsent`/`qrecv`.

Dua token berhenti itu adalah pesan internal untuk mematikan konsumen, bukan
pesan aplikasi. Karena itu penghitung queue berakhir di 10/10, sedangkan
konservasi pesan aplikasi tetap 8/8.

### Koreksi assertion IRQ1 (T2)

`scripts/ipc-kbd-test.sh` sebelumnya memakai `grep` tanpa jangkar untuk
`[ipckbd#1] ev` / `[ipckbd#2] ev`. Pola itu juga cocok dengan baris fase
drain, sehingga cek bisa lolos walau event dari IRQ1 tidak pernah terjadi.

Sekarang script mencari penanda `ready blocked=2` lebih dulu, lalu mewajibkan
event dari **kedua** konsumen muncul setelah baris itu. Kontrol negatif:
log yang dipotong tepat di penanda (23 event pra-penanda) **lolos** pada cek
lama (false positive) dan **gagal** untuk `#1` dan `#2` pada cek baru.

### Uji lifecycle waiter (T3/T4, host)

Dua uji host baru di `tests/test_ipc.c` menutup jalur lifecycle wait queue
yang belum tercakup:

- **T3** — tiga sender BLOCKED pada `tx_wq` (queue kapasitas 1), lalu waiter
  **tengah** dilepas lewat `task_release()`. Diuji: `count` 3 → 2, `head`/`tail`
  tidak berubah, ID lama tidak valid, sisa waiter tetap FIFO (drain pertama
  membangunkan waiter pertama, drain kedua waiter terakhir), dan tidak ada
  waiter yatim, stack, atau slot tertinggal.
- **T4** — dua sender BLOCKED; tiap `receive` membangunkan **tepat satu**
  sender sesuai urutan FIFO, `waits_tx` bertambah tepat dua dan tidak turun
  saat wake, tanpa wake ganda dan tanpa pesan hilang.

Cakupan ini menambah 128 assertion pada suite IPC (550 → 678). **Batas bukti:**
keduanya uji host, jadi hanya membuktikan bookkeeping/lifecycle (state, rantai
wait queue, urutan wake, counter). Host **tidak** membuktikan context switch
assembly, pemulihan IF, eksekusi IRQ, atau perilaku HLT — bukti runtime tetap
berasal dari QEMU+OVMF.

Host: 23 suite, 9499 assertion, 0 gagal. Rincian per suite dan hash baseline
yang diterima ada di `TESTING.md`.

## N7.7.6: integrasi IPC + sinkronisasi (X01–X03)

Tiga uji integrasi host yang menggabungkan subsistem yang sebelumnya diuji
terpisah. Semuanya berada di `tests/test_integration.c` dan memakai model host
yang sama: panggilan blocking mengembalikan 0 dan task tetap BLOCKED, lalu
test menjalankan ulang body partisipan setelah task di-wake.

### X01 — mutex + IPC

Dua produsen × 3 pesan (6 pesan aplikasi) pada queue kapasitas 2. Setiap pesan:
lock → `seq++` → snapshot ke buffer → **unlock** → `wos_ipc_send()`. Pesan
ketiga memblokir; pada titik itu diuji `mutex.owner == 0` dan
`tx_wq.count == 1`. Setelah konsumen menerima pesan pertama, produsen
dilanjutkan dan mengirim ulang buffer yang sama **tanpa lock ulang**.

Hasil: 6/6 pesan, urutan 1-2-3 per produsen, `acquisitions == 6`,
`contentions == 0`, audit mutex/IPC 0.

### X02 — semaphore bounded buffer + IPC

`free` (init 2, max 2) dan `filled` (init 0, max 2) di atas queue kapasitas 2,
2 produsen × 4 pesan, 2 konsumen. Produsen: `wait(free)` → `send` →
`post(filled)`. Konsumen: `wait(filled)` → `receive` → `post(free)`.

Karena slot sudah dipesan token `free`, `send` **tidak pernah** memblokir:
`waits_tx == 0` dan `waits_rx == 0`. Konservasi diuji per objek
(`count = initial + posts - waits`), bukan `posts == waits`. Akhir: `free == 2`,
`filled == 0`, tanpa overflow, 8/8 pesan utuh.

Precondition yang dinyatakan: tidak ada ISR yang menulis ke queue ini. ISR
memanggil `try_send` dan akan melewati semaphore, sehingga jaminan "slot sudah
dipesan" tidak berlaku. Token `filled` adalah hint, bukan reservasi pesan;
`wait` mengevaluasi ulang predikat setelah resume.

### X03 — event manual-reset + IPC

Batch 4 pesan pada queue kapasitas 4, satu produsen, dua konsumen (2 pesan
masing-masing), satu koordinator yang menunggu event. Completion counter
dilindungi mutex. Event hanya di-signal ketika `completed == 4` — setelah
pesan **diproses**, bukan sekadar diambil dari queue.

Koordinator dijalankan dan mengembalikan 1 dari `wos_event_wait()` **sebelum**
`reset`; setelah reset, waiter baru memblokir lagi (level-triggered, tanpa
ownership handoff). `signals == 1`, `wakes == 1`, audit event 0.

### Batas bukti

Ketiganya **host test**: yang dibuktikan adalah bookkeeping state task, urutan
operasi antar-subsistem, konservasi pesan/token, dan invariant wait queue.
Host tidak menjalankan context switch assembly, tidak memulihkan IF, tidak
mengirim IRQ, dan tidak mengeksekusi HLT. Bukti runtime tetap berasal dari
QEMU.

Host: 24 suite, 9689 assertion, 0 gagal.

## N7.7.6.3: lifecycle task dan stress slot (X04–X05)

Uji lifecycle dan stress slot di `tests/test_lifecycle.c`, ditambah satu demo
runtime QEMU untuk terminasi nyata.

### X04 — terminasi dan reklamasi

- **X04-A** — produsen mengirim 2 pesan lalu berhenti. Di host, terminasi
  disimulasikan (`task_test_mark_terminated`), lalu diuji: TERMINATED terlihat
  sebelum reap, `task_reap()` ditolak saat masih ada task RUNNING, reap dari
  bootstrap membebaskan stack, ID lama tidak valid, dan consumer tetap
  menerima kedua pesan.
- **X04-B** — consumer BLOCKED pada `rx_wq` dilepas dengan `task_release()`:
  `rx_wq.count` kembali 0, head/tail 0, slot dan stack kembali, tanpa waiter
  yatim.
- **X04-C** — consumer di-wake menjadi READY: `rx_wq.count == 0` tetapi masih
  ada di ready queue. `task_release()` mengeluarkannya dari ready queue
  (`rq_remove`), dan pesan di queue tidak ikut hilang.
- **X04-D** — batas lifecycle objek: semaphore dengan token aktif dan dengan
  waiter, mutex dengan owner (dan owner+waiter), event signaled dan dengan
  waiter semuanya menolak re-init. Setelah quiesce, re-init berhasil dan
  `serial` wait queue naik tepat satu.

### X05 — stress 32 slot

- **X05-A** — 32 task dibuat serentak; seluruh slot 0..31 terpakai, tanpa
  duplikat. Task ke-33 ditolak (`rejected_no_slot`) tanpa merusak state.
- **X05-B** — 32 task diblokir pada satu wait queue, `wake_all` mengembalikan
  32 READY tanpa duplikat. Urutan dispatch dibandingkan dengan **ID hasil
  wake** (bukan indeks loop), lalu terminasi + reap dari bootstrap. Stack dan
  slot kembali 0.
- **X05-C** — siklus kedua memakai ulang seluruh slot: ID baru berbeda,
  generation naik, `created == 64` untuk dua siklus, stale ID ditolak, dan
  release saat READY tidak meninggalkan entri ready queue.

### Bukti runtime QEMU (X04-A)

Demo `task_demo_lifecycle()` menjalankan `task_exit()` **nyata** di dalam
task: producer mengirim 2 pesan lalu keluar, kontrol kembali ke bootstrap,
producer terlihat TERMINATED sebelum di-reap, dan consumer yang sempat BLOCKED
menerima kedua pesan lalu berhenti sendiri. Registrasi wait queue juga
diperiksa: `lc_wq_count == 1` dan `lc_wq_head_ok` mencocokkan `head` dengan
slot waiter. Field: `lc_cons_blocked`, `lc_wq_count`, `lc_wq_head_ok`,
`lc_prod_state`, `lc_reaped`, `lc_stale`, `lc_msgs`, `lc_used`, `lc_stack`,
`lc_queued`, `lc_invariants`, `lc_audit`, `lc_ok`.

### Batas bukti dan keterbatasan

- Host **tidak** dapat memanggil `task_exit()` (tidak dikompilasi di build
  host); terminasi host memakai hook test. Context switch nyata, pemulihan IF,
  dan HLT hanya dibuktikan demo QEMU di atas.
- "Mutex dengan waiter tanpa owner" tidak dapat terjadi lewat API — waiter
  hanya ada selama `owner != 0`. Karena itu yang diuji adalah owner+waiter.
- Re-init saat ada task READY yang masih in-flight **tidak** dideteksi API;
  itu tanggung jawab pemanggil (external lifecycle synchronization). Tidak ada
  assertion yang mengklaim sebaliknya.
- Catatan audit N7.7.6.2 yang masih berlaku: X02 tidak mengassert FIFO pesan
  per produsen (G1), tidak mengassert `posts`/`waits` absolut (G2), dan
  partisipasi konsumen ditegakkan driver (G3).

Host: 25 suite, 10635 assertion, 0 gagal (lifecycle 946).

## N7.7.6.4.2: guard konteks task pada work queue

Audit N7.7.6.4.1 menemukan M1: `kwork_run()` hanya menolak ISR, IF=0, dan
worker rekursif. Sebuah task dapat memanggilnya; bila callback memblokir,
frame `kwork_run()` beku di stack task dan `g_worker_active` tertinggal 1,
sehingga worker utama berhenti melayani pekerjaan yang dijadwalkan ISR.

Perbaikan: `kwork_run()` sekarang menolak `task_current_id() != 0` sebelum
queue, statistik eksekusi, atau status worker disentuh. Konteks bootstrap
tetap boleh; ISR, IF=0, dan rekursi tetap ditolak seperti sebelumnya.

Uji regresi (`tests/test_kwork_task.c`) menjalankan task nyata (state RUNNING
+ `task_current_id() != 0`): `kwork_run(1)` dari task mengembalikan 0, callback
tidak berjalan, pekerjaan tetap pending, task tetap RUNNING, dan setelah
kembali ke bootstrap pekerjaan itu berhasil dijalankan. Tanpa guard, test
gagal 6 assertion.

Batas host: host tidak mengeksekusi entry task; konteks task disimulasikan
lewat `task_dispatch()` (state RUNNING) dan jalur `kwork_run()` yang sama
dengan kernel. QEMU tidak menambahkan demo baru — tidak ada perilaku runtime
yang berubah pada jalur yang sah.

Host: 25 suite, 10673 assertion, 0 gagal.

## N7.7.6.4.3.2: observabilitas depth dispatcher

Audit N7.7.6.4.3.1 mencatat satu gap observabilitas: `irq_in_interrupt_context()`
hanya diuji di host dengan shim, belum pernah dibuktikan nonzero di dalam
handler IRQ nyata.

Perbaikan: `timer_hw.c` menyimpan flag diagnostik sticky `g_irq_ctx_seen`,
diset di `timer_irq_handler()` bila `irq_in_interrupt_context()` benar. Flag
dicetak sebagai `timer_irq_ctx_seen` di dump timer, **di luar**
`#ifdef WOS_TIMER_TRACE`, sehingga dapat diassert pada boot normal.

- Boot normal: `timer_irq_ctx_seen = 1` — dispatcher benar-benar menaikkan
  depth sebelum handler dipanggil.
- tcal (timer gagal, tidak ada IRQ timer): `timer_irq_ctx_seen = 0` — flag
  mencerminkan IRQ nyata, bukan konstanta.
- Tidak ada logging di ISR, tidak ada critical section tambahan, tidak ada
  perubahan alur timer/EOI.

L1 (observer pada IRQ1) **tidak diimplementasikan**: jendela switch berjalan
dengan IF=0, sehingga IRQ1 tidak dapat melihat guard lebih baik daripada
timer. Detektor V01 tetap dibuktikan bekerja lewat build
`-DWOS_FAULT_SWITCH_WINDOW`.

## N8.2.2: fondasi scheduler preemptive (bookkeeping)

Milestone ini **belum mengaktifkan** preemption dari timer. Yang ditambahkan
hanya identitas current, metadata jenis context, akuntansi quantum, deadline
layanan bootstrap, dan keputusan preemption. `task_switch.S`, `irq_stubs.S`,
`isr.S`, dan epilog IRQ tidak berubah; `task_preempt_prepare()` belum
dipanggil dari mana pun di jalur runtime.

- `g_current` menjadi satu-satunya identitas task di build kernel; flag lama
  dihapus. Build host tetap memakai simulasi slot `RUNNING` agar seluruh test
  lama berlaku.
- TCB menyimpan `ctx_kind` (`WOS_CTX_COOP`/`WOS_CTX_IRQ`), `preempt_count`,
  dan `irq_rsp`. Task baru selalu COOP; yield/block/exit menandai COOP.
- `task_start_locked()` menutup jendela W0: pemilihan task, READY→RUNNING,
  dan `g_current` berada dalam satu critical section yang berakhir tepat di
  instruksi switch. Tidak ada pemulihan IF di antaranya.
- Quantum 1 tick; deadline layanan bootstrap 10 tick (nominal 100 ms).
  Counter layanan saturasi dan flag `due` tetap sticky selama preemption
  dimatikan.
- `task_preempt_prepare()` menghasilkan rencana lengkap (target task atau
  bootstrap), menjaga FIFO (task yang berjalan masuk tail), dan menolak
  bootstrap, state tidak sah, serta pemanggilan dengan IF=1.

Batas bukti: test host hanya membuktikan bookkeeping dan keputusan. Context
switch assembly, frame interrupt, pemulihan IF, dan HLT tetap hanya dapat
dibuktikan di QEMU pada milestone berikutnya.

Host: 26 suite, 10821 assertion, 0 gagal (preempt 148).

## N8.2.3: preemption timer nyata (frame interrupt)

Preemption dari timer kini aktif. Epilog IRQ bersama memanggil
`task_preempt_prepare()` setelah `interrupt_dispatch()` kembali (depth 0) dan
setelah handler melakukan EOI, lalu melakukan switch di assembly. Handler C
tidak pernah melakukan context switch.

- **IRQ → IRQ**: frame task saat ini disimpan ke `irq_rsp` (dan `ctx_kind`
  menjadi `WOS_CTX_IRQ`), lalu `task_irq_resume()` memuat frame target,
  melewati vector/error, dan `iretq`. Tidak ada `sti`.
- **IRQ → COOP**: 10 field kooperatif dipulihkan; `sti` baru dieksekusi
  setelah `rsp` target valid, diikuti `jmp *rip` (STI shadow).
- **COOP → IRQ**: `task_switch_irq_from_coop()` menyimpan context bootstrap
  lalu melanjutkan frame task yang sebelumnya di-preempt.
- **IRQ → bootstrap**: jalur COOP yang sama menuju `g_bootstrap_ctx`; IF baru
  hidup setelah stack bootstrap aktif.
- Task → bootstrap lewat yield/block/exit tidak berubah: IF=0 sampai switch.

Validasi: `irq_rsp` harus berada di dalam stack task, selaras 8 byte, dan
menyisakan 160 byte frame. Frame yang tidak valid ditolak sebelum commit
(`preempt_bad_state`), bukan di-`iretq`.

Preemption diaktifkan eksplisit lewat `task_preempt_enable()` setelah demo
lama selesai, sehingga demo pengukuran N7.x tetap deterministik. Demo N8.2.3
menjalankan dua task CPU-bound tanpa `task_yield()`; bootstrap dilayani tiap
10 tick.

Diagnostik dipisah: `preemptions` = keberangkatan task yang benar-benar
dieksekusi (task→task **dan** layanan bootstrap), dihitung di assembly;
switch task→task murni = `preemptions - service_returns`; `preempt_decisions`
= plan yang dihasilkan. `irq_resume_planned` vs `irq_frame_resumes`
(dinaikkan di assembly saat frame benar-benar di-`iretq`).

Bukti QEMU normal: `pf_a_iters`/`pf_b_iters` > 0, `pf_handoffs` > 1,
`pf_switches` = 24, `pf_resumes` = 26, `pf_service` = 2, `pf_used_left` = 0,
`pf_ok` = 1, `task_switch_violations` = 0, `task_invariants` = 0.
TCAL: `pf_skipped` = 1. V01: `task_switch_violations` = 3 (disuntikkan),
`pf_ok` = 1.

Host: 26 suite, 10851 assertion, 0 gagal (preempt 178).

## N8.2.4.2: kontrol preemption dan invariant context

- **Block/unblock bersarang.** `task_preempt_block()` /
  `task_preempt_unblock()` menahan keputusan scheduler tanpa mematikan
  interrupt (berbeda dari critical section IF=0). Kedalaman `uint32` tidak
  pernah wrap: block pada maksimum ditolak (`preempt_block_overflow`),
  unblock pada 0 ditolak (`preempt_unblock_underflow`). Preemption baru
  eligible saat kedalaman 0.
- **Aktivasi hanya dari bootstrap.** `task_preempt_enable()` menolak
  pemanggilan dari konteks task atau ISR tanpa mengubah state
  (`preempt_enable_rejected`) dan idempoten bila sudah aktif.
- **Invariant context.** Transisi ke COOP selalu membuang `irq_rsp` lama;
  `task_check_invariants()` menolak `ctx_kind == IRQ` tanpa frame valid,
  `ctx_kind == COOP` dengan pointer frame sisa, dan slot UNUSED/TERMINATED
  yang menyimpan frame hidup (err 19).
- **`preemptions` dihitung di assembly** tepat setelah frame task disimpan,
  sehingga hanya switch yang benar-benar dieksekusi yang dihitung; plan tetap
  di `preempt_decisions`.

Host: 26 suite, 10940 assertion, 0 gagal (preempt 267).

## N8.2.4.3: hardening runtime preemption

- **Sentinel register (assembly).** `task_sentinel_entry` memuat pola unik ke
  14 GPR (rax, rcx, rdx, rbx, rbp, rsi, rdi, r8–r15) dan memverifikasinya **di
  dalam loop** selama ≥3 tick tanpa `call`. rsp diperiksa sebagai invarian
  posisi stack; rcx memakai target tick sebagai nilai yang diverifikasi.
  Pemeriksaan per iterasi penting karena bug urutan pop yang menukar dua
  register bersifat involusi: pemeriksaan akhir saja bisa lolos bila jumlah
  resume genap.
- **Canary.** `pf_canary` diambil dari statistik setelah seluruh task direap;
  `pf_canary_ok` menjadi bagian dari `pf_clean_ok`.
- **Urutan ketat.** `task_tick()` merekam task yang benar-benar berjalan ke
  ring statis 24 entri (duplikat berurutan dibuang, bootstrap dilewati).
  Demo mengassert pola berselang-seling tanpa duplikat untuk dua task
  CPU-bound; urutan dicetak sebagai `pf_ord0..pf_ord5`.
- **Layanan satu task.** Fase terpisah menjalankan satu task CPU-bound sampai
  deadline layanan jatuh tempo, lalu memastikan task kembali READY dan
  di-dispatch lagi.
- **Bootstrap skip.** Jendela bootstrap 2 tick yang disengaja membuktikan
  `preempt_skipped_bootstrap` bertambah (preemption ditolak saat
  `g_current == 0`).
- **Yield/block/wake.** Fase tiga task: waiter BLOCKED, yielder 3×, spinner
  CPU-bound yang membangunkan waiter; seluruh state dan invariant diperiksa.

Kontrol negatif: menukar `popq %r9/%r10` di `task_irq_resume` →
`pf_sentinel_ok=0`, `pf_sentinel_fail_reg=9`; menghilangkan `rq_push` task
yang di-preempt → `pf_order_ok=0`; canary dirusak lewat hook host →
`canary_failures=1`.

Host: 26 suite, 10975 assertion, 0 gagal (preempt 302).

## N8.2 — Preemptive Scheduler (CLOSED)

### Kontrak scheduler

- x86-64, single-core, ring 0. Tanpa SMP, tanpa prioritas, tanpa FPU/SSE.
- Round-robin preemptive dengan LAPIC periodik 100 Hz; quantum **satu tick**
  (nominal 10 ms).
- Bootstrap adalah konteks ID 0, bukan task, dan **tidak dapat di-preempt**.
- Deadline layanan bootstrap **10 tick** (nominal 100 ms) supaya shell dan
  work queue tetap terlayani saat ada task CPU-bound.
- `task_yield()` kooperatif tetap didukung; yield/block/exit selalu kembali
  ke bootstrap.
- Preemption diaktifkan eksplisit dari bootstrap (`task_preempt_enable()`);
  demo lama berjalan dengan preemption mati agar determinisme pengukurannya
  tidak berubah.

### Jalur context switch

| Jalur | Mekanisme | IF |
|---|---|---|
| IRQ → IRQ | frame target dimuat, pop 15 GPR, `iretq` | 0 sampai `iretq` |
| IRQ → COOP | 10 field kooperatif, `sti` setelah `rsp` target valid, `jmp` | 0→1 via `sti` |
| COOP → IRQ | `task_switch_irq_from_coop()` simpan bootstrap, lalu `iretq` | 0 sampai `iretq` |
| IRQ → bootstrap | jalur COOP menuju `g_bootstrap_ctx` | 0→1 via `sti` |
| Task → bootstrap | yield/block/exit; IF=0 sampai switch | 0→1 di ekor switch |

- **Frame IRQ: 160 byte** — 15 GPR (120 B) + vector + error (16 B) +
  rip/cs/rflags (24 B). Tidak ada rsp/ss karena interrupt ring 0.
- **Context kooperatif: 80 byte** — r15, r14, r13, r12, rbx, rbp, rsp, rip,
  rflags, rdi (static assert utuh).
- **`ctx_kind`** — `WOS_CTX_COOP` atau `WOS_CTX_IRQ`; hanya IRQ yang boleh
  dilanjutkan lewat `irq_rsp`.
- **`irq_rsp`** — diisi epilog IRQ tepat setelah frame disimpan; dikosongkan
  pada setiap transisi COOP (yield/block/exit/task baru); divalidasi harus di
  dalam stack task, selaras 8 byte, dan menyisakan 160 byte.
- **IF/guard** — interrupt gate menahan IF=0 sepanjang handler; tidak ada
  nesting; `sti` hanya dieksekusi setelah stack target valid; `iretq`
  memulihkan IF dari frame. `task_switch_guard` adalah **detektor**, bukan
  pelindung: nilainya 1 hanya selama pertukaran register/stack.
- **RSP** — diuji sebagai invarian posisi stack, bukan ditimpa sentinel.
- **GPR sentinel** — seluruh **15 GPR** yang disimpan stub IRQ diuji
  (rax, rcx, rdx, rbx, rbp, rsi, rdi, r8–r15); `rcx` memakai target tick.
- **FPU/SSE tidak disimpan** — kernel dibangun dengan `-mgeneral-regs-only`,
  `-mno-sse`, `-mno-80387`.

### Kontrol preemption

- `task_preempt_block()` / `task_preempt_unblock()` bersarang dengan kedalaman
  `uint32`; **tidak** mematikan interrupt, hanya menahan keputusan scheduler.
- Overflow (block pada maksimum) dan underflow (unblock pada 0) ditolak dan
  dihitung; kedalaman tidak pernah wrap. Preemption eligible hanya di
  kedalaman 0.
- `task_preempt_enable()` hanya dari bootstrap (`g_current == 0`, bukan ISR),
  idempoten, dan menolak tanpa mengubah state bila dipanggil dari task/ISR.

### Diagnostik

| Metrik | Arti tepat |
|---|---|
| `switches` | total context switch yang dieksekusi (kooperatif + preemption) |
| `preempt_decisions` | jumlah **plan** task→task dari `task_preempt_prepare()` |
| `preemptions` | keberangkatan task yang **dieksekusi**, dihitung di `irq_stubs.S` setelah frame disimpan (task→task + layanan) |
| `task_switches` | **turunan**: `preemptions - service_returns`; tidak ada counter terpisah |
| `service_decisions` | jumlah plan yang memilih bootstrap |
| `service_returns` | jumlah bootstrap yang benar-benar di-resume lewat layanan |
| `irq_resume_planned` | jumlah plan yang memilih target ber-`ctx_kind` IRQ |
| `irq_frame_resumes` | jumlah `task_irq_resume` yang benar-benar dieksekusi (asm) |
| `pf_switches` | delta `preemptions` selama fase dua task |
| `pf_task_switches` | `pf_switches - pf_service` |
| `pf_service` | delta `service_returns` |
| `pf_order_len` | jumlah entri ring handoff yang diperiksa (maks 24) |
| `pf_order_dups` | jumlah ID sama berurutan (harus 0) |
| `pf_sentinel_ok` | 1 bila 15 GPR utuh dan preemption nyata terjadi |
| `pf_canary` | `canary_failures` setelah seluruh task direap |
| `pf_single_ok` | layanan bootstrap dengan satu task berhasil |
| `pf_bootstrap_skip_ok` | `preempt_skipped_bootstrap` bertambah di jendela bootstrap |
| `pf_yb_ok` | fase yield/block/wake berhasil |

Plan, eksekusi, dan simulasi host tidak dicampur: `preemptions` dan
`irq_frame_resumes` hanya bertambah di runtime (0 di host), sedangkan
`preempt_decisions`/`irq_resume_planned` adalah plan.

### Bukti runtime

- Lingkungan: **QEMU + OVMF saja**; tidak ada klaim validasi hardware fisik.
- Boot normal: `pf_ok=1`, `pf_order_a=5888`, `pf_order_b=4609`, urutan
  berselang-seling, `pf_sentinel_ok=1`, `pf_canary=0`, `pf_single_ok=1`,
  `pf_bootstrap_skip_ok=1`, `pf_yb_ok=1`, `task_switch_violations=0`,
  `task_invariants=0`, `timer_eoi_matches=1`.
- TCAL: `pf_skipped=1`, `pf_ok=0`.
- V01 (`WOS_FAULT_SWITCH_WINDOW`): `task_switch_violations=3`, `pf_ok=1`.
- QMP keyboard dan IPC-keyboard (`ipc-kbd: 11 assert`) lulus.
- Kontrol negatif: swap `popq %r9/%r10` → `pf_sentinel_fail_reg=9`;
  menghapus `rq_push` task yang di-preempt → `pf_order_ok=0`; canary dirusak
  lewat hook host → `canary_failures=1`.
- Hanya **6 dari 24** ID round-robin yang dicetak ke serial; 24 entri penuh
  diperiksa di dalam kernel (alternasi tanpa duplikat).

### Temuan L2/L3/L5/L6/L7 (status)

| ID | Status | Catatan |
|---|---|---|
| L2 | **Ditunda (dokumentasi)** | `task_preempt_switch_count`/`task_irq_resume_count` memakai `incq` dan wrap di 2⁶⁴; tidak saturasi. Tidak tercapai secara praktis; tidak diubah karena menyentuh jalur assembly |
| L3 | **Intentional (dokumentasi)** | Epilog IRQ bersama dapat mengeksekusi switch tertunda dari vektor non-timer setelah prepare ditahan (mis. `g_preempt_disable`). Frame tetap lengkap; bukan defect |
| L5 | **Intentional (dokumentasi)** | `task_tick()` mendekrementasi quantum juga saat bootstrap berjalan; setiap dispatch mereset quantum sehingga tidak berpengaruh |
| L6 | **Dokumentasi** | `task_get_info().context` hanya bermakna bila `ctx_kind == WOS_CTX_COOP`; untuk IRQ ia menyimpan context kooperatif lama dan tidak boleh dipakai untuk resume |
| L7 | **Ditunda (dokumentasi)** | Loop `ipckbd` dibatasi 16 dispatch; return layanan mengonsumsi satu iterasi. Tidak terbukti sebagai defect (CI hijau); batas dapat dilonggarkan di milestone lain |

## N8.3.2 — Syscall Foundation (CLOSED)

### Kontrak

- x86-64, single-core, **ring 0 saja**. Tidak ada mode user, tidak ada
  perpindahan privilege, tidak ada perpindahan stack.
- Entry: instruksi **SYSCALL**; `STAR[47:32] = 0x08` sehingga CS=0x08 dan
  SS=0x10 dimuat ulang dari GDT, CPL tetap 0.
- Return: **IRETQ dengan frame lima nilai long mode** (N8.3.2.1).
- `SYSRET` tidak dipakai (butuh deskriptor user; akan `#GP`).
- Tidak ada `SWAPGS`, tidak ada GS base, tidak ada TSS.RSP0 per task.
- Tidak ada syscall pointer dan tidak ada syscall blocking.

### MSR

| MSR | Nilai | Catatan |
|---|---|---|
| `IA32_STAR` (0xC0000081) | `0x08 << 32` | high half 0: SYSRET tidak dipakai |
| `IA32_LSTAR` (0xC0000082) | `&syscall_entry` | alamat higher-half |
| `IA32_FMASK` (0xC0000084) | `0x44700` | TF \| IF \| DF \| NT \| AC |
| `IA32_EFER` (0xC0000080) | baca-ubah-tulis, set `SCE` | `NXE` dipertahankan dan diverifikasi |

Urutan: STAR, LSTAR, FMASK ditulis dan dibaca kembali **sebelum** `EFER.SCE`
diaktifkan, sehingga tidak ada jendela dengan SYSCALL legal tetapi entry
belum siap. Kegagalan pada tahap mana pun membatalkan seluruh fasilitas
(`syscall_rollback()` membersihkan SCE) dan `syscall_init()` mengembalikan 0.
CPU tanpa `CPUID.80000001h:EDX[11]` ditolak sebelum MSR apa pun disentuh.

### Frame syscall (176 byte)

| Offset | Field | Offset | Field |
|---:|---|---:|---|
| 0 | r15 | 96 | rcx (= return RIP) |
| 8 | r14 | 104 | rbx |
| 16 | r13 | 112 | rax (nomor → hasil) |
| 24 | r12 | 120 | vector (sentinel 0x80) |
| 32 | r11 (= RFLAGS masuk) | 128 | error (0) |
| 40 | r10 | 136 | rip |
| 48 | r9 | 144 | cs (0x08) |
| 56 | r8 | 152 | rflags (disanitasi) |
| 64 | rbp | 160 | rsp (= RSP pemanggil, F+176) |
| 72 | rdi | 168 | ss (0x10) |
| 80 | rsi | | |
| 88 | rdx | | |

Frame 160 byte **tidak cukup**: IRETQ di long mode memulihkan lima nilai
(RIP, CS, RFLAGS, RSP, SS). Dengan frame 160 byte, nilai keempat dan kelima
diambil dari stack milik pemanggil dan RSP berakhir salah. Frame 176 byte
menampung kelimanya dan tidak pernah menulis di atas `F+176`.

`wos_syscall_frame_t` tetap tipe tersendiri (semantik `vector`, `rcx`, `r11`
berbeda), tetapi tata letaknya kini identik dengan `wos_regs_t`; seluruh
offset dan ukuran kedua tipe dijaga `_Static_assert`, termasuk
`offsetof(..., rsp) == 160` dan `offsetof(..., ss) == 168`.

### Return: urutan tepat

```asm
    movq %rbp, %rsp      /* rsp = F; frame utuh DI ATAS rsp */
    ...                  /* (regresi opsional, lihat N8.3.2.1) */
    cli                  /* tidak ada interrupt saat pop */
    popq %r15 ... %rax   /* 15 GPR, termasuk hasil di rax */
    addq $16, %rsp       /* vector + error; rsp = F+136 */
    iretq                /* rip, cs, rflags, rsp, ss sekaligus */
```

Selama jalur return `rsp <= F`, sehingga frame IRQ apa pun dibangun **di bawah**
F dan tidak pernah menyentuh frame syscall. Setelah pop, RFLAGS+RIP+RSP
dipulihkan dalam satu instruksi, jadi tidak ada jendela dengan IF menyala
sementara masih ada data frame yang harus dibaca.

### Preservasi register

| Register | Setelah return |
|---|---|
| rax | hasil syscall (satu-satunya field yang boleh ditulis handler) |
| rbx, rbp, rdi, rsi, rdx, r8, r9, r10, r12–r15 | **utuh** (dipulihkan dari frame) |
| rcx | return RIP (diubah instruksi SYSCALL; nilai asli hilang) |
| r11 | RFLAGS masuk (diubah instruksi SYSCALL) |
| rsp | **tepat** nilai pemanggil (dipulihkan IRETQ dari slot F+160) |
| rflags | versi tersanitasi (IF mengikuti pemanggil) |

Karena stub memulihkan seluruh 15 GPR, kontrak ini lebih kuat daripada
System V: hanya `rax`, `rcx`, `r11`, dan `rflags` yang berbeda dari nilai
masuk. Dispatcher dan handler hanya boleh menulis `frame->rax`; `frame->rsp`
dan `frame->ss` adalah data yang dikonsumsi IRETQ dan tidak boleh disentuh.

### IF dan RFLAGS

- IF live dibaca **sebelum** critical section counter; stub mengeksekusi
  `sti` **hanya** bila IF pemanggil = 1. Tidak pernah `sti` buta.
- Sanitasi keluar: `rflags & ~0x67500 | 0x2` — TF, DF, IOPL, NT, VM, AC
  dibersihkan; IF, flag aritmetika, RF, dan ID mengikuti nilai pemanggil.
  Nilai inilah yang dimuat IRETQ, sehingga build IF=0 tetap IF=0.
- `sys_if_mismatch` membandingkan IF live saat masuk dengan IF di frame;
  harus 0 pada setiap panggilan, termasuk bootstrap dan build TCAL.

### Tabel syscall dan errno

| Nomor | Nama | Perilaku |
|---:|---|---|
| 0 | `SYS_NOP` | 0 |
| 1 | `SYS_GET_TASK_ID` | ID task, 0 di bootstrap |
| 2 | `SYS_GET_TICKS` | `timer_ticks()` |
| 3 | `SYS_YIELD` | `task_yield()`, 0 atau `-EBUSY` |
| 4 | `SYS_TASK_QUERY` | lihat N8.3.3.3 (rdi = ID task, rsi = pemilih field) |
| 5–31 | dicadangkan | `-ENOSYS` (entri NULL) |
| ≥32 | tidak didukung | `-ENOSYS` (ditolak sebelum tabel diakses) |

`ENOSYS=1`, `EINVAL=2`, `EFAULT=3` (dicadangkan), `EBUSY=4`; hasil negatif
berarti `-errno`. Syscall dari konteks ISR ditolak dengan `-EBUSY` dan
dihitung di `sys_from_isr`.

### Scheduler dan preemption

Syscall berjalan di context task normal (`irq_in_interrupt_context() == 0`),
bukan di context dispatch IRQ. Setelah stub memulihkan IF, timer dapat
mempreempt di tengah syscall: frame tetap di stack task, `ctx_kind` menjadi
`WOS_CTX_IRQ`, dan resume mengembalikan eksekusi ke titik di dalam dispatcher
atau di jalur return. `SYS_YIELD` dari task memakai jalur `task_yield()` yang
sudah ada; dari bootstrap mengembalikan `-EBUSY`. Bootstrap tetap tidak dapat
di-preempt.

### Diagnostik

| Metrik | Arti |
|---|---|
| `sys_calls` | jumlah entri dispatcher |
| `sys_calls_if1` / `sys_calls_if0` | dipisah menurut IF pemanggil |
| `sys_in_dispatch` | syscall yang sedang berjalan (global, bukan kedalaman) |
| `sys_in_dispatch_max` | high-water; **≥2 normal** bila syscall dipreempt |
| `sys_overflow` | saturasi `in_dispatch` di `UINT32_MAX` |
| `sys_underflow` | `leave` saat `in_dispatch == 0` (pasangan hilang) |
| `sys_if_mismatch` | IF live ≠ IF frame |
| `sys_from_isr` | syscall ditolak karena konteks ISR |
| `sys_enosys` | nomor tidak dikenal/dicadangkan |
| `sys_bad_frame` | frame gagal validasi integritas (N8.3.3.2) |

Seluruh mutasi counter berada di `irq_save()`/`irq_restore()`; snapshot juga
di critical section (pola `task_get_stats`). Counter tidak pernah dipakai
untuk keputusan scheduler.

### Bukti runtime

- Boot normal: `sys_ok=1`, `sys_calls=143`, `sys_calls_if1=142`,
  `sys_calls_if0=1`, `sys_in_dispatch=0`, `sys_in_dispatch_max=2`,
  `sys_overflow=0`, `sys_underflow=0`, `sys_if_mismatch=0`, `sys_from_isr=0`,
  `sys_enosys=1`, `sys_guard_ok=1`, `sys_frame_ok=1`, `sys_frame_ss=16`,
  `sys_frame_rsp_delta=176`, `sys_regs_ok=1`, `sys_regs_changed=0`,
  `sys_rsp_ok=1`, `sys_rsp_repeat_ok=1`, `sys_rsp_repeat_bad=0`,
  `sys_ret_window_ok=1`, `sys_ret_window_ticks=3`, `sys_if0_ok=1`,
  `pf_ok=1`, `task_invariants=0`.
- `sys_regs_changed=0` berasal dari `syscall_probe_preserved()` yang
  menyetel sentinel di 12 GPR lalu menjalankan `SYS_NOP` dari assembly.
- `sys_guard_ok=1` menempatkan nilai penjaga tepat di `frame+176` (slot
  pertama di atas frame), membuktikan stub tidak menulis melewati frame dan
  IRETQ mengembalikan RSP tepat (kalau tidak, `popq` membaca alamat lain).
- `sys_frame_ss=16` dan `sys_frame_rsp_delta=176` direkam dari dalam
  dispatcher: slot yang dikonsumsi IRETQ memang berisi `0x10` dan RSP
  pemanggil.
- `sys_rsp_repeat_bad=0` berasal dari 64 return berurutan dengan interrupt
  aktif: tidak ada drift RSP kumulatif.
- `sys_in_dispatch_max=2` membuktikan dua syscall benar-benar tumpang tindih
  saat timer mempreempt task A di tengah `SYS_NOP`.
- Build TCAL (IF=0, tanpa timer): `sys_skipped=1`, `sys_calls=74`,
  `sys_calls_if0=74`, `sys_calls_if1=0`, `sys_if0_ok=1`,
  `sys_if_mismatch=0`, `sys_ret_window_ticks=0`, `sys_ok=1` — membuktikan
  IRETQ tidak menyalakan interrupt ketika frame meminta IF=0.

## N8.3.2.1 — Koreksi jalur return syscall

### Dua kesalahan yang diperbaiki

1. **Frame 160 byte tidak sah untuk IRETQ.** Audit N8.3.2 menyimpulkan bahwa
   IRETQ pada CPL yang sama di long mode hanya memulihkan RIP/CS/RFLAGS.
   Kesimpulan itu salah. IRETQ long mode memulihkan **lima** nilai termasuk
   RSP dan SS; frame 160 byte membuat IRETQ mengambil dua nilai terakhir dari
   stack pemanggil dan meninggalkan RSP yang salah.
2. **Balapan RAX pada `popfq` + `jmp`.** Urutan lama memulihkan IF lebih dulu
   lalu membaca hasil dari `F+112` dengan `rsp = F+136`. Interrupt di jendela
   itu membangun frame IRQ di `F-24..F+136` sehingga menimpa `F+112`; `rax`
   berisi RIP frame IRQ, bukan hasil syscall. Perhitungannya eksak, bukan
   probabilistik: `G+136 == F+112` karena `G = rsp-160 = F-24`.

### Perbaikan

- Frame diperluas ke **176 byte** dengan slot `rsp` (F+160) dan `ss` (F+168);
  `rsp` diisi `F+176` (RSP pemanggil), `ss` diisi `0x10`.
- Return memakai **IRETQ** dengan frame lima nilai tersebut. Tidak ada lagi
  pembacaan stack setelah IF dapat menyala, dan pemulihan RFLAGS/RIP/RSP
  terjadi dalam satu instruksi.
- `cli` tetap dipertahankan dari pop pertama sampai `iretq`, karena di tengah
  pop `rsp` berada di dalam frame.
- ABI register tidak berubah: `rax` hasil, `rcx`/`r11` diubah arsitektur,
  12 GPR lain utuh, `rsp` tepat.

### Regresi balapan RAX

Stub memeriksa `syscall_test_ret_spin`; bila != 0 ia memutar di jendela return
(`rsp = F`, IF = 1, frame utuh) sampai `timer_tick_count` bergerak sebanyak
nilai tersebut, lalu melanjutkan `cli` + pop + `iretq`. Demo menyetelnya ke 2
dan memeriksa bahwa hasil `SYS_GET_TICKS` tetap berada di antara tick sebelum
dan sesudah panggilan. Bukti: `sys_ret_window_ticks=3` (tiga interrupt nyata
masuk di jendela itu) dengan `sys_ret_window_ok=1`.

Kontrol negatif `-DWOS_FAULT_SYSCALL_RET_RAX` merusak slot hasil sebelum pop.
Build itu tetap `BOOTOK` tetapi melaporkan `sys_ret_window_ok=0` dan
`sys_nop_ret=0xffffffffdeadbeef`, membuktikan assertion benar-benar bergigi.

### Catatan lingkungan

Bukti runtime berasal dari **QEMU + OVMF**. Perilaku lima-nilai IRETQ
diverifikasi di lingkungan ini melalui `sys_frame_rsp_delta=176`,
`sys_rsp_repeat_bad=0`, dan `sys_guard_ok=1` (yang gagal bila RSP tidak
dipulihkan tepat). Tidak ada klaim validasi hardware fisik.

### Batas milestone dan prasyarat N8.4

Tidak termasuk: mode user, SYSRET, SWAPGS/GS base, kernel stack per task,
pembaruan TSS.RSP0, validasi pointer, syscall blocking, sinyal, perpindahan
address space/CR3, SMP, dan context FPU/SSE. N8.4 memerlukan setidaknya:
deskriptor user di GDT, TSS.RSP0 per task (atau stack kernel per task),
`SWAPGS`/GS base, validasi pointer, dan sanitasi RFLAGS yang sama sebelum
`iretq` ke ring 3.

## N8.3.3.2 — Gerbang integritas frame syscall

### Kontrak validasi

Sebelum handler mana pun dipanggil, `syscall_dispatch()` memeriksa lima field
yang seluruhnya dibangun stub sendiri (bukan state pemanggil):

| Field | Nilai wajib | Konstanta |
|---|---|---|
| `vector` | `0x80` | `WOS_SYSCALL_VECTOR` |
| `cs` | `0x08` | `WOS_SYSCALL_CS` |
| `ss` | `0x10` | `WOS_SYSCALL_SS` |
| `rsp` | `(uintptr_t)frame + 176` | `WOS_SYSCALL_FRAME_BYTES` |
| `rflags` bit 1 | 1 | `WOS_RFLAGS_BIT1` |

Konstanta ini tinggal di `include/wos/syscall_frame.h` dan dipakai bersama
oleh C dan stub assembly (`#include` di `syscall_entry.S`, dengan
`-I include` pada kompilasi `.S`), sehingga nilai yang divalidasi dan nilai
yang ditulis stub tidak dapat menyimpang tanpa terlihat.

### Urutan dispatcher (kontrak, diuji)

1. `f == 0` → kembali tanpa akuntansi.
2. Baca `if_entry` / `if_now` / `in_isr`.
3. `sys_stat_enter()` — akuntansi masuk.
4. **Validasi integritas frame** — gagal: `bad_frame++`, repair, `-EINVAL`, keluar.
5. Penolakan konteks ISR → `-EBUSY`.
6. Batas nomor + entri tabel → `-ENOSYS`.
7. Panggil handler.
8. `sys_stat_leave()` — akuntansi keluar.

Validasi sengaja **sesudah** akuntansi masuk agar `sys_in_dispatch` tetap
berpasangan pada setiap jalur keluar (termasuk jalur tolak) dan agar
`sys_calls` tetap berarti "jumlah entri dispatcher". Konsekuensi yang
didokumentasikan: `sys_calls_if1/if0` mengklasifikasikan frame yang ditolak
memakai bit IF dari frame yang tidak tepercaya; pada produksi
`sys_bad_frame` selalu 0 sehingga klasifikasi itu tetap sahih.

### Perilaku kegagalan

`rax = -WOS_SYS_EINVAL`, handler tidak dipanggil, `sys_bad_frame` bertambah
satu, `sys_in_dispatch` kembali seimbang, dan tidak ada akses tabel di luar
batas (validasi mendahului pencarian tabel).

### Return IRETQ yang aman

Frame rusak tidak boleh mencapai `IRETQ`. Dua lapis:

1. **Dispatcher** memulihkan empat field return-critical ke nilai tepercaya:
   `cs = 0x08`, `ss = 0x10`, `rsp = (uintptr_t)frame + 176`,
   `rflags |= bit 1`. Semuanya konstanta yang diturunkan dari alamat frame,
   bukan dari isi frame.
2. **Stub** menulis ulang `rsp`, `ss`, dan bit 1 `rflags` **tanpa syarat**
   tepat sebelum pop, memakai `%rbp` (= F) sebagai sumber. Karena nilainya
   identik untuk frame sah, jalur valid tidak berubah semantik; karena tidak
   bergantung pada dispatcher, `IRETQ` tidak pernah mengonsumsi slot rusak
   bahkan bila dispatcher dilewati atau di-regresi.

Yang **tidak** dipulihkan dan alasannya:

| Field | Perlakuan | Alasan |
|---|---|---|
| `rip` | tidak divalidasi, tidak dipulihkan | state pemanggil yang sah; rip non-kanonik → `#GP` saat IRETQ → `exception_dispatch` → `kpanic` (fail closed) |
| `vector`, `error` | divalidasi, tidak dipulihkan | hanya diagnostik, tidak dikonsumsi IRETQ; menormalkannya berarti menyembunyikan kerusakan |

### Diagnostik `sys_bad_frame`

Counter `uint64_t` tanpa saturasi, konsisten dengan event counter lain
(`enosys`, `from_isr`, `if_mismatch`); hanya `in_dispatch` (level counter)
yang saturasi. Setiap mutasi berada di `irq_save()`/`irq_restore()` sehingga
tidak ada lost update di bawah preemption. Dilaporkan oleh `syscall_dump()`
dan oleh demo (`sys_bad_frame_ok`, `sys_bad_frame_after_ok`).

### Bukti

- Boot normal: `sys_bad_frame=0`, `sys_calls=143` (tidak berubah),
  `sys_bad_frame_ok=1`, `sys_bad_frame_after_ok=1`, `sys_ok=1`.
- TCAL: `sys_bad_frame=0`, `sys_calls=74`, `sys_ok=1`.
- `-DWOS_FAULT_SYSCALL_BAD_FRAME` (rsp+ss dirusak sebelum validasi): exit 33,
  `BOOTOK`, `sys_bad_frame=1`, `sys_bad_frame_ok=1`,
  `sys_bad_frame_after_ok=1`, `sys_rsp_repeat_bad=0` — frame ditolak,
  dipulihkan, dan kernel kembali normal.
- `-DWOS_FAULT_SYSCALL_BAD_RIP` (rip non-kanonik): exit 65, `#GP` dengan
  `rip = 0x0000800000000000`, tanpa `BOOTOK` — fail closed, bukan normalisasi.

### Batas bukti

Host test membuktikan kebijakan dispatcher (tolak, hitung, repair, saldo
akuntansi) dan **tidak** membuktikan assembly. Bukti bahwa `IRETQ` benar-benar
memakai nilai hasil repair berasal dari QEMU: build `WOS_FAULT_SYSCALL_BAD_FRAME`
kembali normal (exit 33) padahal frame yang masuk ke `IRETQ` semula rusak.
Kelas `rip` dibuktikan fail closed lewat panic yang terkontrol.

## N8.3.3.3 — SYS_TASK_QUERY dan validasi ABI argumen

### Nomor 4: `SYS_TASK_QUERY`

| Register | Isi |
|---|---|
| `rax` | 4 (nomor syscall) |
| `rdi` | ID task (`(generation << 8) \| slot`) |
| `rsi` | pemilih field |
| `rax` (keluar) | skalar non-negatif, atau `-EINVAL` |

| `rsi` | Field | Jangkauan nilai |
|---:|---|---|
| 0 | `WOS_TASKQ_STATE` | `wos_task_state_t` 0..4 |
| 1 | `WOS_TASKQ_STACK_BYTES` | ≤ `WOS_TASK_STACK_MAX` (32 KiB) |
| 2 | `WOS_TASKQ_GENERATION` | 56 bit, maksimum 2⁵⁶−1 |

Nomor 5 tetap dicadangkan dan mengembalikan `-ENOSYS`.

### Validasi ID

Tidak ada mekanisme validasi kedua: handler memanggil `task_get_info()` yang
di dalamnya memakai `slot_by_id()`, sumber kebenaran yang sama dengan
scheduler. Dengan begitu `-EINVAL` dikembalikan untuk:

- ID 0 (tidak pernah valid),
- slot ≥ `WOS_TASK_MAX`,
- slot `WOS_TASK_UNUSED` (termasuk yang sudah di-reap),
- ID yang generation-nya tidak cocok dengan slot (slot dipakai ulang).

Pemilih field divalidasi lebih dulu (`rsi >= WOS_TASKQ_FIELDS` → `-EINVAL`)
sehingga tabel task tidak disentuh untuk nomor field yang tidak dikenal.
Handler tidak menerima pointer, tidak memblokir, tidak mengubah state task.

### Keselamatan tipe dan jangkauan hasil

Ketiga field dijamin jauh di bawah `INT64_MAX` (state ≤ 4, stack ≤ 32 KiB,
generation < 2⁵⁶), sehingga tidak ada nilai sah yang dapat tertukar dengan
`-errno`. Tidak ada pemotongan diam-diam. Kontrak jangkauan hasil secara
umum tidak diubah di milestone ini; itu tetap untuk N8.3.3.4.

### Kontrak enam register argumen

Urutan beku: **RDI, RSI, RDX, R10, R8, R9**. `RCX` dan `R11` tidak pernah
dipakai sebagai argumen karena `SYSCALL` menimpanya dengan return RIP dan
RFLAGS pemanggil.

Tiga klaim berbeda, dengan bukti berbeda:

| Klaim | Bukti |
|---|---|
| Nilai register bertahan melewati jalur entry assembly | `syscall_probe_abi6()` di QEMU: `sys_abi6_ok=1`, `sys_abi6_bad=0` |
| Dispatcher menerima nilai yang diharapkan | probe yang sama merekam `f->rdi/rsi/rdx/r10/r8/r9` di dalam dispatcher |
| Handler menafsirkan RDI/RSI dengan benar | test host memasang `f.rdi`/`f.rsi`; ditambah query nyata di QEMU (`sys_task_query_ok=1`, `sys_task_query_state=2`) |

`syscall_probe_abi6()` menyemai enam sentinel berbeda
(`WOS_ABI6_SENTINEL_*`, didefinisikan di `include/wos/syscall_frame.h` dan
dipakai bersama oleh stub dan test), menjalankan instruksi `SYSCALL`
sungguhan (`SYS_NOP`), lalu membandingkan nilai yang tiba. Uji preservasi
register yang sudah ada **tidak** dapat menggantikannya: swap pada push dan
pop akan tetap lolos di sana, sedangkan probe ini menangkapnya.

### Model konsistensi query task

`task_get_info()` menyalin field di bawah `TASK_SAVE()` (IF=0) ke struct
lokal, lalu mengembalikannya. Jadi **satu** query adalah snapshot konsisten
dari satu slot pada satu waktu. Tidak ada jaminan apa pun antar-query:
`state` dan `stack_size` yang dibaca pada dua panggilan berbeda dapat
berbeda bila task berubah di antaranya (mis. READY → RUNNING). Tidak ada
klaim atomisitas lintas-field maupun lintas-panggilan, dan handler tidak
memegang critical section saat memanggil `task_get_info()`.

### Kontrol negatif

`-DWOS_FAULT_SYSCALL_ABI_SWAP` membuat stub mendorong `%r8` ke slot `r10`.
Hasil: `sys_abi6_bad=8` (bit 3 = slot r10), `sys_abi6_ok=0`. Ini membuktikan
probe sensitif terhadap jalur assembly, bukan hanya terhadap struct C.

### Batas bukti

- Query task **READY** dibuktikan di host (tabel task palsu), tidak di QEMU:
  demo tidak dapat menjamin task lain sedang READY pada saat tertentu.
- Query ID **retired** dan **slot dipakai ulang dengan generation baru**
  dibuktikan di host; keduanya memerlukan kendali bootstrap atas reaping
  yang tidak tersedia di dalam task.
- Host tidak mengeksekusi assembly, sehingga tidak membuktikan pemetaan
  register; itu hanya dibuktikan `syscall_probe_abi6()` di QEMU.

## N8.3.3.4 — Kontrak jangkauan hasil dan kontrol negatif

### Kontrak hasil (BEKU)

| Keadaan | Pola RAX |
|---|---|
| sukses | `0 <= hasil < 2^63` — bit 63 selalu 0 |
| gagal | negatif, yaitu `-errno` |

RAX ditafsirkan sebagai `int64_t`; satu-satunya pembeda sukses/gagal adalah
tanda. Karena itu **tidak ada handler yang boleh mengembalikan nilai dengan
bit 63 menyala** — nilai seperti itu akan terbaca sebagai error.

Klasifikasi dan dekode errno memakai aritmetika tak bertanda, sehingga
menegasi `INT64_MIN` (undefined behavior di C) tidak pernah terjadi:

```c
static inline int wos_syscall_is_ok(int64_t r) { return ((uint64_t)r >> 63) == 0; }
static inline uint64_t wos_syscall_errno(int64_t r) { return (uint64_t)0 - (uint64_t)r; }
```

### Konversi di handler

`sys_result_u64()` menolak eksplisit nilai yang bit 63-nya akan menyala
(`-EINVAL`), alih-alih memotongnya menjadi negatif. Dipakai oleh
`SYS_GET_TASK_ID`, `SYS_GET_TICKS`, dan ketiga field `SYS_TASK_QUERY`.

| Handler | Sumber | Jangkauan nyata |
|---|---|---|
| `SYS_NOP` | konstanta | 0 |
| `SYS_GET_TASK_ID` | `(generation<<8)\|slot` | < 2^64 secara teori; butuh 2^55 pembuatan untuk menyentuh bit 63 |
| `SYS_GET_TICKS` | `uint64_t` tick 100 Hz | butuh ~2.9e9 tahun |
| `SYS_YIELD` | 0 / `-EBUSY` | sudah dalam jangkauan |
| `SYS_TASK_QUERY` | state ≤ 4, stack ≤ 32 KiB, generation < 2^56 | selalu < 2^63 |

Cabang tolak `sys_result_u64()` **tidak dapat dicapai** dengan nilai nyata.
Ia ada agar kontraknya eksplisit dan dapat diuji, bukan agar perilakunya
berubah — tidak ada semantik syscall yang berubah.

### Uji batas

| Nilai | Klasifikasi | Catatan |
|---|---|---|
| `0` | sukses | hasil `SYS_NOP` dan tick 0 |
| `INT64_MAX` | sukses | batas atas yang sah |
| `INT64_MAX + 1` | **bukan** sukses | bit 63 menyala |
| `-1` | gagal | errno 1 |
| `INT64_MIN` | gagal | errno 2^63, dihitung tanpa negasi bertanda |

Dua tingkat yang sengaja dipisahkan:

- **Klasifikasi ABI** (`test_result_range_classification`): hanya menguji
  helper terhadap pola bit. Ini **bukan** klaim bahwa handler produksi dapat
  mengembalikan setiap nilai batas.
- **Perilaku handler** (`test_result_range_handler_guard`): menyuntik nilai
  sumber ber-bit-63 lewat shim host dan memastikan hasilnya `-EINVAL`, bukan
  potongan negatif.

### Kontrol negatif runtime: penolakan ISR

`-DWOS_FAULT_SYSCALL_FROM_ISR` menambahkan, di `timer_irq_handler` setelah
EOI, eksekusi **instruksi `SYSCALL` sungguhan** satu kali. Aman karena IF=0
di dalam ISR (interrupt gate) sehingga stub tidak mengeksekusi `sti`; tidak
ada nesting, context switch, atau alokasi, dan `IRETQ` mengembalikan RSP tepat.

Hasil: `sys_from_isr=1`, `sys_from_isr_delta=1`,
`sys_isr_ret = -EBUSY` (`18446744073709551612`), `sys_in_dispatch=0`,
`sys_calls=152`, `sys_ok=1`, exit 33.

`sys_from_isr` saja **tidak** dipakai sebagai bukti tunggal: counter itu juga
naik bila penolakan dilewati, jadi hasil (`sys_isr_ret`) ikut diperiksa.

### Sensitivitas kontrol negatif

| Build | Perubahan | Hasil |
|---|---|---|
| `..._FROM_ISR` | injeksi aktif | `sys_from_isr_ok=1`, `sys_isr_ret=-EBUSY` |
| `..._FROM_ISR + ..._ISR_BYPASS + ..._BAD_FRAME + ..._NO_FRAME_GATE` | penolakan ISR dan gerbang frame dilewati | `sys_from_isr_ok=0`, `sys_isr_ret=0`, `sys_bad_frame_ok=0`, `sys_bad_frame=0` |

Kedua bypass menyentuh jalur C/assembly yang sebenarnya, bukan struct host.
Build bypass tetap `BOOTOK` (backstop stub memulihkan rsp/ss), sehingga yang
gagal adalah **assertion**, bukan kernel — persis yang diinginkan.

### Kontrol negatif frame rusak (N8.3.3.2, dipertahankan)

Tidak diduplikasi. `-DWOS_FAULT_SYSCALL_BAD_FRAME` merusak `rsp`+`ss` sebelum
validasi: ditolak `-EINVAL`, `sys_bad_frame=1`, field dipulihkan, kernel
kembali normal. `-DWOS_FAULT_SYSCALL_BAD_RIP` tetap fail closed (`#GP` →
panic, exit 65). Sensitivitasnya dibuktikan oleh build `..._NO_FRAME_GATE`
di atas.

### Batas bukti

Host membuktikan klasifikasi dan kebijakan konversi; **tidak** membuktikan
assembly. Penolakan ISR dan perbaikan frame hanya dibuktikan di QEMU. Nilai
batas `INT64_MAX` untuk tick/ID tidak dapat dihasilkan handler nyata; yang
diuji adalah guard dan helper, bukan uptime 2.9e9 tahun.

## N8.4.2.2 — Process Table dan Integrasi Lifecycle

### Kontrak process/task

- **1:1**: satu process memiliki tepat satu task; tidak ada thread.
- **PID = task ID 64-bit**, termasuk generation. Tidak ada generation process
  terpisah, sehingga PID basi ditolak oleh mekanisme generation task yang
  sudah ada.
- **Task ID tetap authoritative**; process hanya metadata tambahan.

### Tabel statis paralel

```c
static wos_process_t g_proc[WOS_TASK_MAX];   /* indeks == slot task */
```

Tabel sengaja TIDAK berada di dalam TCB: `task_create()`, `task_release()`,
dan `task_reap()` melakukan `memset` seluruh `task_slot_t`, sehingga field
process di dalamnya akan terhapus pada setiap transisi lifecycle. Tidak ada
alokasi heap dan tidak ada ID space terpisah.

Metadata yang tetap milik task (tidak diduplikasi): alokasi stack, context
CPU, nama, tautan wait queue, `ctx_kind`, `irq_rsp`, quantum, generation.

### State machine

| Process | Task | Arti |
|---|---|---|
| `NONE` | `UNUSED` | tidak ada process |
| `ACTIVE` | `READY`/`RUNNING`/`BLOCKED` | hidup |
| `EXITING` | `TERMINATED` | task mati, resource belum dilepas |
| `DEAD` | `UNUSED` | resource dilepas; record masih terbaca |

### Exit atomik

`process_exit(status)` hanya menyimpan status; transisi `ACTIVE → EXITING`
terjadi di dalam region `IF=0` milik `task_exit()` lewat
`process_mark_exiting_locked()`. Dengan begitu tidak pernah ada observer yang
melihat process `EXITING` sementara task masih `RUNNING`. Hook berada di
`task_exit()`, bukan di `process_exit()`, sehingga tetap berjalan bila
`task_exit()` dipanggil langsung (status default 0). Signature `task_exit()`
tidak diubah.

### Reklamasi berbasis snapshot

`process_mark_dead_locked(slot, task_state, &rec)` dipanggil di region `IF=0`
yang sama dengan pelepasan TCB: ia memindahkan `aspace_pml4`, `kstack_va`,
dan `flags` ke `proc_teardown_t`, **mengosongkan** field itu di tabel, lalu
menandai `DEAD`. `process_teardown(&rec)` berjalan setelah interrupt
dipulihkan dan **hanya** membaca record — tidak pernah melakukan lookup ulang
ke `g_proc[]`/`g_tasks[]`.

Ini menutup race nyata: slot menjadi `UNUSED` sebelum `TASK_RESTORE`, sehingga
`task_create()` dapat memakai ulang slot itu (dengan generation baru) sebelum
teardown selesai. Lookup berbasis slot pada titik itu akan mengenai pemilik
baru; snapshot tidak.

`task_release()` memakai satu record; `task_reap()` memakai array
`proc_teardown_t[WOS_TASK_MAX]` (32 × 32 B = 1 KiB) di samping `to_free[]`
(256 B), seluruhnya ~1.3 KiB pada bootstrap stack 16 KiB.

### `process_get_info()`

Snapshot di bawah `irq_save()/irq_restore()`. Menerima `ACTIVE`, `EXITING`,
dan `DEAD`. Untuk `ACTIVE`/`EXITING` task ID harus cocok; untuk `DEAD` TCB
sudah `UNUSED` sehingga pemeriksaan itu dilewati — kalau tidak, exit status
hilang. Tidak mengekspos pointer TCB, alokasi stack, atau context.

### Batas

- **Tidak ada cleanup IPC/sync otomatis**: tidak ada pelacakan kepemilikan.
- **Tidak ada address space atau kernel stack** pada tahap ini (.5.2);
  `aspace_pml4`/`kstack_va` selalu 0 dan teardown bersifat no-op
  (`proc_teardown_unsupported` harus 0). *Diperbarui di .5.4.2: address space
  kini dimiliki process dan direklamasi teardown; `kstack_va` tetap selalu 0.*
- Tidak ada syscall baru; ABI syscall tidak berubah.

## N8.4.2.3 — Exit status dan state machine process

### Semantik exit status

`exit_status` adalah `int32_t` dan disimpan apa adanya: `0`, positif,
negatif, `INT32_MIN`, dan `INT32_MAX` dipertahankan persis. Tidak ada
konversi signed/unsigned, dan nilai negatif **bukan** errno syscall.

| Jalur keluar | Status |
|---|---|
| `process_exit(v)` | `v`, persis |
| `task_exit()` langsung (entry kembali normal) | 0 |
| `task_release()` saat READY/BLOCKED | 0 (task tidak pernah menjalankan `task_exit`) |

### Status hanya final pada EXITING dan DEAD

`process_exit()` menyimpan status sebelum `task_exit()` berjalan, sehingga
selama state masih `ACTIVE` record dapat berisi nilai yang belum resmi.
`process_get_info()` karena itu melaporkan `0` untuk state `ACTIVE` dan nilai
apa adanya untuk `EXITING`/`DEAD`. Tanpa aturan ini, pemanggil yang melihat
`ACTIVE` dengan status 42 akan menyimpulkan task sudah keluar padahal masih
hidup.

Tidak ada field tambahan: nilai tertunda dan nilai final memakai field yang
sama, dibedakan oleh `state`.

### Transisi

```
NONE --create--> ACTIVE --exit--> EXITING --release/reap--> DEAD --create--> ACTIVE
                   |                                            ^
                   +---------- release (READY/BLOCKED) ----------+
```

- `process_create()` hanya menerima `NONE`/`DEAD`; slot yang masih
  `ACTIVE`/`EXITING` ditolak dan dihitung di `proc_rejected_create`
  (pelanggaran I5, tidak boleh terjadi).
- `task_exit()` melakukan `ACTIVE → EXITING` di region `IF=0` yang sama
  dengan `RUNNING → TERMINATED`.
- `task_release()` dan `task_reap()` melakukan `ACTIVE|EXITING → DEAD`.
- `process_mark_dead_locked()` bersifat idempoten terhadap `DEAD`, sehingga
  pelepasan ganda tidak mengubah record.
- State tidak pernah mundur.

### DEAD

PID dan `exit_status` dipertahankan; `process_get_info()` tetap menerima
record `DEAD` dan **tidak** menyentuh TCB yang sudah `UNUSED`. Record hanya
ditimpa ketika `task_create()` memilih slot itu dengan generation baru;
setelah itu PID lama ditolak.

## N8.4.2.4 — Diagnostics process

### Counter

| Counter | Keluarga | Arti |
|---|---|---|
| `proc_created` | lifetime | record yang pernah dibuat |
| `proc_exiting` | lifetime | transisi `ACTIVE → EXITING` |
| `proc_dead` | lifetime | transisi `→ DEAD` |
| `proc_released_before_exit` | lifetime | `ACTIVE → DEAD` tanpa `task_exit` |
| `proc_teardown` | lifetime | snapshot yang diproses |
| `proc_rejected_query` | saturasi | query ditolak |
| `proc_rejected_create` | saturasi | slot masih `ACTIVE`/`EXITING` |
| `proc_rejected_transition` | saturasi | `DEAD → EXITING` atau `RUNNING → DEAD` |
| `proc_teardown_unsupported` | saturasi | resource yang belum didukung teardown |

Lifetime counter memakai `uint64_t` biasa (tidak mungkin wrap dalam satu
boot); counter penolakan memakai pola saturasi `sat_inc()` yang sama dengan
`task.c`. Semua mutasi berada di `irq_save()`/`irq_restore()`.

`proc_created - proc_dead` **bukan** jumlah `ACTIVE`: record `DEAD`
dipertahankan sampai slot dipakai ulang, dan pelepasan tanpa exit tidak
melewati `EXITING`. Jumlah per-state dihitung dengan memindai tabel.

### Snapshot dan dump

`process_snapshot()` menyalin seluruh record non-`NONE` dalam **satu**
critical section, sehingga dump tidak mencampur field dari transisi berbeda.
Formatting dan output dilakukan setelah interrupt dipulihkan — tidak ada
penulisan serial di bawah `IF=0`.

`dump_process()` mencetak agregat, jumlah per-state (`proc_active_now`,
`proc_exiting_now`, `proc_dead_now`), dan hingga 4 baris detail
(`proc_row_slot/pid/state/status/flags`). `exit_status` pada baris `ACTIVE`
selalu 0; hanya `EXITING`/`DEAD` yang menampilkan status final. Snapshot
tidak memuat pointer TCB, alokasi stack, atau context.

### Invarian tambahan

| Kode | Arti |
|---:|---|
| 29 | nilai `state` di luar enum |
| 30 | PID tidak menempel pada slotnya (sekaligus menutup PID ganda, karena PID memuat indeks slot) |
| 31 | flag kepemilikan tidak cocok dengan field resource |

Kode 29 divalidasi lebih dulu, sebelum pemeriksaan hubungan task/process,
supaya record dengan state rusak tidak lolos ke pemeriksaan lain. Kode 31
baru dapat tercapai setelah N8.4.3 mengalokasikan resource; pada N8.4.2
pemeriksaan I9/I10 sudah menangkap ketidakcocokan itu lebih dulu.

### Batas

`I11` (teardown hanya memakai snapshot) tidak dapat diverifikasi runtime
karena snapshot adalah variabel stack: tidak ada struktur yang dapat
diperiksa setelah `process_teardown()` kembali. Ia dijaga oleh kontrol
negatif `test_negative_slot_lookup_would_hit_new_owner` (host) dan oleh
`WOS_FAULT_PROC_BAD_TEARDOWN`.

## N8.4.2 — Process Model & Metadata (CLOSED)

| Sub-milestone | Commit | Isi |
|---|---|---|
| N8.4.2.1 | audit (tanpa commit) | kontrak process/task 1:1 dan desain tabel |
| N8.4.2.2 | `ce871b9` | tabel statis, create/query/exit, reklamasi snapshot |
| N8.4.2.3 | `9901be1` | semantik exit status dan state machine |
| N8.4.2.4 | `cefa7fa` | diagnostics, snapshot dump, invarian 29–31, matriks kontrol negatif |

**Final state:** 28 suite host / 11 936 assertion / 0 gagal; full CI 101+ ok,
exit 0. Boot QEMU: `proc_ok=1`, `proc_created=47`, `proc_dead=47`,
`proc_released_before_exit=3`, `proc_teardown=47`,
`proc_teardown_unsupported=0`, `proc_rejected_transition=0`,
`task_invariants=0`.

**Kontrol negatif:** 9 varian host (`NO_EXIT_HOOK`, `CLEAR_STATUS`,
`CORRUPT_STATUS`, `STALE_PID`, `NO_RELEASE_STATE`, `BAD_STATE`, `DUP_PID`,
`BAD_FLAGS`, `BAD_TEARDOWN`) + 1 varian QEMU (`NO_EXIT_HOOK`).

**Ditunda ke milestone berikutnya:** address space dan PML4 cloning, CR3
switching, pemisahan mapping user/kernel, user stack, kernel stack per
process, TSS/GDT/IDT, ring 3, SYSRET, ELF loader, syscall pointer, cleanup
IPC/sync otomatis, FPU/SSE, SMP, thread ganda, parent/child dan `waitpid`.

## N8.4.3.2 — Primitif pemetaan berakar

### Parameter root

`root_phys` adalah **alamat fisik PML4** yang selaras 4096 — bukan pointer
sembarang. Halaman tabel diakses lewat identity map `PML4[0]`, jadi pemanggil
wajib memberikan alamat fisik. Kontrak ini divalidasi, bukan diasumsikan:
root 0 atau tidak selaras ditolak.

### API

| Fungsi | Arti |
|---|---|
| `vmm_active_root()` | alamat fisik PML4 aktif (dibaca dari CR3) |
| `paging_map4k_into(root, va, pa, flags, alloc, *tables)` | petakan satu halaman 4 KiB ke root tertentu |
| `paging_unmap4k_into(root, va)` | hapus satu pemetaan |
| `paging_walk_root(root, va, *pa, *flags)` | telusuri root tertentu |
| `vmm_map_phys_into(pmm, root, va, pa, bytes, flags, *pages, *tables)` | rentang fisik eksplisit |
| `vmm_map_range_into(pmm, root, va, bytes, *pages, *tables)` | seperti `vmm_map_range` tetapi ke root tertentu |
| `vmm_unmap_into(root, va, pages)` | hapus rentang |
| `vmm_walk_root(root, va, *pa, *flags)` | pembungkus `paging_walk_root` |

`vmm_map_range()` sekarang hanya pembungkus yang menargetkan root aktif,
sehingga perilaku boot tidak berubah.

### TLB

Tidak satu pun fungsi di atas menulis CR3. Invalidasi hanya dilakukan bila
root yang disentuh **adalah** root aktif (`vmm_active_root()`); root lain
tidak punya terjemahan di TLB perangkat keras ini. Tidak ada PCID, PGE, atau
shootdown lintas CPU.

### Alokasi halaman tabel

`paging_alloc_t` memberi `alloc`/`release`. Level PML4/PDPT/PD dibuat bila
belum ada. Bila alokasi gagal, seluruh halaman tabel yang dibuat oleh
pemanggilan itu dilepas kembali dan entri induknya dikosongkan — tidak ada
subtree setengah jadi. Halaman baru selalu dapat diakses lewat identity map,
karena `PML4[0]` tidak pernah dilepas.

### Unmap

`paging_unmap4k_into` hanya mengosongkan entri leaf. Halaman data **dan**
halaman tabel tidak dibebaskan: struktur page table saja tidak membuktikan
kepemilikan, dan subtree bersama (`PML4[0]`, `PML4[511]`) tidak boleh
disentuh. Reklamasi halaman adalah tugas `aspace_destroy` (N8.4.3.3).

### Validasi

Root nol/tidak selaras, `va`/`pa` tidak selaras, `va` tidak kanonik, flags
tanpa `P`, flags dengan `PTE_US`, alokator tidak lengkap, dan konflik
pemetaan semuanya ditolak. `PTE_US` ditolak eksplisit — belum ada pemetaan
user di milestone ini.

### Batas

Belum ada `aspace_create`/`aspace_destroy`, cloning PML4, CR3 di context
task, pemetaan user, atau pemindahan MMIO. `PML4[0]` tetap ada dan
supervisor-only di setiap root.

Demo runtime berada di balik `WOS_DEMO_VMM_ROOT` dan tidak dimuat pada boot
normal. Alasannya bukan API melainkan ketergantungan waktu sesi keyboard QMP:
skrip mengirim tombol dengan jeda tetap, sehingga tambahan pekerjaan (alokasi
dan pembebasan halaman PMM serta tiga baris output) dapat membuat tombol
terantre sebelum shell siap, dan hitungan event task input melenceng dari
rentang 19..21. Memisahkan demo menjaga boot normal identik dengan baseline.

## N8.4.3.3 — Address space: create/destroy

### Model kepemilikan

| Objek | Pemilik |
|---|---|
| Halaman root PML4 | address space itu sendiri |
| `PML4[0]` (identity 0..8 GiB + LAPIC/IOAPIC MMIO) | address space **kernel** |
| `PML4[511]` (image kernel + heap + framebuffer) | address space **kernel** |
| `PML4[2..510]` dan tabel di bawahnya | address space itu sendiri |
| Halaman data fisik di leaf PTE | **tidak ada** — hanya referensi |

Kepemilikan dinyatakan eksplisit, tidak disimpulkan dari isi entri page
table. Subtree bersama dibagikan dengan **menyalin nilai entri**, bukan deep
copy, sehingga tabel di bawahnya tidak pernah dimiliki address space privat.

### API

| Fungsi | Arti |
|---|---|
| `aspace_init(pmm_t *)` | catat root kernel dari CR3, siapkan alokator halaman tabel |
| `aspace_kernel_root()` / `aspace_kernel()` | root dan deskriptor address space kernel |
| `aspace_create(aspace_t *out)` | alokasi PML4, salin `PML4[0]`/`PML4[511]` |
| `aspace_destroy(aspace_t *a)` | bebaskan tabel privat lalu root |
| `aspace_is_valid()` / `aspace_private_tables()` | pemeriksaan dan diagnostik |

Sejak N8.4.3.4.4, `aspace_t` hanya memuat `{slot, gen}`: alamat root tinggal
di registry dan tidak pernah diekspos lewat handle. Root diperoleh dengan
`aspace_root_of()`, yang mensyaratkan state `LIVE`. Address space kernel
memakai slot khusus `WOS_ASPACE_SLOT_KERNEL` dan tidak pernah dapat
dihancurkan. Lihat bagian N8.4.3.4.4 untuk state machine lengkapnya.

### Pembuatan transaksional

PML4 baru dialokasikan, dinolkan seluruhnya, lalu `PML4[0]` dan `PML4[511]`
disalin dari root kernel. `PML4[1]` tetap kosong dan `PML4[2..510]` mulai
kosong. Objek hanya ditandai valid setelah seluruh verifikasi lulus
(selaras, bukan root kernel, entri bersama identik dan tanpa `PTE_US`,
`PML4[1]` kosong). Bila gagal, halaman root dikembalikan ke PMM dan `*out`
di-reset ke keadaan tidak valid.

### Penghancuran

Dua fase. **Fase 1** memvalidasi seluruh subtree privat tanpa membebaskan
apa pun: `PML4[1]` harus kosong, entri PML4 tidak boleh `PS`, dan setiap
alamat tabel harus nol-atau-selaras. Bila ada struktur tidak sah,
penghancuran ditolak dan **tidak satu halaman pun** dibebaskan. **Fase 2**
membebaskan PT, PD, PDPT, lalu root.

Yang **tidak** pernah dibebaskan: subtree bersama (`PML4[0]`, `PML4[511]`)
dan halaman data yang dirujuk leaf PTE. `PS` di level PDPT/PD diperlakukan
sebagai leaf, bukan tabel, sehingga halaman besar tidak pernah dianggap
halaman tabel.

Penghancuran ditolak untuk: address space kernel, root yang sedang aktif
(diperiksa di dalam `IF=0`), objek tidak valid, penghancuran ganda, dan
objek yang mengklaim `permanent` dengan root selain root kernel.

### Batas

Tidak ada CR3 di context task, integrasi scheduler, pemetaan user, atau
kepemilikan halaman data. `aspace_create` hanya mengalokasikan satu halaman
root; tabel privat baru muncul saat pemetaan (N8.4.3.2).

## N8.4.3.4.2 — Root address space pada context dan plan

**Belum ada perpindahan CR3.** Milestone ini hanya menyiapkan metadata.

### Layout `wos_task_context_t`

| Offset | Field |
|---:|---|
| 0–72 | r15, r14, r13, r12, rbx, rbp, rsp, rip, rflags, rdi (tidak berubah) |
| **80** | **cr3** — alamat fisik PML4 root milik task |
| ukuran | **88 byte** |

`cr3` adalah field kesebelas di akhir, sehingga seluruh offset lama tetap.
Nilai yang disimpan adalah **alamat fisik root**, bukan handle `aspace_t`:
TCB tidak pernah memegang kepemilikan address space.

### Layout `wos_preempt_plan_t`

| Offset | Field |
|---:|---|
| 0 | `save_frame` |
| 8 | `to_ctx` |
| 16 | `to_frame` |
| 24 | `kind` (+4 byte padding) |
| **32** | **`to_cr3`** |

### Sumber root

| Konteks | Root |
|---|---|
| `build_initial_context()` | `task_kernel_root()` |
| `g_bootstrap_ctx` | `task_kernel_root()` (di-set di `task_init`) |
| Plan layanan bootstrap | `g_bootstrap_ctx.cr3` — root kernel |
| Plan round-robin (COOP atau IRQ) | `next->ctx.cr3` — context kooperatif task **tujuan** |

Root task tujuan diambil dari context kooperatifnya, bukan dari task yang
diinterupsi dan bukan dari CR3 aktif: frame interrupt tidak menyimpan root,
dan root sebuah task tidak berubah antara context COOP dan IRQ.

`task_kernel_root()` diisi sekali oleh `main.c` dari `aspace_kernel_root()`
setelah `aspace_init()`. `task_init()` **menolak berjalan** bila root masih 0,
sehingga tidak ada context yang terbentuk dengan `cr3 == 0`. Nilai 0 tidak
pernah dipakai sebagai fallback.

### Validasi

- `task_init()` gagal bila root 0.
- `task_preempt_prepare()` menolak plan bila root target 0 — state
  dikembalikan (task target kembali ke ready queue, `g_current` tidak
  berubah) dan `preempt_bad_context`/`preempt_bad_state` dihitung.
- Layout dijaga `_Static_assert` (`offsetof`/`sizeof`) di `task.c`.

### Batas

Tidak ada `mov %cr3` di assembly, tidak ada perubahan titik switch, dan
`task_irq_resume()` belum berubah. Perpindahan CR3 sesungguhnya adalah
N8.4.3.4.3.

## N8.4.3.4.3 — Perpindahan CR3 di assembly

CR3 kini benar-benar ditulis pada setiap perpindahan context. Nilainya
diambil dari `wos_task_context_t.cr3` (offset 80) atau
`wos_preempt_plan_t.to_cr3` (offset 32) — keduanya alamat fisik root PML4.

### Titik perpindahan

| Jalur | Lokasi | Sumber root |
|---|---|---|
| Cooperative `task_switch` | `task_switch.S`, setelah `movq 48(%rsi),%rsp` | `80(%rsi)` |
| Cooperative `task_switch_blocked` | `task_switch.S`, setelah `movq 48(%rsi),%rsp` | `80(%rsi)` |
| IRQ → COOP | `irq_stubs.S`, setelah `movq 48(%rsi),%rsp` | `task_preempt_plan+32` |
| IRQ → IRQ | `task_irq_resume`, setelah `movq %rdi,%rsp` | `%rsi` dari `task_preempt_plan+32` |
| Bootstrap → task (frame IRQ) | `task_switch_irq_from_coop` | argumen ketiga `%rdx` |

Urutannya selalu sama: **stack target dipasang lebih dulu, CR3 ditulis
kedua**, lalu instruksi berikutnya. Setelah penulisan, satu-satunya memori
yang disentuh adalah TCB/plan/guard dan stack target — semuanya di
`PML4[511]` yang dibagi, jadi tidak ada akses ke mapping privat address
space lama.

Root yang sama dilewati (`cmp` sebelum tulis) supaya TLB tidak dibuang
percuma. Tidak ada PCID, PGE, global page, atau fallback untuk CR3 nol.

### Bukti runtime

Demo `-DWOS_DEMO_CR3` membuat dua address space dengan halaman privat di VA
yang **sama** tetapi isi berbeda; root kernel tidak memiliki VA itu sama
sekali. Bila CR3 tidak berpindah, task akan fault saat membacanya.

| Metrik | Nilai |
|---|---|
| `cr3_demo_ok` | 1 |
| `cr3_roots_distinct` | 1 (tiga root berbeda) |
| `cr3_coop_seen` / `cr3_coop_bad` | 6 / 0 |
| `cr3_pre_seen` / `cr3_pre_bad` | 8540 / 0 |
| `cr3_preempts` | 6 |
| `cr3_back_ok` | 1 |

### Batas

Tidak ada lifecycle guard `aspace_destroy`, pengikatan address space oleh
process, pemetaan user, ring 3, kernel stack per process, PCID/PGE, atau
FPU/SSE. `task_set_aspace_root()` hanya untuk task READY yang belum pernah
dijalankan.

## N8.4.3.4.4 — Registry dan lifecycle guard address space

### Registry

| State | Bindable | Destroyable | Arti |
|---|---|---|---|
| `FREE` | tidak | tidak | slot kosong, generation naik saat masuk |
| `LIVE` | **ya** | **ya** | dimiliki, satu handle sah |
| `RETIRED` | tidak | tidak | diklaim; tepat satu otoritas pembebasan |

`aspace_t` hanya memuat `{slot, gen}` — **tidak ada alamat fisik di handle**.
Root hanya dapat diperoleh lewat `aspace_root_of()`, yang mensyaratkan
`state == LIVE` dan generation cocok. Ini yang membuat primitif pemetaan
berbasis alamat fisik tidak dapat dipakai untuk memodifikasi address space
yang sedang dihancurkan.

### API

| Fungsi | Arti |
|---|---|
| `aspace_create` | alokasi slot + root, `FREE → LIVE` |
| `aspace_root_of` | satu-satunya produsen root non-aktif |
| `aspace_bind_task` | ikat task READY ke address space (handle divalidasi) |
| `aspace_destroy` | `LIVE → RETIRED` (klaim) → validasi → bebas → `FREE` |
| `aspace_claim_teardown` | `LIVE → RETIRED` untuk teardown process |
| `aspace_free_retired` | hanya jalur teardown; memeriksa ulang sebelum bebas |
| `aspace_set_ref_scanners` | mendaftarkan pemindai referensi task/process |

### Urutan destroy

1. `IF=0`: resolusi handle, tolak kernel/aktif/referensi, klaim `→ RETIRED`.
2. `IF=1`: validasi subtree (aman karena klaim memberi akses eksklusif).
3. Bebaskan tabel privat + root, lalu `FREE` dan generation naik.

Bila validasi gagal: tidak ada yang dibebaskan dan slot kembali `LIVE`
**tanpa** mengubah generation.

### Teardown process

`process_mark_dead_locked()` memindahkan kepemilikan `LIVE → RETIRED` di dalam
critical section yang sama dengan pengosongan record process, dan menyimpan
handle ke `proc_teardown_t`. Setelah itu handle eksternal tidak dapat
menyelesaikan root, dan `aspace_destroy()` menolaknya — record teardown
adalah satu-satunya otoritas.

`aspace_free_retired()` memeriksa ulang: generation, state `RETIRED`, bukan
CR3 aktif, tidak ada TCB non-`UNUSED` yang memakai root, dan tidak ada record
process yang memakainya. Bila salah satu gagal, **tidak ada yang dibebaskan**
dan slot dibiarkan `RETIRED` (leak tercatat, bukan pembebasan spekulatif).

### Bukti runtime

Demo `-DWOS_DEMO_CR3` fase 3: task READY memegang root → `aspace_destroy`
ditolak (`cr3_guard_blocked=1`); setelah task keluar dan direap → destroy
berhasil (`cr3_guard_ok=1`) dan PMM kembali ke baseline (`cr3_pmm_ok=1`).

### Batas

Belum ada pengikatan address space oleh process (hanya handoff teardown),
pemetaan user, ring 3, kernel stack per process, PCID/PGE, atau FPU/SSE.

## N8.4.3.4 — CR3 switching & lifecycle guard (CLOSED)

| Sub-milestone | Commit | Isi |
|---|---|---|
| N8.4.3.4.1 | audit (tanpa commit) | peta jalur switch dan kontrak integrasi CR3 |
| N8.4.3.4.2 | `a333f5c` | `ctx.cr3`@80, `plan.to_cr3`@32, root kernel untuk bootstrap |
| N8.4.3.4.3 | `acd2ba7` | `mov %cr3` pada empat titik switch |
| N8.4.3.4.4 | `aa9cb79` | registry FREE/LIVE/RETIRED + lifecycle guard |

**Final state:** 30 suite host / 12 906 assertion / 0 gagal; full CI 106 ok,
exit 0. Boot QEMU: `BOOTOK`, `task_invariants=0`,
`task_switch_violations=0`, `proc_teardown_unsupported=0`,
`task_root_ok=1`, `blk_hlt_ok=1`, `pf_ok=1`, `sys_ok=1`, `proc_ok=1`.

**Bukti runtime:** `cr3_demo_ok=1` (tiga root berbeda, cooperative +
preemption timer), `cr3_guard_blocked=1`, `cr3_guard_ok=1`, `cr3_pmm_ok=1`.
Seluruh bukti runtime berasal dari QEMU + OVMF; tidak ada validasi perangkat
keras atau VMware.

**Ditunda ke milestone berikutnya:** pengikatan address space oleh process
(hanya handoff teardown yang ada), ring 3 dan pemetaan user, kernel stack per
process/TSS, FPU/SSE context switching, SMP, PCID, PGE, dan NMI/MCE yang
belum termasuk kontrak switching.

**Kontrak pemanggil:** alamat root hasil `aspace_root_of()` tidak boleh
disimpan melewati transisi handle ke `RETIRED`; pemetaan dengan alamat root
basi adalah pelanggaran kontrak, bukan sesuatu yang dapat dicegah API.

## N8.4.3.5.2 — Metadata kepemilikan address space

Registry slot kini menyimpan `owner_pid` bertipe `wos_task_id_t` (64 bit:
`generation << 8 | slot`). Nol berarti **belum dimiliki process**; nilai
non-nol berarti dimiliki tepat satu process. Slot `FREE` wajib memiliki
`root == 0` dan `owner_pid == 0`.

Process metadata menyimpan handle `{aspace_slot, aspace_gen}` di samping
`aspace_pml4` yang berstatus **cache root**, bukan otoritas. `WOS_ASPACE_SLOT_NONE`
berarti process tidak memiliki address space — keadaan yang sah.

**Pada tahap ini belum ada yang menulis `owner_pid` non-nol.** Binding
(`process_bind_aspace`), transfer teardown, dan reclamation adalah
N8.4.3.5.3–.5.5. Seluruh jalur produksi tetap berjalan dengan setiap process
tanpa address space.

### Invariant yang diperiksa

| ID | Isi |
|---|---|
| O1 | `LIVE ∧ owner ≠ 0` ⟹ tepat satu record ACTIVE/EXITING dengan `pid == owner` memegang `{slot, gen}` |
| O2 | `LIVE ∧ owner == 0` ⟹ tidak ada record yang menunjuk slot itu |
| O3 | `RETIRED` ⟹ tidak ada record yang menunjuk slot itu |
| O4 | record memegang `{slot, gen}` ⟹ registry `LIVE`, generation cocok, `owner == pid` |
| O5 | record memiliki AS ⟹ `p->aspace_pml4 == registry.root == t->ctx.cr3` |
| O6 | `DEAD` ⟹ slot `NONE` dan root cache 0 |
| O7 | `owner ≠ 0` ⟹ root bukan kernel root |
| O8 | `FREE` ⟹ `owner == 0` dan `root == 0` |

Diperiksa oleh `task_check_invariants()` (kode error 33–42), fail-closed:
tidak ada metadata yang diubah saat pelanggaran terdeteksi.

Urutan pemeriksaan penting: **pass registry berjalan lebih dulu**, baru pass
per-record. Bila per-record lebih dulu, pelanggaran yang sama sudah
dilaporkan sebagai O4 dan cabang O1/O2/O3 tidak pernah dieksekusi. Pass
registry memutuskan semua fakta lintas-tabel (O1/O2/O3/O7/O8); pass
per-record hanya memutuskan apakah handle sebuah record menunjuk sesuatu
yang nyata dan apakah cache-nya cocok (O4/O5/O6).

## N8.4.3.5.3.2 — Binding address space milik process

Setter CR3 kini menerima **handle**, bukan alamat fisik:

```c
int task_set_aspace_root(wos_task_id_t id, const struct wos_aspace_s *a);
```

Resolusi handle dan penulisan `ctx.cr3` berada dalam satu region `IF=0`, jadi
`aspace_destroy` tidak dapat mengklaim slot di antaranya. Root selalu berasal
dari registry — tidak ada jalur penugasan CR3 sembarang.

`aspace_bind_task()` menjadi wrapper tipis; critical section, resolusi, dan
percabangan kernel-handle pindah ke setter.

### API baru

| Fungsi | Arti |
|---|---|
| `aspace_resolve_locked(h, &root)` | resolusi handle tanpa menyentuh `IF`; pemanggil wajib memegang `IF=0` |
| `aspace_claim_owner(h, pid, &root)` | klaim slot `LIVE` yang belum dimiliki untuk satu PID |
| `aspace_release_owner(h, pid)` | lepas klaim; PID harus sama persis |
| `process_bind_aspace(slot, h, &root)` | klaim + tulis `{slot, gen, pml4}` di record process |
| `task_create_bound(...)` | buat task yang langsung memiliki address space |

### Urutan pembuatan

`task_create` dan `task_create_bound` berbagi `task_create_impl`. Binding
dilakukan setelah `process_create` dan **sebelum** `state = READY`, di dalam
critical section yang sama. `process_bind_aspace` mengklaim owner lebih dulu;
kegagalan membatalkan seluruh pembuatan (queue, TCB, stack).

Root hasil klaim ditulis langsung ke `ctx.cr3` — **bukan** lewat
`task_set_aspace_root()`, yang mensyaratkan `READY` sementara di titik itu
state masih `UNUSED`.

### Destroy gate

`aspace_destroy` menolak address space yang `owner_pid != 0`. Pemeriksaan
berada di dalam region `ASP_SAVE` yang sama dengan klaim `LIVE → RETIRED`,
sehingga tidak ada binding yang dapat menyelip di antaranya. Pemeriksaan ini
**tidak** ditaruh di `pre_free_ok()`, karena fungsi itu juga dipakai
`aspace_free_retired()` untuk reclamation milik process.

### Koreksi N8.4.3.5.3.2.2

**Rollback record process.** `process_create()` berjalan sebelum binding, jadi
kegagalan binding meninggalkan record `ACTIVE` tanpa task. Akibatnya
`task_check_invariants()` mengembalikan 22 dan slot tidak dapat dipakai lagi
(`process_create()` menolak record `ACTIVE`). Kini kegagalan memanggil
`process_abort_create_locked(slot, pid)`, yang hanya menerima record `ACTIVE`
dengan PID yang sama dan tanpa resource, lalu mengembalikannya ke `NONE`.
Tidak melewati jalur termination/teardown dan tidak melakukan reclamation.

**Enkapsulasi.** `process_bind_aspace()` dan `process_abort_create_locked()`
dideklarasikan di `kernel/src/process_internal.h`, bukan di API publik.
Memanggil `process_bind_aspace()` tanpa menulis `ctx.cr3` melanggar O5, jadi
satu-satunya pemanggil yang sah adalah jalur pembuatan task.

**Counter.** Kegagalan binding dicatat di `rejected_bind`, terpisah dari
`rejected_no_slot` yang berarti kehabisan slot.

### Batas tahap

Belum ada: transfer kepemilikan saat exit/reap, reclamation address space
milik process, dan kewajiban O9b (task unbound memakai root kernel). Demo
CR3 tetap memakai task unbound; migrasinya menyusul bersama teardown di
N8.4.3.5.4.

## N8.4.3.5.4.2 — Transfer kepemilikan dan reklamasi

Klaim teardown tidak lagi mencari root; identitas ditentukan handle:

```c
int aspace_claim_teardown(uint32_t slot, uint64_t generation,
                          wos_task_id_t owner_pid, uint64_t expected_root,
                          aspace_t *out);
int aspace_free_retired(const aspace_t *a, wos_task_id_t owner_pid);
```

`aspace_claim_teardown` memverifikasi rentang slot, generation, state `LIVE`,
`owner_pid` bukan nol dan cocok, `expected_root` cocok, dan root bukan kernel —
semuanya dalam satu region `IF=0`. Gagal berarti registry tidak berubah.
Berhasil berarti `LIVE → RETIRED` dengan `owner_pid` dipertahankan sebagai
diagnostik.

`aspace_free_retired` menolak PID salah, generation basi, dan double free tanpa
membebaskan satu halaman pun; slot dibiarkan `RETIRED`.

`process_mark_dead_locked` memakai handle (`aspace_slot != NONE`) sebagai gate,
bukan cache root. Bila klaim gagal, metadata process **tidak** dibersihkan —
inkonsistensi dibiarkan terlihat oleh invariant checker (O1) alih-alih hilang
diam-diam, dan `proc_teardown_t` tidak menerima otoritas reclamation.

### Siklus hidup task terikat

`create → bind → exit → reap`: `memset` TCB → `mark_dead` mengklaim
`LIVE → RETIRED` dan menyalin `{slot, gen}` ke `proc_teardown_t` → `IF=1` →
`process_teardown` membebaskan dengan PID dari record → slot `FREE`, generation
naik. Bila masih ada task lain yang mereferensikan root, pembebasan ditolak dan
slot tetap `RETIRED`.

## N8.4.3.5.4.2.2 — Bukti QEMU siklus hidup task terikat

Demo terpisah (`-DWOS_DEMO_BOUND`) menjalankan siklus penuh pada QEMU:
`aspace_create` → `task_create_bound` → task berjalan pada CR3 privat →
`process_exit(42)` → bootstrap → `task_reap` → klaim `LIVE → RETIRED` →
reklamasi. Demo CR3 unbound yang lama tidak diubah.

Keluaran: `bound_lifecycle_ok = 1`, `bound_cr3_task != bound_cr3_kroot`,
`bound_back_ok = 1`, `bound_exit_status = 42`, `bound_proc_dead = 1`,
`bound_reg_free = 1`, `bound_owner_zero = 1`, `bound_pmm_ok = 1`,
`bound_gen_after = bound_gen_before + 1`.

### Kegagalan klaim saat teardown

Bila `aspace_claim_teardown()` gagal setelah TCB dibersihkan:

- metadata ownership process dipertahankan;
- process record menjadi `DEAD`;
- registry tetap `LIVE` dengan `owner_pid` lama;
- `proc_teardown_t` tidak menerima otoritas reclamation;
- `aspace_destroy()` dan `aspace_free_retired()` tidak dapat melanjutkan;
- tidak ada retry atau pemulihan otomatis.

Address space sengaja dibiarkan teralokasi agar tidak ada double-free atau
pembebasan tidak sah. Ini adalah **permanent leak-on-inconsistency** dan
pelanggaran invariant (O1) yang harus didiagnosis — bukan graceful recovery,
bukan recoverable, dan bukan self-healing. Kondisi ini tidak diharapkan pada
jalur normal karena binding memvalidasi dan menyimpan handle, generation, dan
root secara konsisten.

## N8.4.3.5.4.3.2 — O9b dan migrasi demo CR3

Invariant O9b (error code 43):

> `aspace_slot == NONE ∧ task state != UNUSED ⟹ ctx.cr3 == g_kernel_root`

Task tanpa address space wajib memakai root kernel. TCB `UNUSED` dikecualikan
karena `memset()` mengosongkan `ctx.cr3` setelah reap.

Setter `task_set_aspace_root()` menolak root privat untuk process tanpa
address space; handle kernel tetap diterima. Task terikat tetap hanya boleh
memakai root miliknya (O5).

`cr3_demo` dimigrasikan ke `task_create_bound()` pada ketiga fasenya: fase 1
memakai `aa`/`ab`, fase 2 membuat `aa2`/`ab2` baru setelah reklamasi fase 1,
fase 3 memverifikasi address space sudah direklamasi teardown (bukan
`aspace_destroy`). `bound_demo` tidak berubah.

## N8.4.3 — Ringkasan arsitektur address space (CLOSED)

### Siklus hidup registry

```
create -> LIVE --claim_teardown--> RETIRED --free_retired--> FREE (gen++)
```

- `FREE`: slot bebas; generation naik setiap reklamasi sehingga handle lama
  tidak pernah valid kembali.
- `LIVE`: root terpetakan. `owner_pid` boleh 0 (belum dimiliki) atau PID pemilik.
- `RETIRED`: diklaim untuk teardown; hanya `aspace_free_retired()` yang boleh
  membebaskannya.

### Otoritas

| Otoritas | Peran |
|---|---|
| Registry `g_slots[]` | identitas dan lifecycle: `{slot, gen}`, root, state, `owner_pid` |
| Record process `g_proc[]` | kepemilikan: `{aspace_slot, aspace_gen, aspace_pml4}` |
| `proc_teardown_t` | otoritas reklamasi setelah `process_mark_dead_locked()` |
| `t->ctx.cr3` | cache runtime untuk context switch — **bukan** otoritas |
| `p->aspace_pml4` | cache root untuk pemeriksaan konsistensi — **bukan** otoritas reklamasi |

### Transfer kepemilikan

- `task_exit()` **tidak** memindahkan kepemilikan. Ia menandai task
  `TERMINATED`, process `EXITING`, lalu beralih ke bootstrap.
- `task_release()` / `task_reap()` menjalankan seluruh rantai secara sinkron:
  `memset(t)` -> `process_mark_dead_locked()` -> `aspace_claim_teardown(slot,
  gen, pid, root, &h)` (`LIVE -> RETIRED`, `owner_pid` dipertahankan) ->
  `process_teardown()` -> `aspace_free_retired(&h, pid)`. `task_release()`
  memanggil `process_teardown()` langsung, bukan sekadar mengubah status.

### Invariant

- **O5** (error 37): untuk process yang memiliki address space,
  `p->aspace_pml4 == registry.root == t->ctx.cr3`.
- **O9b** (error 43): `aspace_slot == NONE && t->state != UNUSED`
  mengharuskan `t->ctx.cr3 == g_kernel_root`.

### Pemeriksaan sebelum reklamasi

`aspace_free_retired(handle, owner_pid)` menolak generation basi, state bukan
`RETIRED`, root nol, dan owner yang tidak cocok. `pre_free_ok(root)` menolak
root kernel, root yang sedang aktif (CR3 berjalan), pemindai referensi yang
tidak terdaftar, `task_root_in_use(root)`, `process_root_in_use(root)`, root
tidak sah, dan `PML4[1]` yang terisi. Kegagalan membiarkan slot `RETIRED`
(leak yang tercatat, bukan pembebasan spekulatif).

### Negative control dan mutation testing

NC1–NC5 dan hasil mutation testing ada di `TESTING.md` (bagian N8.4.3.5.4.4):
menghapus owner gate `aspace_destroy`, generation check claim, owner PID check
claim, expected-root check claim, dan owner check `free_retired` semuanya
menggagalkan assertion.

### Batasan

- **Kernel stack**: `kstack_va` selalu 0 dan belum dimiliki atau direklamasi;
  teardown menghitungnya sebagai `teardown_unsupported` bila non-nol.
- **IPC/sync**: tidak ada cleanup otomatis saat task berakhir.
- **Ring-3** belum didukung; validasi pointer syscall belum ada.
- **Identity mapping** `PML4[0]` masih dipertahankan.
- **Satu address space per process**; tidak ada multi-AS atau multi-thread.
- Tidak ada demand paging, COW, atau ELF loader.
- Reklamasi hanya lewat teardown; tidak ada API unbind.

## N8.4.3.6 — Guard shared-slot dan validasi range VMM

Guard di lapisan VMM (`kernel/src/vmm_guard.c`), dijalankan sebelum satu
tabel pun disentuh:

- Root kernel bebas memakai `PML4[0]` dan `PML4[511]`.
- Root privat: `PML4[511]` **selalu** ditolak (setengah kernel); `PML4[0]`
  ditolak selama child-table-nya masih menunjuk tabel fisik yang sama dengan
  kernel root. Setelah `aspace_create` berhenti menyalin `l4[0]` (N8.4.4),
  slot 0 otomatis menjadi privat tanpa mengubah `vmm.c`.
- Range divalidasi di muka: alignment VA/PA, overflow VA/PA/`pages*4096`,
  kanonik pada kedua endpoint, half yang sama (tidak melintasi canonical
  hole), dan seluruh indeks PML4 yang dilewati.

Root privat juga boleh memakai indeks high half `256..510` (VA kanonik
`0xFFFF_8000_0000_0000` ke atas) — dibuktikan `high_half_demo` pada
`PML4[300]`: map, walk, unmap, PMM kembali ke baseline.

`vmm_*_into` tetap menerima `root_phys` mentah dan **tidak** memvalidasi
ownership — validasi kepemilikan hanya ada di lapisan `aspace_*`. Guard ini
melindungi integritas subtree bersama, bukan kepemilikan root. Primitive
`paging_*_into` tidak berubah dan tetap memerlukan root yang sudah
tervalidasi oleh pemanggil.

## N8.4.4.1 — Direct Physical Map

Akses halaman page table tidak lagi bergantung pada identity mapping
`PML4[0]`. Seluruh API paging publik menerima alamat fisik; dereference
dilakukan lewat resolver dua fase:

- **Bootstrap**: identity resolver dipasang sebelum `vmm_build()`.
- **Physmap**: setelah `vmm_switch()` menulis CR3, resolver segera diganti ke
  direct physical map di `PML4[511]` PDPT[0..7] (base
  `0xFFFFFF8000000000`, 8 GiB, `P|RW|NX`, supervisor).

Physmap hanya memetakan run PFN dengan `pmm_state != RESERVED` — bitmap PMM
final adalah sumber kebenaran. Halaman MMIO (LAPIC/IOAPIC/SPCR) dan low
reserve direservasi di PMM sebelum alokasi pertama (`pmm_reserve`, atomik dua
tahap), sehingga tidak pernah masuk physmap dan tidak pernah dialokasikan
sebagai halaman page table. `PML4[0]` tetap dipertahankan pada substage ini.

`paging_collect_tables()` mengembalikan alamat fisik. `pmm_init()`/`mark_range()`
kini overflow-safe; descriptor invalid dilewati dan dicatat di
`pmm->invalid_desc`. ACPI/MADT dibaca sebelum `vmm_build()` dengan validasi
batas identity window 8 GiB dan fallback XSDT→RSDT; `apic_platform_check()`
menerima MAXPHYADDR (36..52) dan menolak bit reserved/mode tidak valid.

## N8.4.4.1 revisi — Targeted fixes (R1–R6)

- MADT menolak trailing byte dan kapasitas LAPIC/IOAPIC/ISO yang meluap
  (tanpa truncation).
- Kandidat alamat LAPIC/IOAPIC divalidasi terhadap memory map: tidak boleh
  tumpang tindih RAM `WOS_MEM_USABLE`; kandidat tidak valid dibuang dan
  jalur fallback APIC/PIC dipakai.
- SPCR diparse/di validasi (interface 16550, GAS 8-bit offset 0 access byte,
  port I/O 16-bit, MMIO dalam identity window) tanpa mengakses register;
  COM1 tetap early console. Rentang MMIO SPCR masuk rencana reservasi PMM,
  dipetakan UC dengan `vmm_map_mmio()` setelah CR3 final, diverifikasi PTE-nya
  (PCD|PWT + PAT UC) lewat walk nyata, baru UART SPCR diaktifkan; kegagalan
  apa pun kembali ke COM1.

## N8.4.4.1 revisi — ACPI-04 & ACPI-05

- MADT dengan kandidat IOAPIC tidak valid dianggap topology tidak lengkap;
  APIC tidak diinisialisasi dengan daftar parsial dan sistem memakai fallback
  PIC tanpa menyentuh MMIO APIC.
- Status kesiapan SPCR System I/O dipisahkan dari status verifikasi PTE UC;
  `spcr_uc_verified` hanya 1 untuk SPCR MMIO yang PTE UC-nya benar-benar
  terverifikasi.

## Temuan yang ditunda (status N7.7.6)

| ID | Lokasi | Ringkasan | Status |
|---|---|---|---|
| **F1** | `kernel/src/sync.c:149` | `mutex->acquisitions++` belum memakai saturating counter, sehingga counter diagnostik dapat overflow. S20 hanya membuktikan saturasi pada jalur `wos_mutex_lock()`, **bukan** `wos_mutex_try_lock()` | **Deferred** — menunggu patch terpisah; bukan blocker teknis penutupan |
| **G1** | `tests/test_integration.c` (X02) | urutan pesan per produsen tidak diassert FIFO (hanya keanggotaan + duplikat) | Terbuka |
| **G2** | X02 | `posts`/`waits` absolut tidak diassert; konservasi diuji lewat persamaan + `count` akhir | Terbuka |
| **G3** | X02 | partisipasi konsumen (4/4) ditegakkan driver, bukan assertion langsung | Terbuka |

## Deviasi dan batasan yang perlu diketahui

1. **Identitas 0–8 GiB** dibangun loader dengan 2 MiB pages; alokasi di atas
   itu ditolak dengan pesan fatal.
2. **Framebuffer dipetakan `PCD` saja**, yang dengan PAT default berarti
   **UC- pada level PAT** (bukan UC, bukan WC). Untuk buffer tampilan ini aman:
   tidak ada data yang disimpan di cache dan tidak ada efek samping baca.
   Write-combining tetap belum mungkin tanpa PAT kustom.
3. **Grid terminal dibatasi 320×100 sel** (statis, belum ada heap).
4. **Page table loader** sudah tidak dipakai setelah migrasi CR3, tetapi belum
   dibebaskan: ditandai `WOS_MEM_LOADER` dan 12 halaman (~48 KiB) tertahan.
5. **Belum ada initrd**; field `initrd_*` selalu nol.
6. **UART MMIO** mengasumsikan register 8-bit stride 1.
7. **Interrupt global belum pernah diaktifkan** — tidak ada `sti`, timer,
   maupun IRQ perangkat. LAPIC sudah dikonfigurasi tetapi software-disabled;
   PIC di-remap dan dimask.
8. **IST tidak dipakai**; TSS hanya menyediakan RSP0 untuk transisi ring 0 (N8).
9. **Tidak ada unwinder**; dump menyebutkan hal ini secara eksplisit.
10. **Verifikasi hanya di QEMU + OVMF**, dengan dua model CPU (`default`, `max`).
11. **Keyboard hanya PS/2 lewat i8042.** Perangkat USB-only memerlukan xHCI +
    HID dan tidak didukung. Di QEMU, i8042 selalu ada; jalur "tanpa controller"
    diverifikasi lewat build `-DWOS_FAULT_NO_PS2`.
12. **Kursor selalu di akhir baris.** Panah kiri/kanan belum menggeser kursor,
    belum ada Insert/Delete, dan belum ada key repeat.
13. **Tab hanya melengkapi nama perintah**, bukan argumen atau path.
14. **Tidak ada input dari serial**: konsol serial tetap keluaran saja.
15. **Hanya xAPIC.** x2APIC dilaporkan `x2apic-belum-didukung` dan membuat
    kernel memakai fallback PIC. MSI/MSI-X belum ada; routing hanya lewat pin
    I/O APIC.
16. **Local APIC hanya diaktifkan software bila timer siap** (`SVR.EN=1` di
    `timer_init`). Kalau kalibrasi gagal, APIC tetap software-disabled.
17. **MMIO APIC dipetakan pada jendela identitas**, bukan VA khusus, supaya
    tidak ada alias dengan cache type berbeda. Ini bergantung pada identity
    0–8 GiB yang masih dipertahankan.
18. **IRQ1 aktif** sejak N7.5d; polling hanya dipakai bila IRQ1 gagal
    diaktifkan atau PS/2 tidak tersedia.
19. **Interrupt global aktif sejak N7.5c.** Dua sumber di-unmask: LAPIC timer
    (vektor `0x40`) dan I/O APIC redirection entry 1 (IRQ1, vektor `0x31`).
    Entry 0 dan 2–23 tetap masked, PIC `IMR=0xFF`.
20. **Tick bukan waktu dinding.** Tick counter 100 Hz tidak dikoreksi NTP/RTC,
    tidak menghitung waktu saat interrupt mati, dan belum dipakai untuk
    preemption. Tidak ada scheduler.
21. **Laju tick terukur bergantung host.** Frekuensi yang dikonfigurasi tepat
    100 Hz, tetapi di bawah TCG QEMU dapat menunda pengiriman timer periodik:
    hasil ukur 62–100 Hz tergantung beban host. `timer_rate_ok` hanya
    diagnostik di build trace.
22. **Kalibrasi bergantung pada PIT 8254.** Perangkat tanpa PIT (atau PIT yang
    tidak menanggapi) membuat timer tidak dinyalakan — kernel tetap boot dengan
    IF=0.
23. **MTRR belum dibaca maupun divalidasi.** Semua tipe cache yang dilaporkan
    (`pat_mmio_type`, `cache_*_type`) adalah tipe yang **dipilih PAT**; tipe
    efektif juga mempertimbangkan MTRR. Log mencetak `mtrr_audited = 0`.
24. **Satu handler per vector.** Tidak ada dukungan shared IRQ: klaim kedua
    untuk GSI atau vector yang sama ditolak, dan penolakan tidak mengubah
    resource pertama.
25. **Jendela storm bersifat absolut**, bukan rate-normalized. `irqres_poll()`
    dipanggil dari loop idle, jadi jendela bisa memanjang bila kernel sibuk dan
    ambang efektif ikut turun. Pada laju ketik terukur (46–200 IRQ/s) margin
    masih ≥10× terhadap ambang 2000.
26. **Worker diperiksa sekali per bangun dari HLT** (sebelumnya: setiap
    iterasi busy-loop). Dengan queue kosong itu satu critical section pendek
    per wakeup (~100/detik saat timer 100 Hz), jadi `kwork_run_calls` kini
    tumbuh ~100/detik, bukan jutaan; angkanya tetap bukan ukuran beban kerja.
27. **Budget membatasi jumlah callback, bukan durasi.** Callback yang lambat
    menunda callback berikutnya dan seluruh iterasi loop; tidak ada preemption.
28. **Tidak ada prioritas, coalescing, atau cancellation.** Satu entri = satu
    pemanggilan callback; pekerjaan yang sudah masuk tidak dapat dibatalkan.
29. **Pointer `context` tidak divalidasi.** Queue tidak mengetahui masa hidup
    objek; pointer ke stack lokal yang sudah keluar cakupannya menjadi dangling
    dan merupakan bug pemanggil.
30. **Scheduler cooperative, bukan preemptive.** Tidak ada time slicing,
    prioritas, atau preemption: task hanya berpindah saat memanggil
    `task_yield()` atau berakhir. Satu slice berjalan sampai yield/exit, jadi
    task yang tidak pernah yield akan memblokir task lain.
31. **Satu slice per iterasi loop.** Task tidak berjalan bersamaan; bootstrap
    menjalankan satu task pada satu waktu dan kembali ke loop di antara slice.
32. **Task tidak memiliki isolasi FPU/SIMD.** Context switch hanya menyimpan
    register general-purpose; build memakai `-mgeneral-regs-only` sehingga
    kernel tidak menghasilkan instruksi vektor, tetapi task yang tetap memakai
    FP/vektor akan merusak state context lain.
33. **Tidak ada task bersarang.** `task_run_once()` menolak pemanggilan dari
    dalam task; dispatch hanya berjalan di bootstrap.
34. **Canary bukan guard page.** Hanya mendeteksi kerusakan yang mencapai dua
    word di dasar alokasi; overflow yang berhenti di tengah stack tidak
    terdeteksi.
35. **`task_release()` bukan task exit.** Hanya membebaskan slot yang tidak
    sedang berjalan; tidak ada perpindahan context maupun penjadwalan ulang.
36. **Stack task memakai heap yang sama** dengan subsistem lain (2 MiB). 32
    task dengan stack maksimum menghabiskan 1 MiB; kombinasi lain dibatasi oleh
    sisa heap, bukan oleh `WOS_TASK_STACK_MAX`.

## Lisensi

WowokOS Next didistribusikan di bawah **GNU General Public License versi 3**
(GPLv3). Teks lengkap ada di `LICENSE`.

Pengecualian: `kernel/src/font8x16.c` dihasilkan dari **GNU Unifont 16.0.01**
(GPLv2+ dengan *font embedding exception*, juga OFL 1.1) dan tetap tunduk pada
ketentuan Unifont tersebut — atribusi: <https://unifoundry.com/unifont/>.
Karena Unifont berlisensi "GPL v2 atau lebih baru", ketentuannya kompatibel
dengan GPLv3. Rincian ada di `THIRD_PARTY.md`.

## Langkah berikutnya

Menunggu review N7.5e.1. Belum ada milestone berikutnya yang dimulai.
