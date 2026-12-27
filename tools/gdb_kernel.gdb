# GDB setup for proOS kernel debugging
# Usage:
#   Terminal 1: make DEBUG=1 run-gdb
#   Terminal 2: make gdb

set architecture i386
set pagination off
set print pretty on

file build/kernel.elf
target remote localhost:1234

# Convenience breakpoints (enable with: enable 1)
b kmain
b virtio_gpu_init
b gui_compositor_render

define p_cr3
    printf "CR3 = 0x%08x  CR2 = 0x%08x  CR0 = 0x%08x\n", $cr3, $cr2, $cr0
end

define p_mem
    printf "heap used=%u free=%u total=%u\n", live_used_bytes, (heap_end - heap_ptr) + free_list_payload_bytes, 0x01000000
end

echo \nproOS GDB ready. Run 'c' to boot to kmain, 'p_cr3' for paging regs, 'p_mem' for heap.\n\n
