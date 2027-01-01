#!/usr/bin/env python3
"""Headless QEMU smoke test for proOS (Virtio-GPU + PIT 250Hz + mouse)."""
import os
import struct
import subprocess
import sys
import tempfile
import time
import zlib

img = sys.argv[1] if len(sys.argv) > 1 else "build/proos.img"
out_png = "build/qemu_test.png"

with tempfile.TemporaryDirectory() as tmp:
    fifo_base = os.path.join(tmp, "mon")
    os.mkfifo(fifo_base + ".in")
    os.mkfifo(fifo_base + ".out")
    ppm_path = os.path.join(tmp, "screen.ppm")

    cmd = [
        "qemu-system-i386",
        "-m", "256",  # proOS targets a 256 MiB machine (see kernel/memory.c)
        "-vga", "none",
        "-device", "virtio-gpu-pci",
        "-device", "e1000,netdev=net0",
        "-netdev", "user,id=net0",
        "-drive", f"format=raw,file={img}",
        "-display", "none",
        "-serial", "stdio",
        "-monitor", f"pipe:{fifo_base}",
        "-d", "guest_errors,cpu_reset",
        "-no-reboot",
        "-no-shutdown",
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        with open(fifo_base + ".in", "w") as mon_in:
            time.sleep(2.5)
            for _ in range(15):
                mon_in.write("mouse_move 6 -4\n")
                mon_in.flush()
                time.sleep(0.05)
            time.sleep(0.5)
            mon_in.write(f"screendump {ppm_path}\n")
            mon_in.write("quit\n")
            mon_in.flush()
            out, err = proc.communicate(timeout=6)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate()

    checks = [
        ("PIT 250 Hz preserved", "pit.driver: preserving kernel PIT at 250+ Hz" in out),
        ("Virtio-GPU 2D ready", "virtio-gpu: 2D driver ready" in out),
        ("Double-buffered scanout", "virtio-gpu: double-buffered scanout enabled" in out),
        ("No Virtio queue timeout", "queue submit timed out" not in out),
        ("No descriptor mismatch", "descriptor id mismatch" not in out),
        ("e1000 link up", "e1000: link up" in out),
        ("DHCP lease configured", "netd: DHCP lease configured" in out),
        ("No kernel ERROR logs", " ERROR (" not in out),
        ("No CPU triple fault", "Triple fault" not in err),
        ("Screenshot captured", os.path.exists(ppm_path) and os.path.getsize(ppm_path) > 1000),
    ]

    ok = True
    for name, passed in checks:
        status = "PASS" if passed else "FAIL"
        print(f"[{status}] {name}")
        if not passed:
            ok = False

    if os.path.exists(ppm_path) and os.path.getsize(ppm_path) > 1000:
        with open(ppm_path, "rb") as f:
            f.readline()
            w, h = map(int, f.readline().strip().split())
            f.readline()
            raw = f.read()
        def chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        rows = b"".join(b"\x00" + raw[y * w * 3 : (y + 1) * w * 3] for y in range(h))
        with open(out_png, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n")
            f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
            f.write(chunk(b"IDAT", zlib.compress(rows, 1)))
            f.write(chunk(b"IEND", b""))
        print(f"[INFO] Saved {out_png} ({w}x{h})")

    if not ok:
        print("=== SERIAL LOG ===")
        print(out)
        sys.exit(1)
    print("[PASS] All QEMU smoke checks passed!")
