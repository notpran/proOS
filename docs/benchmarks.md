# proOS benchmarks

Run `bench` in the shell to measure the running kernel. Run one section with
`bench cpu`, `bench ram`, `bench disk`, `bench net` or `bench threads`.

| Section | What it measures | How |
|---------|------------------|-----|
| `cpu` | ALU throughput, cycles per operation, estimated clock | Loop over an LCG mix timed with `rdtsc`, calibrated against the 250 Hz PIT |
| `ram` | Memory write, read and copy bandwidth in MiB/s | 256 KiB buffers, 32 passes, byte-for-byte copy verification |
| `disk` | VFS RAMFS write/read, boot FAT16 read, raw block device read | 64 iterations each, content/signature verification (MBR `0x55AA` at LBA 0) |
| `net` | Interface list, MAC, link state, e1000 TX/RX counters, raw frame TX rate | Sends 256 broadcast frames with experimental ethertype `0x88B5`, polls the ring |
| `threads` | Kernel thread spawn and combined worker throughput | Spawns up to 4 kernel threads, each with a fixed ALU loop |

All timings use guest time. `rdtsc` is calibrated against PIT ticks, so the
numbers are only comparable between runs on the same QEMU/host setup. The
kernel is built without optimization flags (`-O0` in the Makefile), so absolute
numbers are low compared with an optimized build.

## What each benchmark checks

- RAM copy compares source and destination after the copy and reports a bug if
  any byte differs.
- RAMFS writes a 1023-byte pattern, reads it back 64 times and compares the
  full buffer.
- The FAT test reads `/Volumes/Disk0/README.TXT` 64 times.
- The block device test reads 16 sectors from LBA 0 of the first non-partition
  block device and checks the MBR signature.
- The network test reports TX/RX counters and the link state from e1000 before
  timing a raw frame burst.

## Multi-core and multi-threading

The `cpu` section prints the logical processor count reported by CPUID and
states that the kernel uses one core. `threads` shows that the scheduler runs
multiple threads/processes on that one core. There is no APIC, ACPI MADT or SMP
startup code in this kernel, so extra cores are not started. Multi-threading is
supported; multi-core execution is not.

## Bugs fixed alongside the benchmark

- `e1000`: RX ring `RDT` was written with the consumed descriptor index before
  advancing the head, leaving one descriptor owned by the NIC. It now advances
  the head first and writes the new head to `RDT`.
- `blockdev`: `lba + count` bounds check could overflow `uint64`. It now uses a
  subtraction-based check.
- `partition`: same overflow fix for partition bounds.
- `ata`: PIO read/write now rejects LBA28 requests past `0x0FFFFFFF` instead of
  silently truncating the LBA registers.
