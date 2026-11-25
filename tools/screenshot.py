#!/usr/bin/env python3
"""Ambil screenshot framebuffer WowokOS lewat monitor QEMU.

Dipakai oleh scripts/screenshot.sh. Menunggu marker BOOTOK di log serial,
lalu mengirim perintah `screendump` ke monitor QEMU dan mengubah hasil PPM
menjadi PNG.
"""
import argparse
import os
import socket
import struct
import subprocess
import sys
import time
import zlib
import json


def wait_for_marker(path, marker, timeout):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(path):
            try:
                with open(path, "r", encoding="utf-8", errors="replace") as f:
                    if marker in f.read():
                        return True
            except OSError:
                pass
        time.sleep(0.2)
    return False


def qmp_command(port, commands, timeout=20):
    """Kirim perintah QMP dan kembalikan respons terakhir.

    QMP dipakai (bukan monitor HMP) karena protokolnya berbasis JSON dan
    tidak bergantung pada readline/echo, sehingga lebih andal di Windows.
    """
    deadline = time.time() + timeout
    while True:
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=2)
            break
        except OSError:
            if time.time() > deadline:
                raise RuntimeError("tidak dapat terhubung ke QMP QEMU")
            time.sleep(0.2)

    f = s.makefile("rwb")
    f.readline()  # salam QMP
    responses = []
    for cmd in commands:
        f.write(json.dumps(cmd).encode() + b"\n")
        f.flush()
        while True:
            line = f.readline()
            if not line:
                raise RuntimeError("koneksi QMP terputus")
            try:
                msg = json.loads(line.decode())
            except ValueError:
                continue
            if "event" in msg:
                continue
            responses.append(msg)
            break
    f.close()
    s.close()
    return responses


def ppm_to_png(ppm_path, png_path):
    with open(ppm_path, "rb") as f:
        data = f.read()
    if not data.startswith(b"P6"):
        raise RuntimeError("bukan PPM P6")
    # parse header: P6 <w> <h> <maxval>\n
    fields = []
    i = 2
    while len(fields) < 3:
        while i < len(data) and data[i:i + 1].isspace():
            i += 1
        if data[i:i + 1] == b"#":
            while data[i:i + 1] not in (b"\n", b""):
                i += 1
            continue
        start = i
        while i < len(data) and not data[i:i + 1].isspace():
            i += 1
        fields.append(int(data[start:i]))
    i += 1
    width, height, _maxval = fields
    rgb = data[i:i + width * height * 3]

    raw = b"".join(b"\x00" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))

    def chunk(tag, payload):
        c = struct.pack(">I", len(payload)) + tag + payload
        return c + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6))
    png += chunk(b"IEND", b"")
    with open(png_path, "wb") as f:
        f.write(png)
    return width, height


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", required=True)
    ap.add_argument("--code", required=True)
    ap.add_argument("--vars", required=True)
    ap.add_argument("--esp", required=True)
    ap.add_argument("--serial", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--png", required=True)
    ap.add_argument("--marker", default="BOOTOK")
    ap.add_argument("--port", type=int, default=4555)
    ap.add_argument("--timeout", type=float, default=90)
    args = ap.parse_args()

    for p in (args.serial, args.out, args.png):
        if os.path.exists(p):
            os.remove(p)

    cmd = [
        args.qemu,
        "-machine", "q35",
        "-m", "512",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.code}",
        "-drive", f"if=pflash,format=raw,file={args.vars}",
        "-drive", f"format=raw,file=fat:rw:{args.esp},media=disk",
        "-display", "none",
        "-serial", f"file:{args.serial}",
        "-qmp", f"tcp:127.0.0.1:{args.port},server,nowait",
        "-no-reboot",
    ]
    proc = subprocess.Popen(cmd)
    try:
        if not wait_for_marker(args.serial, args.marker, args.timeout):
            print(f"GAGAL: marker {args.marker!r} tidak muncul di log serial", file=sys.stderr)
            return 1
        time.sleep(1.0)
        resp = qmp_command(args.port, [
            {"execute": "qmp_capabilities"},
            {"execute": "screendump",
             "arguments": {"filename": args.out.replace(chr(92), "/")}},
        ])
        if any("error" in r for r in resp):
            print(f"GAGAL: QMP error {resp}", file=sys.stderr)
            return 1
        for _ in range(50):
            if os.path.exists(args.out) and os.path.getsize(args.out) > 0:
                break
            time.sleep(0.1)
        if not os.path.exists(args.out):
            print("GAGAL: screendump tidak menghasilkan file", file=sys.stderr)
            return 1
        w, h = ppm_to_png(args.out, args.png)
        print(f"ok  {args.png}  {w}x{h}")
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())
