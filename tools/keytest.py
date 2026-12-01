#!/usr/bin/env python3
"""Menjalankan sesi input keyboard di QEMU lewat QMP sendkey.

QEMU harus dijalankan dengan console grafis (VNC headless) agar `sendkey`
punya tujuan; `-display none` tidak menyediakan console input.
"""
import argparse
import json
import os
import socket
import subprocess
import sys
import time


class Qmp:
    def __init__(self, port, timeout=20):
        deadline = time.time() + timeout
        while True:
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=3)
                break
            except OSError:
                if time.time() > deadline:
                    raise RuntimeError("tidak dapat terhubung ke QMP")
                time.sleep(0.2)
        self.f = self.s.makefile("rwb")
        self.f.readline()  # salam QMP
        self._cmd({"execute": "qmp_capabilities"})

    def _cmd(self, msg):
        self.f.write(json.dumps(msg).encode() + b"\n")
        self.f.flush()
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError("koneksi QMP terputus")
            try:
                resp = json.loads(line.decode())
            except ValueError:
                continue
            if "event" in resp:
                continue
            if "error" in resp:
                raise RuntimeError(f"QMP error: {resp['error']}")
            return resp

    def sendkey(self, keys, hold=10):
        # QMP memakai nama "send-key" dengan entri QKeyValue, bukan "sendkey".
        values = [{"type": "qcode", "data": k} for k in keys]
        self._cmd({"execute": "send-key",
                   "arguments": {"keys": values, "hold-time": hold}})

    def close(self):
        try:
            self.f.close()
            self.s.close()
        except OSError:
            pass


def wait_marker(path, marker, timeout):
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


def type_text(q, text, delay):
    for ch in text:
        if ch == " ":
            q.sendkey(["spc"])
        elif ch.isupper():
            q.sendkey(["shift", ch.lower()])
        else:
            q.sendkey([ch])
        time.sleep(delay)


INPUT_SCENARIO = [
    # N7.6c.4: task pembaca input. Dijalankan PERTAMA supaya antrean tap masih
    # utuh (kapasitas 32 event) dan hitungan event deterministik: "inputtask"
    # 9 tombol + Enter = 10 tombol = 20 event (make + break).
    ("type", "inputtask"), ("key", "ret"),
    # perintah dasar
    ("type", "echo halo dunia"), ("key", "ret"),
    # shift: A dan C besar
    ("type", "echo "), ("send", ["shift", "a"]), ("type", "b"),
    ("send", ["shift", "c"]), ("key", "ret"),
    # caps lock
    ("type", "echo "), ("key", "caps_lock"), ("type", "caps"),
    ("key", "caps_lock"), ("key", "ret"),
    # backspace: "abcX" -> "abc", lalu tambah "yz"
    ("type", "echo abcX"), ("key", "backspace"), ("type", "yz"), ("key", "ret"),
    # tab completion: "he" -> "help"
    ("type", "he"), ("key", "tab"), ("key", "ret"),
    # riwayat: dua perintah, lalu Up Up untuk mengulang yang pertama
    ("type", "echo satu"), ("key", "ret"),
    ("type", "echo dua"), ("key", "ret"),
    ("key", "up"), ("key", "up"), ("key", "ret"),
    # buffer penuh: 140 karakter pada buffer 128
    ("type", "x" * 140), ("key", "ret"),
    # riwayat lengkap
    ("type", "hist"), ("key", "ret"),
    # stress: 300 karakter berturut-turut (N7.5e)
    ("type", "y" * 300), ("key", "ret"),
    # status work queue + bukti handoff ISR -> worker (N7.5f).
    # Dijalankan SEBELUM "irq" supaya seluruh tombol sesi ini ikut terhitung
    # oleh statistik interrupt di bawah.
    # N7.6c.4: pemanggilan kedua membuktikan task pembaca pertama sudah direap
    # (stat used=0, stack_bytes=0, reaped bertambah) sebelum task baru dibuat.
    ("type", "inputtask"), ("key", "ret"),
    ("type", "work"), ("key", "ret"),
    # status idle loop + HLT (N7.6a)
    ("type", "idle"), ("key", "ret"),
    # statistik interrupt keyboard (N7.5d/N7.5e)
    ("type", "irq"), ("key", "ret"),
]

# N7.7.5.4: keyboard -> IPC. F1/F2/F3 tidak menghasilkan karakter (ch=0),
# jadi tidak mengotori buffer baris shell, tetapi tetap menjadi event IRQ1.
IPC_KBD_SCENARIO = [
    # attach queue kapasitas 1 tanpa konsumen; percobaan kedua harus ditolak
    ("type", "ipckbd"), ("key", "ret"),
    ("type", "ipckbd"), ("key", "ret"),
    # 3 tombol = 6 event; 1 tersimpan, 5 dibuang (deterministik: tak ada
    # konsumen yang menguras).
    ("key", "f1"), ("key", "f2"), ("key", "f3"),
    ("type", "ipckbd stat"), ("key", "ret"),
    # dua konsumen dibuat; masing-masing menguras sisa lalu BLOCKED
    ("type", "ipckbd run"), ("key", "ret"),
    ("type", "ipckbd run"), ("key", "ret"),
    # percobaan ketiga: kapasitas konsumen (2) sudah terpakai task hidup
    ("type", "ipckbd run"), ("key", "ret"),
    # IRQ1 menerbitkan event dan membangunkan receiver yang tertidur
    ("type", "ab"), ("key", "ret"),
    ("type", "ipckbd stat"), ("key", "ret"),
    # akuntansi IRQ1/EOI setelah publikasi
    ("type", "irq"), ("key", "ret"),
]

SCENARIOS = {
    "input": INPUT_SCENARIO,
    "ipc-kbd": IPC_KBD_SCENARIO,
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", required=True)
    ap.add_argument("--code", required=True)
    ap.add_argument("--vars", required=True)
    ap.add_argument("--esp", required=True)
    ap.add_argument("--serial", required=True)
    ap.add_argument("--qmp-port", type=int, default=4566)
    ap.add_argument("--vnc", default="127.0.0.1:7")
    ap.add_argument("--boot-timeout", type=float, default=90)
    ap.add_argument("--key-delay", type=float, default=0.05)
    ap.add_argument("--step-delay", type=float, default=0.15)
    ap.add_argument("--scenario", choices=sorted(SCENARIOS), default="input")
    ap.add_argument("--screenshot")
    args = ap.parse_args()

    if os.path.exists(args.serial):
        os.remove(args.serial)

    cmd = [
        args.qemu,
        "-machine", "q35",
        "-m", "512",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.code}",
        "-drive", f"if=pflash,format=raw,file={args.vars}",
        "-drive", f"format=raw,file=fat:rw:{args.esp},media=disk",
        "-vnc", args.vnc,
        "-serial", f"file:{args.serial}",
        "-qmp", f"tcp:127.0.0.1:{args.qmp_port},server,nowait",
        "-no-reboot",
    ]
    proc = subprocess.Popen(cmd)
    try:
        if not wait_marker(args.serial, "wos> ", args.boot_timeout):
            print("GAGAL: prompt shell tidak muncul", file=sys.stderr)
            return 1
        time.sleep(0.4)

        scenario = SCENARIOS[args.scenario]
        q = Qmp(args.qmp_port)
        try:
            for kind, val in scenario:
                if kind == "type":
                    type_text(q, val, args.key_delay)
                elif kind == "send":
                    q.sendkey(val)
                elif kind == "key":
                    q.sendkey([val])
                time.sleep(args.step_delay)
            keys_sent = 0
            for step in scenario:
                if step[0] == "type":
                    keys_sent += len(step[1])
                elif step[0] == "send":
                    keys_sent += len(step[1])
                elif step[0] == "key":
                    keys_sent += 1
            print(f"keys_sent = {keys_sent}")

            time.sleep(1.5)

            if args.screenshot:
                ppm = args.screenshot + ".ppm"
                if os.path.exists(ppm):
                    os.remove(ppm)
                q._cmd({"execute": "screendump",
                        "arguments": {"filename": ppm.replace(chr(92), "/")}})
                time.sleep(0.6)
                from screenshot import ppm_to_png
                pw, ph = ppm_to_png(ppm, args.screenshot)
                print(f"ok  {args.screenshot}  {pw}x{ph}")
        finally:
            q.close()

        print(f"ok  sesi selesai, log: {args.serial}")
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())
