#include "bench.h"

#include <stddef.h>
#include <stdint.h>

#include "blockdev.h"
#include "e1000.h"
#include "klog.h"
#include "memory.h"
#include "net.h"
#include "pit.h"
#include "proc.h"
#include "vga.h"
#include "vfs.h"

#define BENCH_CPU_ITERS       300000u
#define BENCH_RAM_BLOCK       (256u * 1024u)
#define BENCH_RAM_PASSES      32u
#define BENCH_DISK_ITERS      64u
#define BENCH_BLOCK_SECTORS   16u
#define BENCH_NET_FRAMES      256u
#define BENCH_THREAD_MAX      4u
#define BENCH_THREAD_ITERS    150000u
#define BENCH_PIT_HZ          250u
#define BENCH_THREAD_TIMEOUT  2000u

static uint64_t bench_sink;
static volatile uint32_t bench_workers_done;

/* Unsigned 64-bit divide without libgcc helpers. */
static uint64_t bench_divmod(uint64_t value, uint64_t divisor, uint64_t *remainder)
{
    uint64_t quotient = 0;
    uint64_t rem = 0;

    if (divisor == 0)
    {
        if (remainder)
            *remainder = 0;
        return 0;
    }

    for (int bit = 63; bit >= 0; --bit)
    {
        rem = (rem << 1) | ((value >> bit) & 1ULL);
        if (rem >= divisor)
        {
            rem -= divisor;
            quotient |= (1ULL << bit);
        }
    }

    if (remainder)
        *remainder = rem;
    return quotient;
}

static inline uint64_t bench_rdtsc(void)
{
    uint32_t low;
    uint32_t high;
    __asm__ __volatile__("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

static size_t bench_append_text(char *dst, size_t pos, size_t cap, const char *text)
{
    if (!text)
        return pos;
    while (*text && pos + 1 < cap)
        dst[pos++] = *text++;
    dst[pos] = '\0';
    return pos;
}

static size_t bench_append_u64(char *dst, size_t pos, size_t cap, uint64_t value)
{
    char temp[24];
    size_t len = 0;

    if (value == 0)
        temp[len++] = '0';
    else
    {
        while (value > 0 && len < sizeof(temp))
        {
            uint64_t rem = 0;
            value = bench_divmod(value, 10, &rem);
            temp[len++] = (char)('0' + (int)rem);
        }
    }
    while (len > 0 && pos + 1 < cap)
        dst[pos++] = temp[--len];
    dst[pos] = '\0';
    return pos;
}

static void bench_report(const char *label, uint64_t value, const char *unit)
{
    char line[128];
    size_t pos = 0;
    pos = bench_append_text(line, pos, sizeof(line), "  ");
    pos = bench_append_text(line, pos, sizeof(line), label);
    pos = bench_append_text(line, pos, sizeof(line), ": ");
    pos = bench_append_u64(line, pos, sizeof(line), value);
    if (unit && *unit)
    {
        pos = bench_append_text(line, pos, sizeof(line), " ");
        pos = bench_append_text(line, pos, sizeof(line), unit);
    }
    line[pos] = '\0';
    vga_write_line(line);
}

static void bench_note(const char *text)
{
    vga_write("  ");
    vga_write_line(text);
}

static uint64_t bench_mb_per_sec(uint64_t bytes, uint64_t cycles, uint64_t hz)
{
    if (cycles == 0 || hz == 0)
        return 0;
    uint64_t bytes_per_sec = bench_divmod(bytes * hz, cycles, NULL);
    return bench_divmod(bytes_per_sec, 1024u * 1024u, NULL);
}

static uint64_t bench_estimate_hz(void)
{
    uint64_t first = get_ticks();
    while (get_ticks() == first)
        __asm__ __volatile__("pause");
    uint64_t target = first + 2;
    uint64_t start_cycles = bench_rdtsc();
    while (get_ticks() < target)
        __asm__ __volatile__("pause");
    uint64_t end_cycles = bench_rdtsc();
    uint64_t elapsed_ticks = get_ticks() - first;
    if (elapsed_ticks == 0 || end_cycles <= start_cycles)
        return 0;
    return bench_divmod((end_cycles - start_cycles) * BENCH_PIT_HZ, elapsed_ticks, NULL);
}

static uint32_t bench_cpuid_logical_cpus(void)
{
    uint32_t flags;
    __asm__ __volatile__("pushfl; popl %0" : "=r"(flags));
    if ((flags & (1u << 21)) == 0)
        return 1;

    uint32_t eax = 0;
    uint32_t ebx = 0;
    uint32_t ecx = 0;
    uint32_t edx = 0;
    __asm__ __volatile__("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (eax < 1u)
        return 1;

    eax = 1;
    __asm__ __volatile__("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    uint32_t count = (ebx >> 16) & 0xFFu;
    return count ? count : 1;
}

static void bench_cpu(uint64_t hz)
{
    vga_write_line("[cpu]");
    if (hz > 0)
    {
        bench_report("estimated clock", bench_divmod(hz, 1000000u, NULL), "MHz");
        bench_report("cycle rate", bench_divmod(hz, 1000000u, NULL), "Mcycles/s");
    }
    else
    {
        bench_note("clock estimate unavailable (rdtsc/PIT)");
    }

    uint32_t seed = 0x12345678u;
    uint64_t t0 = bench_rdtsc();
    for (uint32_t i = 0; i < BENCH_CPU_ITERS; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        __asm__ __volatile__("" : "+r"(seed));
    }
    uint64_t t1 = bench_rdtsc();
    bench_sink = seed;

    uint64_t cycles = (t1 > t0) ? (t1 - t0) : 0;
    uint64_t cycles_per_op = bench_divmod(cycles, BENCH_CPU_ITERS, NULL);
    bench_report("ALU operations", BENCH_CPU_ITERS, "iterations (xorshift/LGC mix)");
    bench_report("cycles per op", cycles_per_op, "cycles");
    if (cycles > 0 && hz > 0)
    {
        uint64_t ops_per_sec = bench_divmod((uint64_t)BENCH_CPU_ITERS * hz, cycles, NULL);
        bench_report("ALU throughput", bench_divmod(ops_per_sec, 1000u, NULL), "Kops/s");
    }

    uint32_t logical = bench_cpuid_logical_cpus();
    bench_report("CPUID logical processors", logical, "reported");
    bench_note("kernel uses 1 CPU core: no APIC/SMP startup code is present");
}

static void bench_ram(uint64_t hz)
{
    vga_write_line("[ram]");
    uint8_t *a = (uint8_t *)kalloc(BENCH_RAM_BLOCK);
    uint8_t *b = (uint8_t *)kalloc(BENCH_RAM_BLOCK);
    if (!a || !b)
    {
        bench_note("unavailable: cannot allocate test buffers");
        if (a)
            kfree(a);
        if (b)
            kfree(b);
        return;
    }

    /* Warm the pages, then measure write, read and copy over the same block. */
    for (uint32_t i = 0; i < BENCH_RAM_BLOCK; ++i)
        a[i] = (uint8_t)i;

    uint64_t t0 = bench_rdtsc();
    for (uint32_t pass = 0; pass < BENCH_RAM_PASSES; ++pass)
    {
        uint32_t pattern = 0xA5A50000u | pass;
        for (uint32_t i = 0; i + 4 <= BENCH_RAM_BLOCK; i += 4)
        {
            uint32_t value = pattern ^ i;
            a[i] = (uint8_t)value;
            a[i + 1] = (uint8_t)(value >> 8);
            a[i + 2] = (uint8_t)(value >> 16);
            a[i + 3] = (uint8_t)(value >> 24);
        }
    }
    uint64_t write_cycles = bench_rdtsc() - t0;

    uint32_t sum = 0;
    uint64_t read_start = bench_rdtsc();
    for (uint32_t pass = 0; pass < BENCH_RAM_PASSES; ++pass)
    {
        for (uint32_t i = 0; i + 4 <= BENCH_RAM_BLOCK; i += 4)
        {
            uint32_t value = (uint32_t)a[i] | ((uint32_t)a[i + 1] << 8) |
                             ((uint32_t)a[i + 2] << 16) | ((uint32_t)a[i + 3] << 24);
            sum += value;
        }
    }
    uint64_t read_cycles = bench_rdtsc() - read_start;
    bench_sink = sum;

    for (uint32_t i = 0; i < BENCH_RAM_BLOCK; ++i)
        b[i] = 0;
    uint64_t t2 = bench_rdtsc();
    for (uint32_t pass = 0; pass < BENCH_RAM_PASSES; ++pass)
    {
        for (uint32_t i = 0; i < BENCH_RAM_BLOCK; ++i)
            b[i] = a[i];
    }
    uint64_t copy_cycles = bench_rdtsc() - t2;

    uint32_t mismatches = 0;
    for (uint32_t i = 0; i < BENCH_RAM_BLOCK; ++i)
    {
        if (a[i] != b[i])
            ++mismatches;
    }

    uint64_t bytes = (uint64_t)BENCH_RAM_BLOCK * BENCH_RAM_PASSES;
    bench_report("memory write", bench_mb_per_sec(bytes, write_cycles, hz), "MiB/s");
    bench_report("memory read", bench_mb_per_sec(bytes, read_cycles, hz), "MiB/s");
    bench_report("memory copy", bench_mb_per_sec(bytes, copy_cycles, hz), "MiB/s");
    if (mismatches == 0)
        bench_note("copy verify: OK (0 byte mismatches)");
    else
    {
        bench_note("copy verify: BUG FOUND (data mismatch)");
        bench_report("mismatched bytes", mismatches, "bytes");
    }

    kfree(a);
    kfree(b);
}

static void bench_disk(uint64_t hz)
{
    vga_write_line("[disk]");

    /* 1. RAMFS write/read round trip with full content verification. */
    uint8_t *src = (uint8_t *)kalloc(1024);
    uint8_t *dst = (uint8_t *)kalloc(1024);
    if (src && dst)
    {
        for (uint32_t i = 0; i < 1023; ++i)
            src[i] = (uint8_t)((i * 73u + 19u) & 0xFFu);

        uint32_t write_errors = 0;
        uint32_t verify_errors = 0;
        uint64_t t0 = bench_rdtsc();
        for (uint32_t iter = 0; iter < BENCH_DISK_ITERS; ++iter)
        {
            if (vfs_write_file("/Temp/bench.tmp", (const char *)src, 1023) < 0)
                ++write_errors;
        }
        uint64_t t1 = bench_rdtsc();
        for (uint32_t iter = 0; iter < BENCH_DISK_ITERS; ++iter)
        {
            int got = vfs_read_path("/Temp/bench.tmp", (char *)dst, 1024);
            if (got < 0)
            {
                ++verify_errors;
                continue;
            }
            size_t len = ((size_t)got < 1024u) ? (size_t)got : 1023u;
            if (len != 1023u)
                ++verify_errors;
            for (size_t i = 0; i < len; ++i)
            {
                if (dst[i] != src[i])
                {
                    ++verify_errors;
                    break;
                }
            }
        }
        uint64_t t2 = bench_rdtsc();
        vfs_remove("/Temp/bench.tmp");

        uint64_t bytes = (uint64_t)BENCH_DISK_ITERS * 1023u;
        bench_report("ramfs write", bench_mb_per_sec(bytes, t1 - t0, hz), "MiB/s");
        bench_report("ramfs read", bench_mb_per_sec(bytes, t2 - t1, hz), "MiB/s");
        bench_report("ramfs ops", bench_divmod((uint64_t)BENCH_DISK_ITERS * hz,
                                               (t2 - t1) ? (t2 - t1) : 1, NULL),
                     "reads/s");
        if (write_errors == 0 && verify_errors == 0)
            bench_note("ramfs verify: OK");
        else
        {
            bench_note("ramfs verify: BUG FOUND");
            bench_report("write errors", write_errors, "count");
            bench_report("verify errors", verify_errors, "count");
        }
    }
    else
    {
        bench_note("ramfs test skipped: out of memory");
    }
    if (src)
        kfree(src);
    if (dst)
        kfree(dst);

    /* 2. Boot FAT volume read through VFS. */
    char *fatbuf = (char *)kalloc(VFS_INLINE_CAP);
    if (fatbuf)
    {
        uint32_t read_errors = 0;
        int last_len = -1;
        uint64_t t0 = bench_rdtsc();
        for (uint32_t iter = 0; iter < BENCH_DISK_ITERS; ++iter)
        {
            last_len = vfs_read_path("/Volumes/Disk0/README.TXT", fatbuf, VFS_INLINE_CAP);
            if (last_len < 0)
                last_len = vfs_read_path("/Volumes/Disk0/readme.txt", fatbuf, VFS_INLINE_CAP);
            if (last_len < 0)
                ++read_errors;
        }
        uint64_t t1 = bench_rdtsc();
        if (last_len < 0)
        {
            bench_note("FAT volume read: unavailable (/Volumes/Disk0/README.TXT missing)");
        }
        else
        {
            uint64_t bytes = (uint64_t)BENCH_DISK_ITERS * (uint64_t)last_len;
            bench_report("FAT file size", (uint64_t)last_len, "bytes");
            bench_report("FAT read", bench_mb_per_sec(bytes, t1 - t0, hz), "MiB/s");
            bench_report("FAT reads", bench_divmod((uint64_t)BENCH_DISK_ITERS * hz,
                                                   (t1 - t0) ? (t1 - t0) : 1, NULL),
                         "reads/s");
            if (read_errors == 0)
                bench_note("FAT read verify: OK");
            else
            {
                bench_note("FAT read verify: BUG FOUND (read returned error)");
                bench_report("failed reads", read_errors, "count");
            }
        }
        kfree(fatbuf);
    }

    /* 3. Raw block device read through blockdev + ATA/BIOS driver. */
    const struct block_device *devices[BLOCKDEV_MAX_DEVICES];
    size_t count = blockdev_enumerate(devices, BLOCKDEV_MAX_DEVICES);
    bench_report("block devices", (uint64_t)count, "registered");
    struct block_device *target = NULL;
    for (size_t i = 0; i < count; ++i)
    {
        if ((devices[i]->flags & BLOCKDEV_FLAG_PARTITION) == 0 &&
            devices[i]->ops && devices[i]->ops->read)
        {
            target = (struct block_device *)devices[i];
            break;
        }
    }
    if (!target)
    {
        bench_note("raw block read: unavailable (no block device)");
        return;
    }

    uint8_t *sector = (uint8_t *)kalloc(BENCH_BLOCK_SECTORS * 512u);
    if (!sector)
    {
        bench_note("raw block read skipped: out of memory");
        return;
    }

    bench_report("block size", target->block_size, "bytes");
    bench_report("block count", target->block_count, "sectors");
    vga_write("  device: ");
    vga_write_line(target->name);

    uint32_t read_failures = 0;
    uint64_t t0 = bench_rdtsc();
    for (uint32_t iter = 0; iter < BENCH_DISK_ITERS; ++iter)
    {
        if (blockdev_read(target, 0, BENCH_BLOCK_SECTORS, sector) < 0)
            ++read_failures;
    }
    uint64_t t1 = bench_rdtsc();
    uint64_t bytes = (uint64_t)BENCH_DISK_ITERS * BENCH_BLOCK_SECTORS * 512u;
    if (read_failures == BENCH_DISK_ITERS)
    {
        bench_note("raw block read: unavailable (driver returned error)");
    }
    else
    {
        bench_report("raw block read", bench_mb_per_sec(bytes, t1 - t0, hz), "MiB/s");
        bench_report("raw block reads", bench_divmod((uint64_t)BENCH_DISK_ITERS * hz,
                                                     (t1 - t0) ? (t1 - t0) : 1, NULL),
                     "reads/s");
        if (read_failures)
        {
            bench_note("raw block read: BUG FOUND (some reads failed)");
            bench_report("failed reads", read_failures, "count");
        }
        else if (sector[510] == 0x55 && sector[511] == 0xAA)
        {
            bench_note("raw block verify: OK (MBR signature 0x55AA present)");
        }
        else
        {
            bench_note("raw block verify: BUG FOUND (MBR signature missing at LBA 0)");
        }
    }
    kfree(sector);
}

static void bench_net(uint64_t hz)
{
    vga_write_line("[net]");
    size_t count = net_device_count();
    bench_report("interfaces", (uint64_t)count, "registered");
    if (count == 0)
    {
        bench_note("no network device (e1000 controller not detected)");
        return;
    }

    struct net_device *dev = net_get_device(0);
    if (!dev)
    {
        bench_note("interface lookup failed");
        return;
    }

    vga_write("  interface: ");
    vga_write_line(dev->name);

    static const char hex[] = "0123456789ABCDEF";
    char mac_line[32];
    size_t pos = 0;
    pos = bench_append_text(mac_line, pos, sizeof(mac_line), "  mac: ");
    for (size_t i = 0; i < 6; ++i)
    {
        mac_line[pos++] = hex[(dev->mac[i] >> 4) & 0xFu];
        mac_line[pos++] = hex[dev->mac[i] & 0xFu];
        if (i < 5)
            mac_line[pos++] = ':';
    }
    mac_line[pos] = '\0';
    vga_write_line(mac_line);

    if (e1000_present())
    {
        bench_note(e1000_link_up() ? "e1000 link: UP" : "e1000 link: DOWN");
        struct e1000_stats stats;
        e1000_get_stats(&stats);
        bench_report("tx packets", stats.tx_packets, "count");
        bench_report("rx packets", stats.rx_packets, "count");
        bench_report("tx bytes", stats.tx_bytes, "bytes");
        bench_report("rx bytes", stats.rx_bytes, "bytes");
        bench_report("tx errors", stats.tx_errors, "count");
        bench_report("rx errors", stats.rx_errors, "count");
    }
    else
    {
        bench_note("e1000 driver not active (driver stats unavailable)");
    }

    if (!dev->ops || !dev->ops->transmit)
    {
        bench_note("raw frame transmit unavailable");
        return;
    }

    uint8_t frame[64];
    for (size_t i = 0; i < sizeof(frame); ++i)
        frame[i] = 0;
    for (size_t i = 0; i < 6; ++i)
    {
        frame[i] = 0xFF; /* broadcast destination */
        frame[6 + i] = dev->mac[i];
    }
    frame[12] = 0x88;
    frame[13] = 0xB5; /* IEEE 802 local experimental ethertype */

    uint32_t sent = 0;
    uint32_t failed = 0;
    uint64_t t0 = bench_rdtsc();
    for (uint32_t iter = 0; iter < BENCH_NET_FRAMES; ++iter)
    {
        if (dev->ops->transmit(dev, frame, sizeof(frame)) == 0)
            ++sent;
        else
            ++failed;
        net_poll_devices();
    }
    uint64_t t1 = bench_rdtsc();

    uint64_t bytes = (uint64_t)sent * sizeof(frame);
    bench_report("raw frames queued", sent, "of 256");
    bench_report("raw frame errors", failed, "count");
    if (sent > 0)
    {
        bench_report("raw frame TX", bench_mb_per_sec(bytes, t1 - t0, hz), "MiB/s");
        bench_report("raw frame rate", bench_divmod((uint64_t)sent * hz,
                                                    (t1 > t0) ? (t1 - t0) : 1, NULL),
                     "frames/s");
    }
    else
    {
        bench_note("raw frame transmit failed (tx ring busy or link down)");
    }
}

static void bench_worker(void)
{
    uint32_t x = 1;
    for (uint32_t i = 0; i < BENCH_THREAD_ITERS; ++i)
    {
        x = x * 1664525u + 1013904223u;
        __asm__ __volatile__("" : "+r"(x));
    }
    bench_sink = x;
    __sync_fetch_and_add(&bench_workers_done, 1);
}

static void bench_threads(uint64_t hz)
{
    vga_write_line("[threads]");
    unsigned int available = (process_count() < MAX_PROCS)
                                 ? (unsigned int)(MAX_PROCS - process_count())
                                 : 0u;
    unsigned int workers = 2;
    if (workers > BENCH_THREAD_MAX)
        workers = BENCH_THREAD_MAX;
    if (available < workers)
        workers = available;
    if (workers == 0)
    {
        bench_note("thread test skipped: no free process slots");
        return;
    }

    bench_workers_done = 0;
    unsigned int spawned = 0;
    for (unsigned int i = 0; i < workers; ++i)
    {
        if (process_create_kernel(bench_worker, PROC_STACK_SIZE) >= 0)
            ++spawned;
    }
    if (spawned == 0)
    {
        bench_note("thread test skipped: process_create_kernel failed");
        return;
    }

    uint64_t start = get_ticks();
    uint64_t deadline = start + BENCH_THREAD_TIMEOUT;
    while (bench_workers_done < spawned && get_ticks() < deadline)
        process_sleep(1);
    uint64_t elapsed = get_ticks() - start;

    bench_report("worker threads spawned", spawned, "threads");
    bench_report("workers completed", bench_workers_done, "threads");
    bench_report("elapsed", elapsed, "ticks (4 ms each)");
    if (bench_workers_done == spawned && elapsed > 0 && hz > 0)
    {
        uint64_t total_ops = (uint64_t)spawned * BENCH_THREAD_ITERS;
        uint64_t ops_per_sec = bench_divmod(total_ops * hz, elapsed * BENCH_PIT_HZ, NULL);
        bench_report("combined worker throughput", bench_divmod(ops_per_sec, 1000u, NULL),
                     "Kops/s");
        bench_note("multi-thread: YES (scheduler ran multiple threads on one core)");
    }
    else if (bench_workers_done < spawned)
    {
        bench_note("worker threads did not finish before the timeout");
    }
    bench_note("multi-core: NO (this kernel boots the BSP only; no APIC/SMP init)");
}

static int bench_token_equals(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (*a != *b)
            return 0;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

void bench_run(const char *args)
{
    const char *token = args ? args : "";
    while (*token == ' ')
        ++token;

    char section[16];
    size_t len = 0;
    while (*token && *token != ' ' && len + 1 < sizeof(section))
        section[len++] = *token++;
    section[len] = '\0';

    int all = (len == 0);
    int do_cpu = all || bench_token_equals(section, "cpu");
    int do_ram = all || bench_token_equals(section, "ram");
    int do_disk = all || bench_token_equals(section, "disk");
    int do_net = all || bench_token_equals(section, "net");
    int do_threads = all || bench_token_equals(section, "threads");

    if (!do_cpu && !do_ram && !do_disk && !do_net && !do_threads)
    {
        vga_write_line("Usage: bench [cpu|ram|disk|net|threads]");
        return;
    }

    vga_write_line("proOS benchmark start (all timings in guest time)");
    __asm__ __volatile__("sti" ::: "memory");
    uint64_t hz = bench_estimate_hz();

    if (do_cpu)
        bench_cpu(hz);
    if (do_ram)
        bench_ram(hz);
    if (do_disk)
        bench_disk(hz);
    if (do_net)
        bench_net(hz);
    if (do_threads)
        bench_threads(hz);

    if (bench_sink)
    {
        uint64_t keep = bench_sink;
        __asm__ __volatile__("" : : "r"(keep));
    }

    vga_write_line("proOS benchmark done");
    klog_info("bench: completed");
}
