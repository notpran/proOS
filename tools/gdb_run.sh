#!/usr/bin/env bash
# Build with debug symbols, start QEMU with the GDB stub, then attach GDB.
# Extra arguments go to gdb, e.g.:
#   tools/gdb_run.sh -batch -ex "break kmain" -ex continue -ex bt -ex detach
set -euo pipefail

img="${PROOS_IMG:-build/proos.img}"
make DEBUG=1 -j4 "$img" >/dev/null

qemu-system-i386 \
    -m 256 \
    -vga none -device virtio-gpu-pci \
    -drive "format=raw,file=${img}" \
    -serial file:/tmp/proos_gdb_serial.log \
    -no-reboot -no-shutdown -s -S \
    >/tmp/proos_gdb_qemu.log 2>&1 &
qemu_pid=$!
trap 'kill "${qemu_pid}" 2>/dev/null || true' EXIT

sleep 2
gdb -q -x tools/gdb_kernel.gdb "$@"
