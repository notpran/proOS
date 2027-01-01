# GDB setup for proOS kernel debugging
# Usage:
#   Terminal 1: make DEBUG=1 run-gdb
#   Terminal 2: make gdb
# Or one command (builds with DEBUG=1, starts QEMU, attaches GDB):
#   make gdb-run

set architecture i386
set pagination off
set print pretty on
set confirm off

file build/kernel.elf
target remote localhost:1234

# Convenience breakpoints. Enable or disable them with: enable 1 / disable 1
break kmain
break virtio_gpu_init
break gui_compositor_render
# Break when a kernel error is logged: break klog_emit_tagged if level == 3

define p_cr3
    printf "CR3 = 0x%08x  CR2 = 0x%08x  CR0 = 0x%08x\n", $cr3, $cr2, $cr0
end

define p_mem
    printf "heap used=%u free=%u total=%u\n", (unsigned)memory_used_bytes(), (unsigned)memory_free_bytes(), (unsigned)memory_total_bytes()
end

define p_heap
    printf "heap base=0x%08x limit=0x%08x\n", (unsigned)memory_heap_base(), (unsigned)memory_heap_limit()
end

echo \nproOS GDB ready. Run 'c' to boot to kmain, 'p_cr3' for paging regs, 'p_mem' for heap, 'p_heap' for heap bounds.\n\n
