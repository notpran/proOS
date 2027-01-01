BUILD_DIR := build
NASM := nasm
TARGET := i686-elf

# Detect operating system so the same Makefile works on Windows and Linux.
UNAME_S := $(shell uname -s 2>/dev/null || echo Unknown)
ifeq ($(findstring MINGW,$(UNAME_S)),MINGW)
    OS := Windows
endif
ifeq ($(findstring MSYS,$(UNAME_S)),MSYS)
    OS := Windows
endif
ifeq ($(findstring CYGWIN,$(UNAME_S)),CYGWIN)
    OS := Windows
endif
ifeq ($(UNAME_S),Linux)
    OS := Linux
endif
ifeq ($(OS),)
    OS := $(UNAME_S)
endif

ifeq ($(OS),Windows)
    QEMU ?= /c/Program\ Files/qemu/qemu-system-i386.exe
else
    QEMU ?= qemu-system-i386
endif

QEMU_RUN_ENV :=
QEMU_VIDEO_FLAGS :=
# QEMU user networking (slirp): DHCP 10.0.2.15/24, gateway 10.0.2.2,
# DNS 10.0.2.3, host reachable at 10.0.2.2. Gives the e1000 kernel stack
# a live network to run TCP/HTTP against.
QEMU_NET_FLAGS := -device e1000,netdev=net0 -netdev user,id=net0
# proOS now targets a 256 MiB machine: kernel/memory.c sizes the heap to
# fit inside 256 MiB. Raise this if the heap size in memory.c changes.
QEMU_MEM_FLAGS := -m 256
ifeq ($(OS),Linux)
    QEMU_RUN_ENV := GDK_BACKEND=x11
    # Virtio-GPU gives a true 1920x1080 scanout that fills the window.
    # The QXL/VBE path caps at 800x600 in SeaVGABIOS, leaving a small
    # desktop centred in a mostly-black window.
    QEMU_VIDEO_FLAGS := -vga none -device virtio-gpu-pci
endif

# Executable extension for host tools.
ifeq ($(OS),Windows)
    EXEEXT := .exe
else
    EXEEXT :=
endif

# Toolchain configuration per operating system.
# Override any of these from the environment if your paths differ.
ifeq ($(OS),Windows)
    CROSS_PREFIX := /c/devtools/i686-elf-tools-windows/bin/
    CC := clang$(EXEEXT)
    CXX := clang++$(EXEEXT)
    AS := $(CROSS_PREFIX)i686-elf-as$(EXEEXT)
    LD := $(CROSS_PREFIX)i686-elf-ld$(EXEEXT)
    OBJCOPY := $(CROSS_PREFIX)i686-elf-objcopy$(EXEEXT)
    HOST_CC := clang$(EXEEXT)
    export PATH := /c/i386-elf-binutils:$(PATH)
else
    CROSS_PREFIX :=
    CC := clang --target=$(TARGET)
    CXX := clang++ --target=$(TARGET)
    AS := as
    LD := ld -m elf_i386
    OBJCOPY := objcopy
    HOST_CC := clang
endif

DEBUG ?= 0
DEBUG_FLAGS := $(if $(filter 1,$(DEBUG)),-g -fno-omit-frame-pointer,)

CFLAGS := --target=$(TARGET) $(if $(CROSS_PREFIX),-B$(CROSS_PREFIX)) $(DEBUG_FLAGS) -ffreestanding -fno-stack-protector -fno-builtin -mno-sse -mno-sse2 -msoft-float -Wall -Iinclude -Wextra -std=gnu99 -m32 -I kernel -I gui
CXXFLAGS := --target=$(TARGET) $(if $(CROSS_PREFIX),-B$(CROSS_PREFIX)) $(DEBUG_FLAGS) -ffreestanding -fno-stack-protector -fno-builtin -fno-exceptions -fno-rtti -fno-threadsafe-statics -mno-sse -mno-sse2 -msoft-float -Wall -Iinclude -Wextra -std=gnu++17 -m32 -I kernel -I gui
ASM_CPP_FLAGS := --target=$(TARGET) -m32 -x assembler-with-cpp -Iinclude -I kernel -I gui
ASFLAGS := --32
MODULE_CFLAGS := $(CFLAGS) -DMODULE_BUILD
LDFLAGS := -nostdlib -Iinclude $(if $(CROSS_PREFIX),-m elf_i386) -T kernel/link.ld

.DEFAULT_GOAL := all

STAGE1 := $(BUILD_DIR)/mbr.bin
STAGE2 := $(BUILD_DIR)/stage2.bin
KERNEL_ELF := $(BUILD_DIR)/kernel.elf
KERNEL_BIN := $(BUILD_DIR)/kernel.bin
DISK_IMG := $(BUILD_DIR)/proos.img
ISO_IMG := $(BUILD_DIR)/proos.iso
FAT16_IMG_TOOL := $(BUILD_DIR)/fat16_image$(EXEEXT)
FAT16_IMG := $(BUILD_DIR)/fat16.img
FAT16_SECTORS := 512
STAGE2_SECTORS := 6
# Reserve 448 KiB for the kernel (current image ~377 KiB incl. TCP/HTTP).
# Keep headroom so stage2 never truncates the loaded kernel.
KERNEL_SECTORS := 896
KERNEL_OFFSET := 7
FAT16_OFFSET := $(shell expr $(KERNEL_OFFSET) + $(KERNEL_SECTORS))

# Trim trailing empty sectors: the image ends right after the FAT16 volume.
IMG_SECTORS := $(shell expr $(FAT16_OFFSET) + $(FAT16_SECTORS))
EMBEDDED_FONT := assets/font.bdf
EMBEDDED_FONT_OBJ := $(BUILD_DIR)/embedded_font.o
EMBEDDED_FONT_SYMBOL_BASE := $(subst /,_,$(subst .,_,$(EMBEDDED_FONT)))
EMBEDDED_FONT_START := _binary_$(EMBEDDED_FONT_SYMBOL_BASE)_start
EMBEDDED_FONT_END := _binary_$(EMBEDDED_FONT_SYMBOL_BASE)_end

KERNEL_OBJS := $(BUILD_DIR)/crt0.o \
		   $(BUILD_DIR)/context.o \
		   $(BUILD_DIR)/gdt_flush.o \
		   $(BUILD_DIR)/user_mode.o \
		   $(BUILD_DIR)/isr.o \
		   $(BUILD_DIR)/irq.o \
		   $(BUILD_DIR)/syscall_entry.o \
		   $(BUILD_DIR)/idt.o \
		   $(BUILD_DIR)/pic.o \
		   $(BUILD_DIR)/pit.o \
		   $(BUILD_DIR)/ipc.o \
		   $(BUILD_DIR)/service.o \
		   $(BUILD_DIR)/process.o \
		   $(BUILD_DIR)/keyboard.o \
		   $(BUILD_DIR)/syscall.o \
		   $(BUILD_DIR)/kmain.o \
		   $(BUILD_DIR)/klog.o \
		   $(BUILD_DIR)/debug.o \
		   $(BUILD_DIR)/vga.o \
		   $(BUILD_DIR)/memory.o \
		   $(BUILD_DIR)/gdt.o \
		   $(BUILD_DIR)/paging.o \
		   $(BUILD_DIR)/power.o \
		   $(BUILD_DIR)/vfs.o \
		   $(BUILD_DIR)/devicefs.o \
		   $(BUILD_DIR)/vbe.o \
		   $(BUILD_DIR)/gfx.o \
		   $(BUILD_DIR)/fatfs.o \
		   $(BUILD_DIR)/fat16.o \
		   $(BUILD_DIR)/pmd.o \
		   $(BUILD_DIR)/pmd_package.o \
		   $(BUILD_DIR)/shell.o \
		   $(BUILD_DIR)/bench.o \
		   $(BUILD_DIR)/sha256.o \
		   $(BUILD_DIR)/ramfs.o \
		   $(BUILD_DIR)/devmgr.o \
		   $(BUILD_DIR)/spinlock.o \
		   $(BUILD_DIR)/sync.o \
		   $(BUILD_DIR)/pci.o \
		   $(BUILD_DIR)/virtio.o \
		   $(BUILD_DIR)/virtio_gpu.o \
		   $(BUILD_DIR)/e1000.o \
		   $(BUILD_DIR)/net.o \
		   $(BUILD_DIR)/net_socket.o \
		   $(BUILD_DIR)/ethernet.o \
		   $(BUILD_DIR)/arp.o \
		   $(BUILD_DIR)/ipv4.o \
		   $(BUILD_DIR)/icmp.o \
		   $(BUILD_DIR)/udp.o \
		   $(BUILD_DIR)/tcp.o \
		   $(BUILD_DIR)/dns.o \
		   $(BUILD_DIR)/dhcp.o \
		   $(BUILD_DIR)/http.o \
		   $(BUILD_DIR)/volmgr.o \
		   $(BUILD_DIR)/blockdev.o \
		   $(BUILD_DIR)/partition.o \
		   $(BUILD_DIR)/bios_fallback.o \
		   $(BUILD_DIR)/bios_thunk.o \
		   $(BUILD_DIR)/security.o \
		   $(BUILD_DIR)/user/init.o \
		   $(BUILD_DIR)/user/echo_service.o \
		   $(BUILD_DIR)/user/logger.o \
		   $(BUILD_DIR)/user/fsd.o \
		   $(BUILD_DIR)/user/netd.o \
		   $(BUILD_DIR)/user/inputd.o \
		   $(BUILD_DIR)/input_module.o \
		   $(BUILD_DIR)/user/gui.o \
		   $(BUILD_DIR)/string.o \
		   $(BUILD_DIR)/module.o \
		   $(BUILD_DIR)/module_symbols.o

GUI_OBJS := $(BUILD_DIR)/gui/graphics.o \
		    $(BUILD_DIR)/gui/graphics_virtio.o \
		    $(BUILD_DIR)/gui/ui.o \
		    $(BUILD_DIR)/gui/window.o \
		    $(BUILD_DIR)/gui/compositor.o \
		    $(BUILD_DIR)/gui/desktop.o \
		    $(BUILD_DIR)/gui/shell.o \
		    $(BUILD_DIR)/gui/terminal.o \
		    $(BUILD_DIR)/gui/editor.o

KERNEL_OBJS += $(GUI_OBJS)

export PATH := /c/i386-elf-binutils:$(PATH)	
MODULE_EXT := kmd
MODULES := fs ps2kbd ps2mouse pit rtc biosdisk ata time
MODULE_OBJS := $(addprefix $(BUILD_DIR)/modules/, $(addsuffix _module.o, $(MODULES)))
MODULE_MODS := $(addprefix $(BUILD_DIR)/modules/, $(addsuffix .$(MODULE_EXT), $(MODULES)))
MODULE_BLOBS := $(addprefix $(BUILD_DIR)/modules/, $(addsuffix _blob.o, $(MODULES)))

KERNEL_OBJS += $(MODULE_BLOBS)

DISK_MODULES := stub
DISK_MODULE_MODS := $(addprefix $(BUILD_DIR)/modules/, $(addsuffix .$(MODULE_EXT), $(DISK_MODULES)))

ifeq ($(wildcard $(EMBEDDED_FONT)),)
$(info [make] embedded font $(EMBEDDED_FONT) not found; framebuffer console will use BIOS/PSF-on-disk fonts only)
else
CFLAGS += -DHAVE_EMBEDDED_FONT -DEMBEDDED_FONT_START=$(EMBEDDED_FONT_START) -DEMBEDDED_FONT_END=$(EMBEDDED_FONT_END)
KERNEL_OBJS += $(EMBEDDED_FONT_OBJ)

$(EMBEDDED_FONT_OBJ): $(EMBEDDED_FONT) | $(BUILD_DIR)
	$(OBJCOPY) -I binary -O elf32-i386 -B i386 --rename-section .data=.rodata,alloc,load,readonly,data,contents $< $@
endif

.PHONY: all clean run-qemu run-qemu-virtio run-qemu-virtio-serial run-debug run-debug-virtio run-gdb gdb gdb-run qemu-test test iso app pmdtool FORCE
 
all: $(DISK_IMG)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(STAGE1): boot/mbr.asm | $(BUILD_DIR)
	$(NASM) -f bin $< -o $@

$(STAGE2): boot/stage2.asm Makefile FORCE | $(BUILD_DIR)
	$(NASM) -f bin -DSTAGE2_SECTORS=$(STAGE2_SECTORS) -DKERNEL_SECTORS=$(KERNEL_SECTORS) -DFAT16_SECTORS=$(FAT16_SECTORS) $< -o $@

FORCE:

$(BUILD_DIR)/crt0.o: kernel/crt0.s | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD_DIR)/%.o: kernel/%.s | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD_DIR)/%.o: kernel/%.S | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(ASM_CPP_FLAGS) -E -P $< -o $@.s
	$(AS) $(ASFLAGS) $@.s -o $@
	rm -f $@.s

$(BUILD_DIR)/%.o: kernel/%.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/input_module.o: modules/input_module.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/gui/%.o: gui/%.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/gui/%.o: gui/%.cpp | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/modules:
	@mkdir -p $(BUILD_DIR)/modules

$(BUILD_DIR)/modules/%_module.o: modules/%_module.c | $(BUILD_DIR)/modules
	$(CC) $(MODULE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/modules/%.$(MODULE_EXT): $(BUILD_DIR)/modules/%_module.o
	$(LD) -r -o $@ $<

$(BUILD_DIR)/modules/%_blob.o: $(BUILD_DIR)/modules/%.$(MODULE_EXT)
	$(OBJCOPY) -I binary -O elf32-i386 -B i386 --rename-section .data=.rodata,alloc,load,readonly,data,contents $< $@

$(KERNEL_ELF): $(KERNEL_OBJS) kernel/link.ld | $(BUILD_DIR)
	$(LD) $(LDFLAGS) $(KERNEL_OBJS) -o $@

$(KERNEL_BIN): $(KERNEL_ELF) | $(BUILD_DIR)
	$(OBJCOPY) -O binary $< $@

$(FAT16_IMG_TOOL): kernel/fat16_image.c | $(BUILD_DIR)
	$(HOST_CC) -DFAT16_IMAGE_STANDALONE -o $@ $<

# Native PMD sample app (apps/hello.c), embedded in the FAT image inside the
# HELLO.PMD bundle directory.
$(BUILD_DIR)/hello.pmd: apps/hello.c apps/runtime.c apps/start.S apps/linker.ld apps/sdk/proos.h | $(BUILD_DIR)
	$(CC) $(ASM_CPP_FLAGS) -c apps/start.S -o $(BUILD_DIR)/apps_start.o
	$(CC) $(CFLAGS) -Iapps -c apps/runtime.c -o $(BUILD_DIR)/apps_runtime.o
	$(CC) $(CFLAGS) -Iapps -c apps/hello.c -o $(BUILD_DIR)/apps_hello.o
	$(LD) -T apps/linker.ld -nostdlib $(BUILD_DIR)/apps_start.o $(BUILD_DIR)/apps_runtime.o $(BUILD_DIR)/apps_hello.o -o $@

# Native PMD editor app (apps/editor.c), installed as EDITOR.PMD.
$(BUILD_DIR)/editor.pmd: apps/editor.c apps/runtime.c apps/start.S apps/linker.ld apps/sdk/proos.h | $(BUILD_DIR)
	$(CC) $(ASM_CPP_FLAGS) -c apps/start.S -o $(BUILD_DIR)/apps_start.o
	$(CC) $(CFLAGS) -Iapps -c apps/runtime.c -o $(BUILD_DIR)/apps_runtime.o
	$(CC) $(CFLAGS) -Iapps -c apps/editor.c -o $(BUILD_DIR)/apps_editor.o
	$(LD) -T apps/linker.ld -nostdlib $(BUILD_DIR)/apps_start.o $(BUILD_DIR)/apps_runtime.o $(BUILD_DIR)/apps_editor.o -o $@

# Native PMD terminal app (apps/terminal.c), installed as TERMINAL.PMD.
$(BUILD_DIR)/terminal.pmd: apps/terminal.c apps/runtime.c apps/start.S apps/linker.ld apps/sdk/proos.h | $(BUILD_DIR)
	$(CC) $(ASM_CPP_FLAGS) -c apps/start.S -o $(BUILD_DIR)/apps_start.o
	$(CC) $(CFLAGS) -Iapps -c apps/runtime.c -o $(BUILD_DIR)/apps_runtime.o
	$(CC) $(CFLAGS) -Iapps -c apps/terminal.c -o $(BUILD_DIR)/apps_terminal.o
	$(LD) -T apps/linker.ld -nostdlib $(BUILD_DIR)/apps_start.o $(BUILD_DIR)/apps_runtime.o $(BUILD_DIR)/apps_terminal.o -o $@

# Native PMD Yazi-style file manager (apps/files.c), installed as FILES.PMD.
$(BUILD_DIR)/files.pmd: apps/files.c apps/runtime.c apps/start.S apps/linker.ld apps/sdk/proos.h | $(BUILD_DIR)
	$(CC) $(ASM_CPP_FLAGS) -c apps/start.S -o $(BUILD_DIR)/apps_start.o
	$(CC) $(CFLAGS) -Iapps -c apps/runtime.c -o $(BUILD_DIR)/apps_runtime.o
	$(CC) $(CFLAGS) -Iapps -c apps/files.c -o $(BUILD_DIR)/apps_files.o
	$(LD) -T apps/linker.ld -nostdlib $(BUILD_DIR)/apps_start.o $(BUILD_DIR)/apps_runtime.o $(BUILD_DIR)/apps_files.o -o $@

# Native PMD TUI browser (apps/browser.c), installed as BROWSER.PMD.
$(BUILD_DIR)/browser.pmd: apps/browser.c apps/runtime.c apps/start.S apps/linker.ld apps/sdk/proos.h | $(BUILD_DIR)
	$(CC) $(ASM_CPP_FLAGS) -c apps/start.S -o $(BUILD_DIR)/apps_start.o
	$(CC) $(CFLAGS) -Iapps -c apps/runtime.c -o $(BUILD_DIR)/apps_runtime.o
	$(CC) $(CFLAGS) -Iapps -c apps/browser.c -o $(BUILD_DIR)/apps_browser.o
	$(LD) -T apps/linker.ld -nostdlib $(BUILD_DIR)/apps_start.o $(BUILD_DIR)/apps_runtime.o $(BUILD_DIR)/apps_browser.o -o $@

# Custom low-level app: make app APP_SRC=path/to/app.c (also .cpp / .asm)
# APP_OUT defaults to build/custom.pmd; rebuilding the image embeds it as
# CUSTOM.PMD/BIN/CUSTOM.ELF (run it in-guest: run /Volumes/Disk0/CUSTOM.PMD/BIN/CUSTOM.ELF).
APP_SRC ?= apps/hello.c
APP_OUT ?= $(BUILD_DIR)/custom.pmd
app: $(APP_SRC) apps/runtime.c apps/start.S apps/linker.ld apps/sdk/proos.h | $(BUILD_DIR)
	@mkdir -p $(dir $(APP_OUT))
	$(CC) $(ASM_CPP_FLAGS) -c apps/start.S -o $(BUILD_DIR)/apps_start.o
	$(CC) $(CFLAGS) -Iapps -c apps/runtime.c -o $(BUILD_DIR)/apps_runtime.o
	@case "$(APP_SRC)" in \
		*.cpp|*.cc|*.cxx) $(CXX) $(CXXFLAGS) -Iapps -c $(APP_SRC) -o $(BUILD_DIR)/apps_custom.o ;; \
		*.asm) $(NASM) -f elf32 $(APP_SRC) -o $(BUILD_DIR)/apps_custom.o ;; \
		*) $(CC) $(CFLAGS) -Iapps -c $(APP_SRC) -o $(BUILD_DIR)/apps_custom.o ;; \
	esac
	$(LD) -T apps/linker.ld -nostdlib $(BUILD_DIR)/apps_start.o $(BUILD_DIR)/apps_runtime.o $(BUILD_DIR)/apps_custom.o -o $(APP_OUT)
	@echo "[app] built $(APP_OUT) — rebuild the disk image to embed it as CUSTOM.PMD (make), then in-guest: run /Volumes/Disk0/CUSTOM.PMD/BIN/CUSTOM.ELF"

$(FAT16_IMG): $(FAT16_IMG_TOOL) $(DISK_MODULE_MODS) $(BUILD_DIR)/hello.pmd $(BUILD_DIR)/editor.pmd $(BUILD_DIR)/terminal.pmd $(BUILD_DIR)/files.pmd $(BUILD_DIR)/browser.pmd $(wildcard $(BUILD_DIR)/custom.pmd) | $(BUILD_DIR)
	$< $@

$(DISK_IMG): $(STAGE1) $(STAGE2) $(KERNEL_BIN) $(FAT16_IMG) | $(BUILD_DIR)
	rm -f $@
	dd if=/dev/zero of=$@ bs=512 count=$(IMG_SECTORS) status=none
	dd if=$(STAGE1) of=$@ conv=notrunc status=none
	dd if=$(STAGE2) of=$@ bs=512 seek=1 conv=notrunc status=none
	dd if=$(KERNEL_BIN) of=$@ bs=512 seek=$(KERNEL_OFFSET) conv=notrunc status=none
	dd if=$(FAT16_IMG) of=$@ bs=512 seek=$(FAT16_OFFSET) conv=notrunc status=none


$(ISO_IMG): $(DISK_IMG)
	bash iso/make_iso.sh $(DISK_IMG) $(ISO_IMG)

iso: $(ISO_IMG)

run-qemu: $(DISK_IMG)
	$(QEMU_RUN_ENV) $(QEMU) $(QEMU_MEM_FLAGS) $(QEMU_VIDEO_FLAGS) -drive format=raw,file=$(DISK_IMG) $(QEMU_NET_FLAGS)

run-qemu-virtio: $(DISK_IMG)
	$(QEMU_RUN_ENV) $(QEMU) $(QEMU_MEM_FLAGS) -vga none -device virtio-gpu-pci -drive format=raw,file=$(DISK_IMG) $(QEMU_NET_FLAGS)

run-qemu-virtio-serial: $(DISK_IMG)
	$(QEMU_RUN_ENV) $(QEMU) $(QEMU_MEM_FLAGS) -vga none -device virtio-gpu-pci -serial stdio -drive format=raw,file=$(DISK_IMG) $(QEMU_NET_FLAGS)

run-debug: $(DISK_IMG)
	$(QEMU_RUN_ENV) $(QEMU) $(QEMU_MEM_FLAGS) $(QEMU_VIDEO_FLAGS) -drive format=raw,file=$(DISK_IMG) -no-reboot -no-shutdown -d int,cpu_reset,guest_errors -D qemu.log

run-debug-virtio: $(DISK_IMG)
	$(QEMU_RUN_ENV) $(QEMU) $(QEMU_MEM_FLAGS) -vga none -device virtio-gpu-pci -serial stdio -drive format=raw,file=$(DISK_IMG) -no-reboot -no-shutdown -d guest_errors,cpu_reset -D qemu.log

run-gdb: $(DISK_IMG)
	$(QEMU_RUN_ENV) $(QEMU) $(QEMU_MEM_FLAGS) -vga none -device virtio-gpu-pci -serial stdio -drive format=raw,file=$(DISK_IMG) -no-reboot -no-shutdown -s -S

gdb: $(KERNEL_ELF)
	gdb -x tools/gdb_kernel.gdb

gdb-run:
	bash tools/gdb_run.sh

qemu-test: $(DISK_IMG)
	python3 tools/qemu_test.py $(DISK_IMG)

# Host-side unit tests with AddressSanitizer and UndefinedBehaviorSanitizer.
TEST_CFLAGS := -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer -Ikernel
test: $(BUILD_DIR)/test_memory
	./$(BUILD_DIR)/test_memory

$(BUILD_DIR)/test_memory: tests/test_memory.c tests/test_framework.h kernel/memory.c kernel/memory.h | $(BUILD_DIR)
	$(HOST_CC) $(TEST_CFLAGS) -DHEAP_SIZE_BYTES='(4u * 1024u * 1024u)' tests/test_memory.c kernel/memory.c -o $@

PMD_TOOL := $(BUILD_DIR)/pmdtool$(EXEEXT)

$(PMD_TOOL): tools/pmdtool.c kernel/sha256.c kernel/sha256.h | $(BUILD_DIR)
	$(HOST_CC) -O2 -Wall -Wextra -idirafter kernel -o $@ tools/pmdtool.c kernel/sha256.c

pmdtool: $(PMD_TOOL)

clean:
	rm -rf $(BUILD_DIR)