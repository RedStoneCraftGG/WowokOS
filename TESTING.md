# Hasil pengujian — baseline N1–N3

Tag: `wos-next-n1-n3-bootok`
Spesifikasi acuan: WOS-N0 rev 0.2

## Lingkungan uji

| Komponen | Versi |
|---|---|
| Host | Windows, Git Bash (MSYS) |
| Compiler | clang 18.1.8 (`llvm-mingw-20240619-ucrt-x86_64`) |
| Linker | LLD 18.1.8 (`ld.lld -flavor gnu` untuk kernel, `-flavor link` untuk PE) |
| Emulator | QEMU 11.1.0 (`qemu-system-x86_64`, mesin `q35`) |
| Firmware | OVMF `edk2-stable202605` (code.fd + salinan vars.fd per run) |
| RAM guest | 512 MiB, 1 vCPU |
| GOP | 1280×800, `PixelBlueGreenRedReserved8BitPerColor`, pitch 5120 |

## Cara menjalankan

```bash
bash scripts/ci.sh      # build + boot positif + boot negatif + assert
bash scripts/repro.sh   # dua clean build + dua boot, bandingkan artefak & log
```

## Hasil

### 1. Build bersih

```
bash scripts/ci.sh
  ok  build.sh
  ok  qemu exit code 33
  ok  BOOTOK muncul tepat satu kali
  ok  validasi BootInfo tercatat
  ok  kernel dieksekusi di higher-half
  ok  kernel dimuat di p_paddr (2 MiB)
  ok  DescriptorSize asli dipertahankan
  ok  format piksel GOP terbaca
  ok  urutan: validasi(22) < higher-half(26) < memmap(59) < BOOTOK(76)
  ok  panic exit code 65
  ok  panic tepat pada pelanggaran magic
  ok  BOOTOK tidak tercetak saat BootInfo rusak
semua assert lulus
```

### 2. Reproducibility

Dua clean build berturut-turut:

```
KERNEL.ELF   94671694906d85b48f9410e375b9f2f35d98c4093417500190f09502173597e0
BOOTX64.EFI  644123590c0ab137044f3c82d7188497ffb91db5d2273b1305a0c9cd320f1c1f
```

- Artefak **byte-identik** antar build.
- Log serial **identik** antar boot (termasuk alamat fisik yang dialokasikan).
- Sebelum baseline ini, `BOOTX64.EFI` tidak reproducible karena `lld-link`
  menanam `TimeDateStamp` PE. Diperbaiki dengan `-timestamp:0` pada `build.sh`.

Catatan: reproducibility ini berlaku untuk toolchain dan konfigurasi QEMU di
atas. Perubahan versi clang/lld/OVMF dapat mengubah hash artefak maupun layout
memori guest.

### 3. Audit: kapan `BOOTOK` boleh tercetak

`BOOTOK` hanya bisa tercapai lewat satu jalur di `kernel_main`:

1. `console_init()`
2. Enam pemeriksaan berurutan: `bi != NULL`, magic, major version, `size`,
   checksum, `memmap_desc_size`. Setiap kegagalan memanggil `kpanic()` yang
   mencetak `[PANIC]` lalu **berhenti permanen** (`cli; hlt`), sehingga alur
   tidak mungkin berlanjut ke `BOOTOK`.
3. Dump seluruh field BootInfo, termasuk konsumsi memory map (`usable_bytes`).
4. Baru setelah itu `BOOTOK` dicetak.

Bukti tambahan bahwa kernel benar-benar berjalan di higher-half: entry point
kernel berada di `0xFFFFFFFF80000000`, dan `kernel_entry_runtime` yang dicetak
adalah `0xffffffff80000020` — nilai tersebut hanya bisa dieksekusi jika
pemetaan higher-half dari loader bekerja.

**Uji negatif** membuktikan hal ini secara langsung, bukan hanya lewat inspeksi:
loader dibangun dengan `-DWOS_FAULT_BOOTINFO` yang merusak `bi->magic` tepat
sebelum handoff. Hasil: kernel panic `magic BootInfo tidak cocok`, `BOOTOK`
tidak tercetak, dan QEMU keluar dengan kode 65 (bukan 33). Uji ini otomatis
dijalankan `scripts/ci.sh` dan build normal dipulihkan di akhir.

Kode keluar QEMU:

| Kode | Arti |
|---|---|
| 33 | boot sukses sampai `BOOTOK` |
| 65 | kernel panic (kontrak dilanggar) |
| 124 | timeout, tidak ada `isa-debug-exit` |

## Keterbatasan yang diketahui

1. **Hanya QEMU + OVMF.** Belum diuji pada VMware UEFI maupun perangkat keras
   fisik. Boot sukses di QEMU tidak membuktikan kompatibilitas hardware.
2. **Identitas 0–8 GiB** dibangun loader dengan 2 MiB pages. Mesin dengan RAM
   besar atau alokasi di atas 8 GiB akan ditolak dengan pesan fatal, bukan
   ditangani.
3. **Framebuffer dipetakan UC (PCD)**, bukan write-combining. WC memerlukan
   konfigurasi PAT yang belum ada.
4. **Page table loader** masih ditandai `WOS_MEM_LOADER`; kernel wajib
   menganggapnya hidup sampai CR3 diganti di N7.
5. **Belum ada initrd.** Field `initrd_*` selalu nol, flag tidak diset.
6. **Runtime services tidak dipakai** dan tidak dipetakan. Tidak ada
   `SetVirtualAddressMap`.
7. **Serial diasumsikan COM1 `0x3F8`** dengan uji loopback. SPCR belum dibaca
   (dikerjakan di N4).
8. **Belum ada output grafis.** GOP hanya dikumpulkan dan dipetakan; belum ada
   renderer (N4).
9. **Verifikasi checksum RSDP** belum dilakukan; RSDP hanya ditemukan lewat
   configuration table.
10. **Reproducibility** terikat pada toolchain dan konfigurasi QEMU yang
    tercatat di atas.

## Yang belum diuji (dan tidak diklaim)

- Boot pada perangkat keras dengan Secure Boot aktif.
- Keyboard, timer, interrupt, syscall — belum ada implementasinya.
- Perilaku saat GOP `PixelBltOnly` atau `PixelBitMask` (ditangani di N4).
