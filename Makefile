# Tushi OS NEXT — build system (Milestones 0-10).
# One command: `make` builds bootloader + kernel + ESP image.
# `make test` runs host unit tests + QEMU boot tests (see TESTING.md).
# `make run` boots the ESP image in QEMU with OVMF, serial on stdio.

CLANG   ?= clang
LLD     ?= ld.lld
LLDLINK ?= lld -flavor link
PYTHON  ?= python3
# Host tests use gcc: its ASan/UBSan runtime is present on this host,
# clang's is not. Override with HOST_CC=clang if yours has the runtime.
HOST_CC ?= gcc

BUILD := build
ESP   := $(BUILD)/esp.img

WARN := -Wall -Wextra -Werror
.DELETE_ON_ERROR:
COMMON_INC := -Icommon/include

# Bootloader: UEFI application (PE32+, Microsoft x64 convention).
BOOT_CFLAGS := -target x86_64-pc-win32-coff -ffreestanding -fno-builtin -fno-stack-protector \
               -fshort-wchar -mno-red-zone $(WARN) $(COMMON_INC) -Icrypto -O2
# Kernel: freestanding ELF64, higher-half (mcmodel=kernel), no red zone,
# no SSE (kernel must not rely on it).
KERN_INC := $(COMMON_INC) -Ikernel -Iarch/x86_64 -Imm -Idrivers -Ifs -Iexec -Iuser -I$(BUILD)/generated
KERN_CFLAGS := -target x86_64-unknown-elf -ffreestanding -fno-builtin -fno-stack-protector \
               -fno-pic -mcmodel=kernel -mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
               $(WARN) $(KERN_INC) -O2

KERN_SRCS := kernel/main.c kernel/log.c kernel/sched.c \
             kernel/process.c kernel/syscall.c kernel/compat.c kernel/ipc_sock.c kernel/display.c kernel/m3_test.c \
             kernel/m4_test.c kernel/m5_test.c kernel/m6_test.c \
             kernel/m9_test.c kernel/net.c kernel/acpi.c kernel/sha256.c \
             kernel/smp.c kernel/hwinfo.c kernel/random.c \
             exec/elf64.c exec/pe32.c \
             drivers/serial.c drivers/ps2.c drivers/pci.c drivers/virtio_blk.c \
             drivers/ahci.c drivers/nvme.c drivers/uhci.c drivers/ac97.c \
             drivers/virtio_net.c \
             fs/vfs.c fs/procfs.c fs/tushifs.c fs/gpt.c fs/fat32.c \
             arch/x86_64/gdt.c arch/x86_64/idt.c arch/x86_64/pic.c \
             arch/x86_64/apic.c \
             arch/x86_64/pit.c mm/pmm.c mm/vmm.c mm/heap.c
KERN_ASM  := kernel/entry.S arch/x86_64/isr.S arch/x86_64/switch.S \
             arch/x86_64/ap_trampoline.S
KERN_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(KERN_SRCS)) \
             $(patsubst %.S,$(BUILD)/%.o,$(KERN_ASM))
KERN_HDRS := $(wildcard kernel/*.h arch/x86_64/*.h mm/*.h drivers/*.h \
                        fs/*.h exec/*.h user/*.h common/include/tushi/*.h)

# Induced-fault kernel variants for the boot test (FAULT_MODE in main.c).
FAULTS := pf-unmapped pf-ro pf-nx div0 pf-guard pf-identity
FAULT_ELFS := $(foreach f,$(FAULTS),$(BUILD)/kernel-fault-$(f).elf)

.PHONY: all run test test-host test-boot clean
all: $(ESP) $(BUILD)/disk.img $(BUILD)/disk-m5.img

$(BUILD):
	mkdir -p $(BUILD)/esp/EFI/BOOT

$(BUILD)/boot.o: boot/boot.c boot/uefi.h boot/elf.h common/include/tushi/boot_info.h \
    crypto/ed25519.h crypto/update_key.h | $(BUILD)
	$(CLANG) $(BOOT_CFLAGS) -c $< -o $@
$(BUILD)/boot-sha512.o: crypto/sha512.c crypto/sha512.h | $(BUILD)
	$(CLANG) $(BOOT_CFLAGS) -c $< -o $@
$(BUILD)/boot-ed25519.o: crypto/ed25519.c crypto/ed25519.h crypto/sha512.h | $(BUILD)
	$(CLANG) $(BOOT_CFLAGS) -c $< -o $@

$(BUILD)/BOOTX64.EFI: $(BUILD)/boot.o $(BUILD)/boot-sha512.o $(BUILD)/boot-ed25519.o
	$(LLDLINK) /subsystem:efi_application /entry:efi_main /out:$@ $^

$(BUILD)/%.o: %.c $(KERN_HDRS) | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(KERN_CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) -target x86_64-unknown-elf -c $< -o $@

$(BUILD)/kernel.elf: $(KERN_OBJS) kernel/kernel.ld
	$(LLD) -T kernel/kernel.ld -o $@ $(KERN_OBJS)

# Fault variants: same objects, main.c recompiled with -DFAULT_MODE=n.
define FAULT_RULE
$(BUILD)/main-fault-$(1).o: kernel/main.c $(KERN_HDRS) | $(BUILD)
	$(CLANG) $(KERN_CFLAGS) -DFAULT_MODE=$(2) -c $$< -o $$@
$(BUILD)/kernel-fault-$(1).elf: $(BUILD)/main-fault-$(1).o \
    $(filter-out $(BUILD)/kernel/main.o,$(KERN_OBJS)) kernel/kernel.ld
	$(LLD) -T kernel/kernel.ld -o $$@ $(BUILD)/main-fault-$(1).o \
	    $(filter-out $(BUILD)/kernel/main.o,$(KERN_OBJS))
endef
$(eval $(call FAULT_RULE,pf-unmapped,1))
$(eval $(call FAULT_RULE,pf-ro,2))
$(eval $(call FAULT_RULE,pf-nx,3))
$(eval $(call FAULT_RULE,div0,4))
$(eval $(call FAULT_RULE,pf-guard,5))
$(eval $(call FAULT_RULE,pf-identity,6))

# User test program: freestanding ELF64, embedded into the kernel.
USER_CFLAGS := -target x86_64-unknown-elf -ffreestanding -fno-builtin \
               -fno-stack-protector -fno-pic -mcmodel=small -mno-red-zone \
               -mno-mmx -mno-sse -mno-sse2 $(WARN) $(COMMON_INC) -Iuser -O2
$(BUILD)/user/testprog.o: user/testprog.c user/libtushi.h user/testprog.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(USER_CFLAGS) -c $< -o $@
$(BUILD)/user/testprog.elf: $(BUILD)/user/testprog.o user/user.ld
	$(LLD) -T user/user.ld -o $@ $<
$(BUILD)/generated/testprog_elf.h: $(BUILD)/user/testprog.elf tools/embed.py
	mkdir -p $(dir $@)
	$(PYTHON) tools/embed.py $< $@ testprog_elf
$(BUILD)/kernel/m3_test.o: $(BUILD)/generated/testprog_elf.h
$(BUILD)/kernel/m4_test.o: $(BUILD)/generated/testprog_elf.h


# --- Native SDK programs (M5): crt0 + libtushi, Tushi PT_NOTE ---
SDK_CFLAGS := -target x86_64-unknown-elf -ffreestanding -fno-builtin \
              -fno-stack-protector -fno-pic -mcmodel=small -mno-red-zone \
              -mno-mmx -mno-sse -mno-sse2 $(WARN) $(COMMON_INC) -Isdk/include -Icompositor -O2
$(BUILD)/sdk/crt0.o: sdk/crt0.S | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) -target x86_64-unknown-elf -c $< -o $@
$(BUILD)/sdk/libtushi.o: sdk/libtushi.c sdk/include/tushi.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(SDK_CFLAGS) -c $< -o $@
define NATIVE_APP
$(BUILD)/apps/$(1).o: apps/$(1).c sdk/include/tushi.h | $(BUILD)
	mkdir -p $$(dir $$@)
	$$(CLANG) $$(SDK_CFLAGS) -c $$< -o $$@
$(BUILD)/apps/$(1): $(BUILD)/apps/$(1).o $(BUILD)/sdk/crt0.o \
    $(BUILD)/sdk/libtushi.o sdk/user.ld
	$$(LLD) -T sdk/user.ld -o $$@ $(BUILD)/sdk/crt0.o \
	    $(BUILD)/apps/$(1).o $(BUILD)/sdk/libtushi.o
endef
$(eval $(call NATIVE_APP,hello))
$(eval $(call NATIVE_APP,sh))
$(eval $(call NATIVE_APP,permtest))
$(eval $(call NATIVE_APP,netinfo))
$(eval $(call NATIVE_APP,serviced))
NATIVE_APPS := $(BUILD)/apps/hello $(BUILD)/apps/sh $(BUILD)/apps/permtest $(BUILD)/apps/netinfo $(BUILD)/apps/serviced

# --- GUI apps (M7 desktop + clients): SDK + gfx + gui_client ---
$(BUILD)/sdk/gfx.o: sdk/gfx.c sdk/include/gfx.h sdk/gfx_font.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(SDK_CFLAGS) -c $< -o $@
$(BUILD)/compositor/wayland_server.o: compositor/wayland_server.c \
    compositor/wayland.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(SDK_CFLAGS) -c $< -o $@
$(BUILD)/sdk/gui_client.o: sdk/gui_client.c sdk/include/gui_client.h \
    sdk/include/gfx.h sdk/include/tushi.h common/include/tushi/gui.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(SDK_CFLAGS) -c $< -o $@
define GUI_APP
$(BUILD)/apps/$(1).o: apps/$(1).c sdk/include/tushi.h \
    sdk/include/gfx.h sdk/include/gui_client.h \
    common/include/tushi/gui.h | $(BUILD)
	mkdir -p $$(dir $$@)
	$$(CLANG) $$(SDK_CFLAGS) -c $$< -o $$@
$(BUILD)/apps/$(1): $(BUILD)/apps/$(1).o $(BUILD)/sdk/crt0.o \
    $(BUILD)/sdk/libtushi.o $(BUILD)/sdk/gfx.o \
    $(BUILD)/sdk/gui_client.o $(2) \
    sdk/user.ld
	$$(LLD) -T sdk/user.ld -o $$@ $(BUILD)/sdk/crt0.o \
	    $(BUILD)/apps/$(1).o $(BUILD)/sdk/libtushi.o \
	    $(BUILD)/sdk/gfx.o $(BUILD)/sdk/gui_client.o $(2)
endef
$(eval $(call GUI_APP,desktop,$(BUILD)/compositor/wayland_server.o))
$(eval $(call GUI_APP,welcome))
$(eval $(call GUI_APP,demo))
$(eval $(call GUI_APP,explorer))
$(eval $(call GUI_APP,terminal))
$(eval $(call GUI_APP,text))
$(eval $(call GUI_APP,calculator))
$(eval $(call GUI_APP,taskmgr))
$(eval $(call GUI_APP,settings))
$(eval $(call GUI_APP,crashclient))
GUI_APPS := $(BUILD)/apps/desktop $(BUILD)/apps/welcome $(BUILD)/apps/demo \
    $(BUILD)/apps/explorer $(BUILD)/apps/terminal $(BUILD)/apps/text $(BUILD)/apps/calculator $(BUILD)/apps/taskmgr $(BUILD)/apps/settings \
    $(BUILD)/apps/crashclient

# --- Installer/updater (M10): SDK + fat32/tushifs/gpt/sha256 in ring 3 ---
INST_CFLAGS := $(SDK_CFLAGS) -Idrivers -Ifs -Ikernel -Icrypto
$(BUILD)/apps/installer.o: apps/installer.c apps/disk_shim.h fs/fat32.h fs/tushifs.h fs/gpt.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/updater.o: apps/updater.c apps/disk_shim.h fs/fat32.h kernel/update_pkg.h \
    crypto/ed25519.h crypto/update_key.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/fat32-user.o: fs/fat32.c fs/fat32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/tushifs-user.o: fs/tushifs.c fs/tushifs.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/gpt-user.o: fs/gpt.c fs/gpt.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/sha256-user.o: kernel/sha256.c kernel/sha256.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/sha512-user.o: crypto/sha512.c crypto/sha512.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/ed25519-user.o: crypto/ed25519.c crypto/ed25519.h crypto/sha512.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(INST_CFLAGS) -c $< -o $@
$(BUILD)/apps/installer: $(BUILD)/apps/installer.o $(BUILD)/sdk/crt0.o \
    $(BUILD)/sdk/libtushi.o $(BUILD)/apps/fat32-user.o \
    $(BUILD)/apps/tushifs-user.o $(BUILD)/apps/gpt-user.o sdk/user.ld
	$(LLD) -T sdk/user.ld -o $@ $(BUILD)/sdk/crt0.o \
	    $(BUILD)/apps/installer.o $(BUILD)/sdk/libtushi.o \
	    $(BUILD)/apps/fat32-user.o $(BUILD)/apps/tushifs-user.o \
	    $(BUILD)/apps/gpt-user.o
$(BUILD)/apps/updater: $(BUILD)/apps/updater.o $(BUILD)/sdk/crt0.o \
    $(BUILD)/sdk/libtushi.o $(BUILD)/apps/fat32-user.o \
    $(BUILD)/apps/sha256-user.o $(BUILD)/apps/sha512-user.o \
    $(BUILD)/apps/ed25519-user.o sdk/user.ld
	$(LLD) -T sdk/user.ld -o $@ $(BUILD)/sdk/crt0.o \
	    $(BUILD)/apps/updater.o $(BUILD)/sdk/libtushi.o \
	    $(BUILD)/apps/fat32-user.o $(BUILD)/apps/sha256-user.o \
	    $(BUILD)/apps/sha512-user.o $(BUILD)/apps/ed25519-user.o
M10_APPS := $(BUILD)/apps/installer $(BUILD)/apps/updater

# --- Linux compat app (M6): static, nostdlib, raw syscalls ---
$(BUILD)/compat/linux-hello: tests/compat/linux/linux_hello.c \
    tests/compat/linux/linux_sys.h tests/compat/linux/linux.ld | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) -target x86_64-unknown-linux-gnu -ffreestanding \
	    -fno-builtin -fno-stack-protector -fno-pic -mno-red-zone \
	    -mno-mmx -mno-sse -mno-sse2 $(WARN) -nostdlib -static -O2 \
	    -c tests/compat/linux/linux_hello.c -o $(BUILD)/compat/linux_hello.o
	$(LLD) --build-id=none -z noexecstack \
	    -T tests/compat/linux/linux.ld -o $@ \
	    $(BUILD)/compat/linux_hello.o

# --- Windows compat (M6): our kernel32.dll + PE console apps ---
WIN_CFLAGS := -target x86_64-pc-windows-msvc -ffreestanding \
              -fno-builtin -fno-stack-protector -mno-sse -mno-mmx \
              $(WARN) $(COMMON_INC) -Icompat/windows -O2
$(BUILD)/compat/kernel32.obj: compat/windows/kernel32.c \
    compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -c $< -o $@
$(BUILD)/compat/kernel32.dll: $(BUILD)/compat/kernel32.obj
	$(LLDLINK) /dll /nodefaultlib /entry:DllEntry \
	    /base:0x180000000 /implib:$(BUILD)/compat/kernel32.lib \
	    /out:$@ $<
$(BUILD)/compat/win_hello.obj: tests/compat/windows/win_hello.c \
    compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -c $< -o $@
$(BUILD)/compat/win-hello.exe: $(BUILD)/compat/win_hello.obj \
    $(BUILD)/compat/kernel32.dll
	$(LLDLINK) /entry:_start /subsystem:console /base:0x140000000 \
	    /nodefaultlib /out:$@ $(BUILD)/compat/win_hello.obj \
	    $(BUILD)/compat/kernel32.lib
$(BUILD)/compat/nosuch.lib: | $(BUILD)
	mkdir -p $(dir $@)
	printf 'LIBRARY nosuch.dll\nEXPORTS\n    NosuchFunction\n' \
	    > $(BUILD)/compat/nosuch.def
	$(LLDLINK) /lib /def:$(BUILD)/compat/nosuch.def /machine:x64 \
	    /out:$@
$(BUILD)/compat/win_bad.obj: tests/compat/windows/win_bad.c \
    compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -c $< -o $@
$(BUILD)/compat/win-bad.exe: $(BUILD)/compat/win_bad.obj \
    $(BUILD)/compat/kernel32.dll $(BUILD)/compat/nosuch.lib
	$(LLDLINK) /entry:_start /subsystem:console /base:0x140000000 \
	    /nodefaultlib /out:$@ $(BUILD)/compat/win_bad.obj \
	    $(BUILD)/compat/nosuch.lib $(BUILD)/compat/kernel32.lib


# --- M11 fase 5 compat: linux-posix, dynamic ELF, user32/testdll ---
LINUX_CFLAGS := -target x86_64-unknown-linux-gnu -ffreestanding \
    -fno-builtin -fno-stack-protector -mno-red-zone -mno-mmx \
    -mno-sse -mno-sse2 $(WARN) -nostdlib -O2
$(BUILD)/compat/linux-posix: tests/compat/linux/linux_posix.c \
    tests/compat/linux/linux_sys.h tests/compat/linux/linux.ld | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(LINUX_CFLAGS) -fno-pic -static \
	    -c tests/compat/linux/linux_posix.c \
	    -o $(BUILD)/compat/linux_posix.o
	$(LLD) --build-id=none -z noexecstack \
	    -T tests/compat/linux/linux.ld -o $@ \
	    $(BUILD)/compat/linux_posix.o
$(BUILD)/compat/linux-m12: tests/compat/linux/linux_m12.c \
    tests/compat/linux/linux_sys.h tests/compat/linux/linux.ld | $(BUILD)
	mkdir -p $(BUILD)/compat
	$(CLANG) $(LINUX_CFLAGS) -c tests/compat/linux/linux_m12.c \
	    -o $(BUILD)/compat/linux_m12.o
	$(LLD) -T tests/compat/linux/linux.ld -o $@ \
	    $(BUILD)/compat/linux_m12.o
$(BUILD)/compat/libtushilinux.so.1: compat/linux/libtushilinux.c | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(LINUX_CFLAGS) -fPIC -shared \
	    -Wl,-soname,libtushilinux.so.1 -Wl,--hash-style=sysv \
	    -Wl,-z,norelro -Wl,--build-id=none \
	    -o $@ compat/linux/libtushilinux.c
$(BUILD)/compat/ld-tushi.so.1: compat/linux/ld_tushi.c | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(LINUX_CFLAGS) -fPIC -shared -fvisibility=hidden \
	    -fno-plt -Wl,-e,_start -Wl,--hash-style=sysv \
	    -Wl,-z,norelro -Wl,--build-id=none \
	    -o $@ compat/linux/ld_tushi.c
$(BUILD)/compat/linux-dynamic: tests/compat/linux/linux_dyn.c \
    tests/compat/linux/linux_sys.h \
    $(BUILD)/compat/libtushilinux.so.1 | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(LINUX_CFLAGS) -fPIE -pie \
	    -Wl,--dynamic-linker,/lib/ld-tushi.so.1 \
	    -Wl,--hash-style=sysv -Wl,-z,norelro -Wl,--build-id=none \
	    -o $@ tests/compat/linux/linux_dyn.c \
	    -L$(BUILD)/compat -l:libtushilinux.so.1
# --- M13 Linux runtime: real musl apps (static + dynamic) ---
# Built with the host musl toolchain (Debian/Ubuntu: musl-tools).
# No musl binaries are committed: ld-musl/libc.so are copied from
# the toolchain into build/ and the disk image at build time.
# Missing toolchain = loud build failure with instructions,
# never a silent skip (CI installs musl-tools the same way).
MUSL_CC   ?= musl-gcc
MUSL_LIBC ?= /usr/lib/x86_64-linux-musl/libc.so
# Toolchain files as real prerequisites (review M13 LOW): a
# musl-tools upgrade must rebuild the apps and refresh the
# ld-musl/libc.so copies, never ship stale bytes. When the
# toolchain is absent these expand empty and the
# musl-toolchain-check order-only prerequisite fails loudly.
MUSL_CC_PATH := $(shell command -v $(MUSL_CC) 2>/dev/null)
MUSL_TOOLCHAIN_DEPS := $(MUSL_CC_PATH) $(wildcard $(MUSL_LIBC))
MUSL_SRC  := tests/compat/linux/musl
MUSL_CFLAGS := -O2 -Wall -Wextra -Werror
MUSL_STATIC := musl-hello musl-fileio musl-stress \
    musl-time-signal musl-proc musl-pthread musl-syscall \
    musl-review musl-epoll musl-unix musl-inet musl-userspace \
    musl-wayland musl-wayland-real musl-jobctl musl-net \
    musl-timestamps
MUSL_DYN := musl-dyn-hello musl-dyn-lib musl-dlopen musl-dyn-tls \
    musl-static-pie musl-dyn-loadmin musl-hardening
MUSL_BADINTERP := musl-badinterp-foreign musl-badinterp-malformed \
    musl-badinterp-nonexec musl-badinterp-relative \
    musl-badinterp-etexec musl-badinterp-selfinterp
MUSL_APPS := $(addprefix $(BUILD)/compat/,$(MUSL_STATIC) \
    $(MUSL_DYN) $(MUSL_BADINTERP))

.PHONY: musl-toolchain-check
musl-toolchain-check:
	@command -v $(MUSL_CC) >/dev/null 2>&1 || { \
	    echo "ERROR: $(MUSL_CC) not found. M13 musl apps need" \
	         "the musl toolchain:"; \
	    echo "  sudo apt-get install -y musl-tools"; \
	    echo "(or set MUSL_CC=/path/to/musl-gcc and" \
	         "MUSL_LIBC=/path/to/libc.so)"; \
	    exit 1; }
	@test -f "$(MUSL_LIBC)" || { \
	    echo "ERROR: musl libc not found at $(MUSL_LIBC)."; \
	    echo "  sudo apt-get install -y musl-tools"; \
	    echo "(or set MUSL_LIBC=/path/to/libc.so)"; \
	    exit 1; }

define MUSL_STATIC_RULE
$(BUILD)/compat/$(1): $(MUSL_SRC)/$(2).c $(MUSL_SRC)/musl_common.h \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $$(dir $$@)
	$(MUSL_CC) $(MUSL_CFLAGS) -static -o $$@ $(MUSL_SRC)/$(2).c
endef
$(eval $(call MUSL_STATIC_RULE,musl-hello,musl_hello))
$(eval $(call MUSL_STATIC_RULE,musl-fileio,musl_fileio))
$(eval $(call MUSL_STATIC_RULE,musl-stress,musl_stress))
$(eval $(call MUSL_STATIC_RULE,musl-time-signal,musl_time_signal))
$(eval $(call MUSL_STATIC_RULE,musl-proc,musl_proc))
$(eval $(call MUSL_STATIC_RULE,musl-pthread,musl_pthread))
$(eval $(call MUSL_STATIC_RULE,musl-syscall,musl_syscall))
$(eval $(call MUSL_STATIC_RULE,musl-review,musl_review))
$(eval $(call MUSL_STATIC_RULE,musl-epoll,musl_epoll))
$(eval $(call MUSL_STATIC_RULE,musl-unix,musl_unix))
$(eval $(call MUSL_STATIC_RULE,musl-inet,musl_inet))
$(eval $(call MUSL_STATIC_RULE,musl-net,musl_net))
$(eval $(call MUSL_STATIC_RULE,musl-userspace,musl_userspace))
$(eval $(call MUSL_STATIC_RULE,musl-wayland,musl_wayland))
$(eval $(call MUSL_STATIC_RULE,musl-jobctl,musl_jobctl))
$(eval $(call MUSL_STATIC_RULE,musl-timestamps,musl_timestamps))

# WAYLAND2: real libwayland-client (vendored upstream 1.22.0 +
# libffi 3.4.4, tests/compat/linux/wayland-client/README.md)
# linked static into musl_wayland_real.c. Vendored objects are
# built without -Wextra/-Werror (upstream is not clean under
# this repo's flags); our client keeps MUSL_CFLAGS strict.
WL_VENDOR := tests/compat/linux/wayland-client
WL_VENDOR_SRCS := $(WL_VENDOR)/src/wayland-client.c \
    $(WL_VENDOR)/src/connection.c \
    $(WL_VENDOR)/src/wayland-util.c \
    $(WL_VENDOR)/src/wayland-os.c \
    $(WL_VENDOR)/src/wayland-protocol.c \
    $(WL_VENDOR)/src/xdg-shell-protocol.c \
    $(WL_VENDOR)/libffi/ffi64.c \
    $(WL_VENDOR)/libffi/prep_cif.c \
    $(WL_VENDOR)/libffi/types.c \
    $(WL_VENDOR)/libffi/ffiw64.c
WL_VENDOR_OBJS := $(patsubst $(WL_VENDOR)/%.c,\
    $(BUILD)/compat/wayland-client/%.o,$(WL_VENDOR_SRCS)) \
    $(BUILD)/compat/wayland-client/libffi/unix64.o \
    $(BUILD)/compat/wayland-client/libffi/win64.o
WL_VENDOR_INC := -I$(WL_VENDOR)/include -I$(WL_VENDOR)/src \
    -I$(WL_VENDOR)/libffi
$(BUILD)/compat/wayland-client/%.o: $(WL_VENDOR)/%.c \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check
	mkdir -p $(dir $@)
	$(MUSL_CC) -O2 -Wall -Wno-unused-parameter \
	    $(WL_VENDOR_INC) -ffunction-sections -fdata-sections \
	    -c $< -o $@
$(BUILD)/compat/wayland-client/libffi/unix64.o: \
    $(WL_VENDOR)/libffi/unix64.S $(MUSL_TOOLCHAIN_DEPS) \
    | musl-toolchain-check
	mkdir -p $(dir $@)
	$(MUSL_CC) -O2 $(WL_VENDOR_INC) -c $< -o $@
$(BUILD)/compat/wayland-client/libffi/win64.o: \
    $(WL_VENDOR)/libffi/win64.S $(MUSL_TOOLCHAIN_DEPS) \
    | musl-toolchain-check
	mkdir -p $(dir $@)
	$(MUSL_CC) -O2 $(WL_VENDOR_INC) -c $< -o $@
$(BUILD)/compat/musl-wayland-real: \
    $(MUSL_SRC)/musl_wayland_real.c $(MUSL_SRC)/musl_common.h \
    $(WL_VENDOR_OBJS) $(MUSL_TOOLCHAIN_DEPS) \
    | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) $(WL_VENDOR_INC) \
	    -ffunction-sections -fdata-sections -static -o $@ \
	    $(MUSL_SRC)/musl_wayland_real.c $(WL_VENDOR_OBJS) \
	    -Wl,--gc-sections -lm

$(BUILD)/compat/libmusltest.so: $(MUSL_SRC)/libmusltest.c \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -shared -fPIC \
	    -Wl,-soname,libmusltest.so -o $@ $(MUSL_SRC)/libmusltest.c
$(BUILD)/compat/musl-dyn-hello: $(MUSL_SRC)/musl_dyn_hello.c \
    $(MUSL_SRC)/musl_common.h $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -o $@ $(MUSL_SRC)/musl_dyn_hello.c
$(BUILD)/compat/musl-dyn-lib: $(MUSL_SRC)/musl_dyn_lib.c \
    $(MUSL_SRC)/musl_common.h $(BUILD)/compat/libmusltest.so \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -o $@ $(MUSL_SRC)/musl_dyn_lib.c \
	    -L$(BUILD)/compat -lmusltest -Wl,-rpath,/lib
$(BUILD)/compat/musl-dlopen: $(MUSL_SRC)/musl_dlopen.c \
    $(MUSL_SRC)/musl_common.h $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -o $@ $(MUSL_SRC)/musl_dlopen.c
$(BUILD)/compat/musl-dyn-tls: $(MUSL_SRC)/musl_dyn_tls.c \
    $(MUSL_SRC)/musl_common.h $(BUILD)/compat/libmusltest.so \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -o $@ $(MUSL_SRC)/musl_dyn_tls.c \
	    -L$(BUILD)/compat -lmusltest -Wl,-rpath,/lib
# Negative PT_INTERP fixtures: foreign/malformed/non-executable/
# relative interpreter paths must fail exec with ENOENT/ENOEXEC/
# EACCES/ENOEXEC in the M6 self-test, never run.
define MUSL_BADINTERP_RULE
$(BUILD)/compat/$(1): $(MUSL_SRC)/musl_dyn_hello.c \
    $(MUSL_SRC)/musl_common.h $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $$(dir $$@)
	$(MUSL_CC) $(MUSL_CFLAGS) -o $$@ $(MUSL_SRC)/musl_dyn_hello.c \
	    -Wl,--dynamic-linker,$(2)
endef
$(eval $(call MUSL_BADINTERP_RULE,musl-badinterp-foreign,/lib/ld-linux-x86-64.so.2))
$(eval $(call MUSL_BADINTERP_RULE,musl-badinterp-malformed,/bin/bad-elf))
$(eval $(call MUSL_BADINTERP_RULE,musl-badinterp-nonexec,/etc/motd))
$(eval $(call MUSL_BADINTERP_RULE,musl-badinterp-relative,lib/ld.so))
$(eval $(call MUSL_BADINTERP_RULE,musl-badinterp-etexec,/bin/musl-hello))
$(eval $(call MUSL_BADINTERP_RULE,musl-badinterp-selfinterp,/bin/musl-dyn-hello))
$(BUILD)/compat/musl-static-pie: $(MUSL_SRC)/musl_static_pie.c \
    $(MUSL_SRC)/musl_common.h $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -static-pie -o $@ \
	    $(MUSL_SRC)/musl_static_pie.c
# Track E hardening app: static-PIE so the PIE bias is visible.
$(BUILD)/compat/musl-hardening: $(MUSL_SRC)/musl_hardening.c \
    $(MUSL_SRC)/musl_common.h $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -static-pie -o $@ \
	    $(MUSL_SRC)/musl_hardening.c
# Real ld-musl + libc.so from the toolchain (same bytes: the
# interpreter IS libc; DT_NEEDED of dynamic apps is libc.so).
$(BUILD)/compat/ld-musl-x86_64.so.1: $(wildcard $(MUSL_LIBC)) \
    | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(MUSL_LIBC)" $@
$(BUILD)/compat/libc.so: $(wildcard $(MUSL_LIBC)) \
    | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(MUSL_LIBC)" $@
# Interp fixture with load_min != 0 (review M13 M4): PT_LOADs at
# vaddr 0x20000; checks AT_BASE == load bias at runtime.
$(BUILD)/compat/interp-loadmin.so.1: \
    tests/compat/linux/interp_loadmin.c \
    tests/compat/linux/linux_sys.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(LINUX_CFLAGS) -fPIC -shared -fvisibility=hidden \
	    -fno-plt -Wl,-e,_start -Wl,-Ttext-segment=0x20000 \
	    -Wl,--hash-style=sysv -Wl,-z,norelro \
	    -Wl,--build-id=none -o $@ \
	    tests/compat/linux/interp_loadmin.c
$(BUILD)/compat/musl-dyn-loadmin: $(MUSL_SRC)/musl_dyn_hello.c \
    $(MUSL_SRC)/musl_common.h $(MUSL_TOOLCHAIN_DEPS) \
    | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -o $@ $(MUSL_SRC)/musl_dyn_hello.c \
	    -Wl,--dynamic-linker,/lib/interp-loadmin.so.1
# Build-time verification (review M13 LOW): ELF class/machine,
# PT_INTERP of every dynamic binary, and ld-musl/libc.so copies
# byte-identical to the toolchain (not stale).
.PHONY: musl-verify
musl-verify: $(MUSL_APPS) $(BUILD)/compat/ld-musl-x86_64.so.1 \
    $(BUILD)/compat/libc.so $(BUILD)/compat/libmusltest.so \
    $(BUILD)/compat/interp-loadmin.so.1 \
    tools/verify_musl.py | musl-toolchain-check
	$(PYTHON) tools/verify_musl.py --build-dir $(BUILD)/compat \
	    --musl-libc "$(MUSL_LIBC)"

# --- M17 TLS: Mbed TLS 3.6.2 client (musl-tls) ---
# Pinned official tarball fetched + sha256-verified into
# build/tls-src by tests/linux-compat/tls/fetch.sh (dual
# Apache-2.0 OR GPL-2.0-or-later, taken under Apache-2.0; see
# docs/THIRD-PARTY.md). No Mbed TLS source/binary is committed.
# The test CA is generated at build time (build/m17-tls/): its
# certificate is embedded in musl-tls, and the boot harness
# signs the peer's server certificates with the CA key. It is a
# test fixture, never a production trust anchor.
TLS_SRC := $(BUILD)/tls-src
TLS_DIR := $(TLS_SRC)/mbedtls-3.6.2
TLS_LIBS := $(TLS_DIR)/library/libmbedtls.a \
    $(TLS_DIR)/library/libmbedx509.a \
    $(TLS_DIR)/library/libmbedcrypto.a
$(TLS_SRC)/.fetched: tests/linux-compat/tls/fetch.sh \
    | musl-toolchain-check $(BUILD)
	sh tests/linux-compat/tls/fetch.sh $(TLS_SRC)
	touch $@
$(TLS_SRC)/.libs-built: $(TLS_SRC)/.fetched \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check
	$(MAKE) -C $(TLS_DIR) lib CC=$(MUSL_CC) AR=ar CFLAGS='-O2'
	touch $@
$(TLS_LIBS): $(TLS_SRC)/.libs-built
	@test -f $@ || { echo "ERROR: $@ missing after mbedtls build"; exit 1; }
$(BUILD)/m17-tls/ca.crt: | $(BUILD)
	mkdir -p $(BUILD)/m17-tls
	openssl req -x509 -newkey rsa:2048 -nodes \
	    -keyout $(BUILD)/m17-tls/ca.key -out $@ -days 3650 \
	    -subj "/CN=Tushi OS NEXT Test CA" \
	    -addext "basicConstraints=critical,CA:TRUE" \
	    -addext "keyUsage=critical,keyCertSign,cRLSign"
$(BUILD)/generated/m17_tls_ca.h: $(BUILD)/m17-tls/ca.crt \
    tools/embed.py | $(BUILD)
	mkdir -p $(BUILD)/generated
	$(PYTHON) tools/embed.py $< $@ m17_tls_ca
$(BUILD)/compat/musl-tls: $(MUSL_SRC)/musl_tls.c \
    $(MUSL_SRC)/musl_common.h $(TLS_LIBS) \
    $(BUILD)/generated/m17_tls_ca.h \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) $(MUSL_CFLAGS) -static \
	    -I$(TLS_DIR)/include -I$(BUILD)/generated \
	    -o $@ $(MUSL_SRC)/musl_tls.c \
	    -L$(TLS_DIR)/library -lmbedtls -lmbedx509 -lmbedcrypto
.PHONY: tls
tls: $(BUILD)/compat/musl-tls

# --- Swarm track E: big third-party musl apps (Lua + SQLite) ---
# Pinned official sources fetched + checksum-verified into
# build/apps-src by tests/linux-compat/apps/fetch.sh (Lua
# 5.4.8 MIT, SQLite 3.50.4 amalgamation public domain; see
# docs/THIRD-PARTY.md). No third-party source is committed.
# A blocked download fails the build loudly, never a skip;
# a cached archive with a matching checksum needs no network.
APPS_SRC := $(BUILD)/apps-src
APPS_BINS := $(BUILD)/compat/lua $(BUILD)/compat/sqlite3 \
    $(BUILD)/compat/sqlite-test
$(APPS_SRC)/.fetched: tests/linux-compat/apps/fetch.sh \
    | musl-toolchain-check $(BUILD)
	sh tests/linux-compat/apps/fetch.sh $(APPS_SRC)
	touch $@
$(BUILD)/compat/lua: $(APPS_SRC)/.fetched \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	srcs=""; for f in $(APPS_SRC)/lua-5.4.8/src/*.c; do \
	    case $$f in */luac.c) ;; *) srcs="$$srcs $$f";; esac; \
	done; \
	$(MUSL_CC) -O2 -s -static -DLUA_USE_POSIX -o $@ $$srcs -lm
SQLITE_DEFS := -DSQLITE_THREADSAFE=1 \
    -DSQLITE_OMIT_LOAD_EXTENSION
$(BUILD)/compat/sqlite-test: $(APPS_SRC)/.fetched \
    tests/linux-compat/apps/sqlite_test.c \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) -O2 -s -static $(SQLITE_DEFS) \
	    -I$(APPS_SRC)/sqlite-amalgamation-3500400 -o $@ \
	    tests/linux-compat/apps/sqlite_test.c \
	    $(APPS_SRC)/sqlite-amalgamation-3500400/sqlite3.c \
	    -lm -lpthread
$(BUILD)/compat/sqlite3: $(APPS_SRC)/.fetched \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) -O2 -s -static $(SQLITE_DEFS) \
	    -DSQLITE_ENABLE_MATH_FUNCTIONS \
	    -I$(APPS_SRC)/sqlite-amalgamation-3500400 -o $@ \
	    $(APPS_SRC)/sqlite-amalgamation-3500400/shell.c \
	    $(APPS_SRC)/sqlite-amalgamation-3500400/sqlite3.c \
	    -lm -lpthread
.PHONY: apps
apps: $(APPS_BINS)

# --- BusyBox (real upstream, static musl) ---
# Pinned tarball fetched + sha256-verified into the build cache
# by tests/linux-compat/busybox/build-busybox.sh; no BusyBox
# source/binary committed (GPL-2.0, docs/THIRD-PARTY.md).
# BUSYBOX_TARBALL=/path overrides the download for offline/CI
# caches (checksum still pinned). Applet proof:
# tests/linux-compat/busybox/busybox-test.sh, run by the M6
# self-test as /bin/busybox sh /etc/busybox-test.sh (exit 48).
BUSYBOX_DIR := tests/linux-compat/busybox
$(BUILD)/compat/busybox: $(BUSYBOX_DIR)/build-busybox.sh \
    $(BUSYBOX_DIR)/busybox.config.fragment \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	MUSL_CC="$(MUSL_CC)" $(BUSYBOX_DIR)/build-busybox.sh \
	    $@ $(BUILD)/busybox-cache
# --- SWARM2 track D + SWARM3 track F: upstream tools ---
# (HOTSPOT: Makefile) GNU make 4.4.1 + GNU tar 1.35 + GNU
# gzip 1.13 + curl 8.11.1 WITH TLS (mbedTLS 3.6.2, the M17
# pin above; Mozilla CA bundle cacert-2026-12-03.pem pinned
# + sha256, shipped /etc/ssl/certs/ca-certificates.crt and
# compiled in as curl's default --with-ca-bundle), pinned
# tarballs fetched + sha256-verified into build/tools-cache
# by tests/linux-compat/tools/build-tools.sh and built static
# with musl-gcc; no third-party source/binary committed
# (GPL-3.0 / curl licence / MPL-2.0 CA data,
# docs/THIRD-PARTY.md). TOOLS_TARBALL_DIR=/path supplies
# pre-fetched tarballs offline (checksum still pinned).
# Proofs: tools-test.sh by the M6 self-test (exit 54, loopback
# HTTP via /bin/tools-httpd) and curl-https-test.sh in the
# M17 boot scenario (exit 55, verified HTTPS vs local peer;
# real internet NOT TESTED). /etc/ssl/certs/tushi-test-ca.crt
# is the build-time M17 test CA cert (public cert only, NOT
# in the default bundle) so curl --cacert can verify the
# harness peer; production trust is the Mozilla bundle.
TOOLS_DIR := tests/linux-compat/tools
TOOLS_BINS := $(BUILD)/compat/tools/make $(BUILD)/compat/tools/tar \
    $(BUILD)/compat/tools/gzip $(BUILD)/compat/tools/curl \
    $(BUILD)/compat/tools/ca-certificates.crt
$(TOOLS_BINS) &: $(TOOLS_DIR)/build-tools.sh $(TLS_LIBS) \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(BUILD)/compat/tools
	MUSL_CC="$(MUSL_CC)" MBEDTLS_DIR="$(abspath $(TLS_DIR))" \
	    $(TOOLS_DIR)/build-tools.sh \
	    $(BUILD)/compat/tools $(BUILD)/tools-cache
$(BUILD)/compat/tools-httpd: $(TOOLS_DIR)/tools_httpd.c \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(MUSL_CC) -O2 -s -static -o $@ $(TOOLS_DIR)/tools_httpd.c
.PHONY: tools
tools: $(TOOLS_BINS) $(BUILD)/compat/tools-httpd
# --- SWARM2 track C: real CPython (static musl) (HOTSPOT) ---
# CPython 3.12.12 official tarball pinned + sha256/MD5-verified
# into the build cache by
# tests/linux-compat/python/build-python.sh; no CPython
# source/binary committed (PSF license, docs/THIRD-PARTY.md).
# Essential extension modules built in via the committed
# Setup.local (no dlopen: static binary, declared); stdlib
# subset (stdlib-files.txt) shipped stored as hash-based
# .pyc (no zlib) in /usr/lib/python312.zip, found via the
# compiled-in --prefix=/usr sys.path with no env vars
# (real os.py landmark + empty lib-dynload dir for
# getpath). PYTHON_TARBALL=
# overrides the download for offline/CI caches (checksums
# still pinned). Proof: M6 self-test runs
# /bin/python3 /usr/share/python/selftest.py (exit 54).
# Binary must fit kernel EXEC_IMAGE_MAX (4 MiB) and the
# zip the TushiFS max file size (4,243,456 B):
# python-verify asserts both, never a skip.
PYTHON_DIR := tests/linux-compat/python
PYTHON_IMAGE_FILES := $(BUILD)/compat/python3 \
    $(BUILD)/compat/python312.zip \
    $(BUILD)/compat/python-os-landmark.py
$(PYTHON_IMAGE_FILES) &: $(PYTHON_DIR)/build-python.sh \
    $(PYTHON_DIR)/Setup.local $(PYTHON_DIR)/stdlib-files.txt \
    $(PYTHON_DIR)/shrink_python.py \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(BUILD)/compat
	MUSL_CC="$(MUSL_CC)" $(PYTHON_DIR)/build-python.sh \
	    $(BUILD)/compat/python3 $(BUILD)/compat/python312.zip \
	    $(BUILD)/compat/python-os-landmark.py \
	    $(BUILD)/python-cache
.PHONY: python python-verify
python: $(PYTHON_IMAGE_FILES)
python-verify: $(PYTHON_IMAGE_FILES) \
    $(PYTHON_DIR)/verify_python.py | musl-toolchain-check
	$(PYTHON) $(PYTHON_DIR)/verify_python.py \
	    $(BUILD)/compat/python3 $(BUILD)/compat/python312.zip \
	    $(PYTHON_DIR)/stdlib-files.txt
# --- SWARM3 track B: real upstream git (HOTSPOT: Makefile) ---
# git 2.47.1 + zlib 1.3.1, pinned tarballs fetched +
# sha256-verified into build/git-cache by
# tests/linux-compat/git/build-git.sh and built static with
# musl-gcc (single binary, builtin subcommands only;
# NO_CURL/NO_EXPAT/NO_OPENSSL/NO_GETTEXT/NO_PERL/NO_PYTHON/
# NO_TCLTK declared in the script); no third-party
# source/binary committed (GPL-2.0-only git, zlib licence,
# docs/THIRD-PARTY.md). GIT_TARBALL_DIR=/path supplies
# pre-fetched tarballs offline (checksum still pinned).
# Proof: tests/linux-compat/git/git-test.sh, run by the M6
# self-test as /bin/busybox sh /etc/git-test.sh (exit 55).
GIT_DIR := tests/linux-compat/git
$(BUILD)/compat/git: $(GIT_DIR)/build-git.sh \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	MUSL_CC="$(MUSL_CC)" $(GIT_DIR)/build-git.sh \
	    $@ $(BUILD)/git-cache
.PHONY: git
git: $(BUILD)/compat/git
# --- SWARM3 track C: cairo/fontconfig stack (HOTSPOT: Makefile) ---
# Real upstream cairo 1.16.0 + pixman 0.42.2 + fontconfig
# 2.15.0 + freetype 2.13.3 + expat 2.6.4 + libpng 1.6.43 +
# zlib 1.3.1 + DejaVu Sans 2.37, pinned tarballs fetched +
# sha256-verified into build/cairo-cache by
# tests/linux-compat/cairo/build-cairo.sh and built static
# with musl-gcc; no third-party source/binary/font committed
# (licences in docs/THIRD-PARTY.md). CAIRO_TARBALL_DIR=/path
# supplies pre-fetched tarballs offline (checksum still
# pinned). Host build tools: pkg-config, gperf, unzip (CI
# installs them; missing = loud failure in the script).
# Proof: /bin/cairo-test (image surface + fontconfig match +
# PNG on TushiFS, pixel/hash asserted), M6 self-test exit 55;
# /etc/fonts/fonts.conf is ours, font in /usr/share/fonts.
CAIRO_DIR := tests/linux-compat/cairo
$(BUILD)/compat/cairo-test $(BUILD)/compat/DejaVuSans.ttf &: \
    $(CAIRO_DIR)/build-cairo.sh $(CAIRO_DIR)/cairo_test.c \
    $(MUSL_TOOLCHAIN_DEPS) | musl-toolchain-check $(BUILD)
	mkdir -p $(BUILD)/compat
	MUSL_CC="$(MUSL_CC)" $(CAIRO_DIR)/build-cairo.sh \
	    $(BUILD)/compat/cairo-test \
	    $(BUILD)/compat/DejaVuSans.ttf $(BUILD)/cairo-cache
.PHONY: cairo
cairo: $(BUILD)/compat/cairo-test $(BUILD)/compat/DejaVuSans.ttf
# --- SWARM track C: real glibc prototype (HOTSPOT: Makefile) ---
# Apps in tests/linux-compat/glibc/ compiled UNMODIFIED with the
# host gcc against host glibc (Ubuntu 24.04, glibc 2.39):
# PT_INTERP /lib64/ld-linux-x86-64.so.2, DT_NEEDED libc.so.6.
# No glibc/system binary is committed: ld-linux, libc.so.6,
# libpcre2 and the unmodified system sed/grep are copied from
# the host into build/ and the disk image at build time
# (/lib64/ld-linux-x86-64.so.2, /lib/x86_64-linux-gnu/*.so --
# ld-linux's own trusted search dirs). License: glibc is
# LGPL-2.1-or-later, libpcre2 BSD-3-Clause, sed/grep GPL-3.0;
# declared in docs/THIRD-PARTY.md, shipped by make release.
# Missing host files = loud failure, never a silent skip.
GLIBC_CC    ?= gcc
GLIBC_LD    ?= /lib/x86_64-linux-gnu/ld-linux-x86-64.so.2
GLIBC_LIBC  ?= /lib/x86_64-linux-gnu/libc.so.6
GLIBC_SED   ?= /usr/bin/sed
GLIBC_GREP  ?= /usr/bin/grep
GLIBC_PCRE2 ?= /lib/x86_64-linux-gnu/libpcre2-8.so.0
GLIBC_ACL   ?= /lib/x86_64-linux-gnu/libacl.so.1
GLIBC_SELINUX ?= /lib/x86_64-linux-gnu/libselinux.so.1
# SWARM2 track E (glibc2): more unmodified Ubuntu system
# binaries, chosen by dependency cost. ls/mkdir need only
# libselinux+libc, cat/rm/head/wc only libc, cp adds
# libacl+libattr, mawk adds libm (gawk would need
# readline/mpfr/gmp/tinfo/sigsegv; sort needs libcrypto
# 5.3 MiB, more than the free space of the 16 MiB disk
# image: both declared not included). libnss_files is the
# NSS files backend dlopened by glibc for getpwnam.
GLIBC_LS    ?= /usr/bin/ls
GLIBC_CAT   ?= /usr/bin/cat
GLIBC_CP    ?= /usr/bin/cp
GLIBC_MKDIR ?= /usr/bin/mkdir
GLIBC_RM    ?= /usr/bin/rm
GLIBC_HEAD  ?= /usr/bin/head
GLIBC_WC    ?= /usr/bin/wc
GLIBC_MAWK  ?= /usr/bin/mawk
GLIBC_ATTR  ?= /lib/x86_64-linux-gnu/libattr.so.1
GLIBC_LIBM  ?= /lib/x86_64-linux-gnu/libm.so.6
GLIBC_NSS_FILES ?= /lib/x86_64-linux-gnu/libnss_files.so.2
# pthread_cancel unwinds through libgcc_s (dlopened by glibc).
GLIBC_LIBGCC_S ?= /lib/x86_64-linux-gnu/libgcc_s.so.1
# Real Ubuntu C.UTF-8 locale category files (glibc setlocale
# reads /usr/lib/locale/C.utf8/LC_*; no locale archive).
GLIBC_LOCALE_DIR ?= /usr/lib/locale/C.utf8
GLIBC_LOCALE_FILES := LC_ADDRESS LC_COLLATE LC_CTYPE \
    LC_IDENTIFICATION LC_MEASUREMENT LC_MONETARY LC_NAME \
    LC_NUMERIC LC_PAPER LC_TELEPHONE LC_TIME \
    LC_MESSAGES/SYS_LC_MESSAGES
GLIBC_SRC   := tests/linux-compat/glibc
GLIBC_CFLAGS := -O2 -Wall -Wextra -Werror
GLIBC_APPS  := glibc-hello glibc-fileio glibc-pthread \
    glibc-dlopen glibc-syscall glibc-pthread2
GLIBC_HOST_DEPS := $(shell command -v $(GLIBC_CC) 2>/dev/null) \
    $(wildcard $(GLIBC_LD) $(GLIBC_LIBC) $(GLIBC_SED) \
               $(GLIBC_GREP) $(GLIBC_PCRE2) $(GLIBC_ACL) \
               $(GLIBC_SELINUX) $(GLIBC_LS) $(GLIBC_CAT) \
               $(GLIBC_CP) $(GLIBC_MKDIR) $(GLIBC_RM) \
               $(GLIBC_HEAD) $(GLIBC_WC) $(GLIBC_MAWK) \
               $(GLIBC_ATTR) $(GLIBC_LIBM) $(GLIBC_NSS_FILES) \
               $(GLIBC_LIBGCC_S) \
               $(addprefix $(GLIBC_LOCALE_DIR)/, \
                           $(GLIBC_LOCALE_FILES)))

.PHONY: glibc-toolchain-check
glibc-toolchain-check:
	@command -v $(GLIBC_CC) >/dev/null 2>&1 || { \
	    echo "ERROR: $(GLIBC_CC) not found. glibc apps need"; \
	    echo "the host gcc + glibc (Ubuntu 24.04):"; \
	    echo "  sudo apt-get install -y gcc libc6 sed grep"; \
	    exit 1; }
	@for f in "$(GLIBC_LD)" "$(GLIBC_LIBC)" "$(GLIBC_SED)" \
	    "$(GLIBC_GREP)" "$(GLIBC_PCRE2)" "$(GLIBC_ACL)" \
	    "$(GLIBC_SELINUX)" "$(GLIBC_LS)" "$(GLIBC_CAT)" \
	    "$(GLIBC_CP)" "$(GLIBC_MKDIR)" "$(GLIBC_RM)" \
	    "$(GLIBC_HEAD)" "$(GLIBC_WC)" "$(GLIBC_MAWK)" \
	    "$(GLIBC_ATTR)" "$(GLIBC_LIBM)" "$(GLIBC_NSS_FILES)"; do \
	    test -f "$$f" || { \
	        echo "ERROR: host glibc/system file not found: $$f"; \
	        echo "  sudo apt-get install -y gcc libc6 sed grep libpcre2-8-0 coreutils mawk libattr1"; \
	        echo "(or set GLIBC_LD/GLIBC_LIBC/GLIBC_SED/GLIBC_GREP/GLIBC_PCRE2)"; \
	        exit 1; }; \
	done

define GLIBC_APP_RULE
$(BUILD)/compat/$(1): $(GLIBC_SRC)/$(2).c $(GLIBC_SRC)/glibc_common.h \
    $(GLIBC_HOST_DEPS) | glibc-toolchain-check $(BUILD)
	mkdir -p $$(dir $$@)
	$(GLIBC_CC) $(GLIBC_CFLAGS) -o $$@ $(GLIBC_SRC)/$(2).c
endef
$(eval $(call GLIBC_APP_RULE,glibc-hello,glibc_hello))
$(eval $(call GLIBC_APP_RULE,glibc-fileio,glibc_fileio))
$(eval $(call GLIBC_APP_RULE,glibc-pthread,glibc_pthread))
$(eval $(call GLIBC_APP_RULE,glibc-dlopen,glibc_dlopen))
$(eval $(call GLIBC_APP_RULE,glibc-syscall,glibc_syscall))
$(eval $(call GLIBC_APP_RULE,glibc-pthread2,glibc_pthread2))
# Shared object dlopen()ed by glibc-dlopen (ctor/TLS/dlsym).
$(BUILD)/compat/glibc/libglibctest.so: $(GLIBC_SRC)/libglibctest.c \
    $(GLIBC_HOST_DEPS) | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	$(GLIBC_CC) $(GLIBC_CFLAGS) -shared -fPIC -o $@ \
	    $(GLIBC_SRC)/libglibctest.c
# Unmodified system binaries + runtime libraries, copied from
# the host at build time (cp follows symlinks: real bytes).
$(BUILD)/compat/glibc/ld-linux-x86-64.so.2: $(wildcard $(GLIBC_LD)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_LD)" $@
$(BUILD)/compat/glibc/libc.so.6: $(wildcard $(GLIBC_LIBC)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_LIBC)" $@
$(BUILD)/compat/glibc/libpcre2-8.so.0: $(wildcard $(GLIBC_PCRE2)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_PCRE2)" $@
$(BUILD)/compat/glibc/libacl.so.1: $(wildcard $(GLIBC_ACL)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_ACL)" $@
$(BUILD)/compat/glibc/libselinux.so.1: $(wildcard $(GLIBC_SELINUX)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_SELINUX)" $@
$(BUILD)/compat/sed-sys: $(wildcard $(GLIBC_SED)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_SED)" $@
$(BUILD)/compat/grep-sys: $(wildcard $(GLIBC_GREP)) \
    | glibc-toolchain-check $(BUILD)
	mkdir -p $(dir $@)
	cp "$(GLIBC_GREP)" $@
# Generic host-copy rule for the glibc2 system binaries/libs.
define GLIBC_COPY_RULE
$(BUILD)/compat/$(1): $(wildcard $(2)) | glibc-toolchain-check $(BUILD)
	mkdir -p $$(dir $$@)
	cp "$(2)" $$@
endef
$(eval $(call GLIBC_COPY_RULE,ls-sys,$(GLIBC_LS)))
$(eval $(call GLIBC_COPY_RULE,cat-sys,$(GLIBC_CAT)))
$(eval $(call GLIBC_COPY_RULE,cp-sys,$(GLIBC_CP)))
$(eval $(call GLIBC_COPY_RULE,mkdir-sys,$(GLIBC_MKDIR)))
$(eval $(call GLIBC_COPY_RULE,rm-sys,$(GLIBC_RM)))
$(eval $(call GLIBC_COPY_RULE,head-sys,$(GLIBC_HEAD)))
$(eval $(call GLIBC_COPY_RULE,wc-sys,$(GLIBC_WC)))
$(eval $(call GLIBC_COPY_RULE,mawk-sys,$(GLIBC_MAWK)))
$(eval $(call GLIBC_COPY_RULE,glibc/libattr.so.1,$(GLIBC_ATTR)))
$(eval $(call GLIBC_COPY_RULE,glibc/libm.so.6,$(GLIBC_LIBM)))
$(eval $(call GLIBC_COPY_RULE,glibc/libnss_files.so.2,$(GLIBC_NSS_FILES)))
$(eval $(call GLIBC_COPY_RULE,glibc/libgcc_s.so.1,$(GLIBC_LIBGCC_S)))
$(foreach f,$(GLIBC_LOCALE_FILES),$(eval $(call GLIBC_COPY_RULE,glibc/locale/C.utf8/$(f),$(GLIBC_LOCALE_DIR)/$(f))))
GLIBC_SYS_BINS := sed-sys grep-sys ls-sys cat-sys cp-sys \
    mkdir-sys rm-sys head-sys wc-sys mawk-sys
GLIBC_IMAGE_FILES := $(addprefix $(BUILD)/compat/,$(GLIBC_APPS)) \
    $(addprefix $(BUILD)/compat/,$(GLIBC_SYS_BINS)) \
    $(BUILD)/compat/glibc/ld-linux-x86-64.so.2 \
    $(BUILD)/compat/glibc/libc.so.6 \
    $(BUILD)/compat/glibc/libpcre2-8.so.0 \
    $(BUILD)/compat/glibc/libacl.so.1 \
    $(BUILD)/compat/glibc/libselinux.so.1 \
    $(BUILD)/compat/glibc/libattr.so.1 \
    $(BUILD)/compat/glibc/libm.so.6 \
    $(BUILD)/compat/glibc/libnss_files.so.2 \
    $(BUILD)/compat/glibc/libgcc_s.so.1 \
    $(BUILD)/compat/glibc/libglibctest.so \
    $(addprefix $(BUILD)/compat/glibc/locale/C.utf8/, \
                $(GLIBC_LOCALE_FILES))
.PHONY: glibc-verify
glibc-verify: $(GLIBC_IMAGE_FILES) \
    $(GLIBC_SRC)/verify_glibc.py | glibc-toolchain-check
	$(PYTHON) $(GLIBC_SRC)/verify_glibc.py \
	    --build-dir $(BUILD)/compat \
	    --glibc-ld "$(GLIBC_LD)" --glibc-libc "$(GLIBC_LIBC)" \
	    --sys-sed "$(GLIBC_SED)" --sys-grep "$(GLIBC_GREP)" \
	    --sys-pcre2 "$(GLIBC_PCRE2)" --sys-acl "$(GLIBC_ACL)" \
	    --sys-selinux "$(GLIBC_SELINUX)" \
	    --sys-ls "$(GLIBC_LS)" --sys-cat "$(GLIBC_CAT)" \
	    --sys-cp "$(GLIBC_CP)" --sys-mkdir "$(GLIBC_MKDIR)" \
	    --sys-rm "$(GLIBC_RM)" --sys-head "$(GLIBC_HEAD)" \
	    --sys-wc "$(GLIBC_WC)" --sys-mawk "$(GLIBC_MAWK)" \
	    --sys-attr "$(GLIBC_ATTR)" --sys-libm "$(GLIBC_LIBM)" \
	    --sys-nss-files "$(GLIBC_NSS_FILES)" \
	    --sys-locale-dir "$(GLIBC_LOCALE_DIR)" \
	    --sys-libgcc-s "$(GLIBC_LIBGCC_S)"

$(BUILD)/compat/user32.obj: compat/windows/user32.c \
    compat/windows/user32.h compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -Isdk/include -Isdk -c $< -o $@
$(BUILD)/compat/gfx-win.obj: sdk/gfx.c sdk/include/gfx.h \
    sdk/gfx_font.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -Isdk/include -Isdk -c $< -o $@
$(BUILD)/compat/user32.dll: $(BUILD)/compat/user32.obj \
    $(BUILD)/compat/gfx-win.obj $(BUILD)/compat/kernel32.dll
	$(LLDLINK) /dll /nodefaultlib /entry:DllEntry \
	    /base:0x1a0000000 /implib:$(BUILD)/compat/user32.lib \
	    /out:$@ $(BUILD)/compat/user32.obj \
	    $(BUILD)/compat/gfx-win.obj $(BUILD)/compat/kernel32.lib
$(BUILD)/compat/testdll.obj: compat/windows/testdll.c \
    compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -c $< -o $@
$(BUILD)/compat/testdll.dll: $(BUILD)/compat/testdll.obj \
    $(BUILD)/compat/kernel32.dll
	$(LLDLINK) /dll /nodefaultlib /entry:DllEntry \
	    /base:0x1b0000000 /out:$@ $(BUILD)/compat/testdll.obj \
	    $(BUILD)/compat/kernel32.lib
$(BUILD)/compat/win_posix.obj: tests/compat/windows/win_posix.c \
    compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -c $< -o $@
$(BUILD)/compat/win-posix.exe: $(BUILD)/compat/win_posix.obj \
    $(BUILD)/compat/kernel32.dll
	$(LLDLINK) /entry:_start /subsystem:console /base:0x140000000 \
	    /nodefaultlib /out:$@ $(BUILD)/compat/win_posix.obj \
	    $(BUILD)/compat/kernel32.lib
$(BUILD)/compat/win_gui.obj: tests/compat/windows/win_gui.c \
    compat/windows/user32.h compat/windows/win32.h | $(BUILD)
	mkdir -p $(dir $@)
	$(CLANG) $(WIN_CFLAGS) -c $< -o $@
$(BUILD)/compat/win-gui.exe: $(BUILD)/compat/win_gui.obj \
    $(BUILD)/compat/kernel32.dll $(BUILD)/compat/user32.dll
	$(LLDLINK) /entry:_start /subsystem:console /base:0x140000000 \
	    /nodefaultlib /out:$@ $(BUILD)/compat/win_gui.obj \
	    $(BUILD)/compat/user32.lib $(BUILD)/compat/kernel32.lib

# Update signing TEST key fixture (M11): Ed25519 seed 00..1f,
# published on purpose; its public key is embedded in
# crypto/update_key.h (tushi-test-key-1). It proves the mechanism
# and authenticates NOTHING in production. The private seed never
# ships on the device; production provisioning is documented in
# docs/SECURITY.md. Wrong-key and legacy-HMAC fixtures exist so
# the updater rejection paths are boot-tested.
$(BUILD)/update-test-seed.hex: | $(BUILD)
	printf '000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n' > $@
$(BUILD)/update-wrong-seed.hex: | $(BUILD)
	printf 'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\n' > $@
$(BUILD)/update-legacy.key: | $(BUILD)
	printf '00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n' > $@

# Detached kernel signature for slot A (bootloader verifies).
$(BUILD)/kernel.sig: $(BUILD)/kernel.elf $(BUILD)/update-test-seed.hex tools/update_pkg.py
	$(PYTHON) tools/update_pkg.py sign-file \
	    --signing-key-file $(BUILD)/update-test-seed.hex \
	    --in $(BUILD)/kernel.elf --out $@ --force

# Update package fixture v2: kernel payload, package_version 2,
# Ed25519-signed with the test key. Corrupt flips a payload byte;
# wrongkey is signed by another key; legacy is HMAC-only v1.
$(BUILD)/update.tupd: $(BUILD)/kernel.elf $(BUILD)/update-test-seed.hex tools/update_pkg.py
	$(PYTHON) tools/update_pkg.py create \
	    --signing-key-file $(BUILD)/update-test-seed.hex \
	    --key-id tushi-test-key-1 \
	    --version 2 --target /KERNEL.ELF \
	    --payload $(BUILD)/kernel.elf --out $@ --force
# v3 fixture: second update after B is committed must target A.
$(BUILD)/update3.tupd: $(BUILD)/kernel.elf $(BUILD)/update-test-seed.hex tools/update_pkg.py
	$(PYTHON) tools/update_pkg.py create \
	    --signing-key-file $(BUILD)/update-test-seed.hex \
	    --key-id tushi-test-key-1 \
	    --version 3 --target /KERNEL.ELF \
	    --payload $(BUILD)/kernel.elf --out $@ --force
$(BUILD)/update-corrupt.tupd: $(BUILD)/update.tupd
	$(PYTHON) -c "d=bytearray(open('$<','rb').read()); d[-1]^=0xFF; open('$@','wb').write(d)"
$(BUILD)/update-wrongkey.tupd: $(BUILD)/kernel.elf $(BUILD)/update-wrong-seed.hex tools/update_pkg.py
	$(PYTHON) tools/update_pkg.py create \
	    --signing-key-file $(BUILD)/update-wrong-seed.hex \
	    --key-id tushi-test-key-1 \
	    --version 2 --target /KERNEL.ELF \
	    --payload $(BUILD)/kernel.elf --out $@ --force
$(BUILD)/update-legacy.tupd: $(BUILD)/kernel.elf $(BUILD)/update-legacy.key tools/update_pkg.py
	$(PYTHON) tools/update_pkg.py create-legacy-hmac \
	    --key-file $(BUILD)/update-legacy.key \
	    --version 2 --target /KERNEL.ELF \
	    --payload $(BUILD)/kernel.elf --out $@ --force

# Hostile ELF fixture: truncated hello.
$(BUILD)/compat/bad-elf: $(BUILD)/apps/hello | $(BUILD)
	head -c 100 $< > $@

# --- TushiFS disk images populated by the host mkimage tool ---
$(BUILD)/mkimage: tools/mkimage.c fs/tushifs.c fs/tushifs.h | $(BUILD)
	$(HOST_CC) -std=c11 $(WARN) -I fs -I drivers \
	    tools/mkimage.c fs/tushifs.c -o $@
$(BUILD)/disk.img: $(BUILD)/mkimage $(NATIVE_APPS) $(GUI_APPS) \
    $(M10_APPS) $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf \
    $(BUILD)/kernel.sig $(BUILD)/update.tupd $(BUILD)/update3.tupd \
    $(BUILD)/update-corrupt.tupd $(BUILD)/update-wrongkey.tupd \
    $(BUILD)/update-legacy.tupd \
    $(BUILD)/compat/linux-hello $(BUILD)/compat/win-hello.exe \
    $(BUILD)/compat/win-bad.exe $(BUILD)/compat/kernel32.dll \
    $(BUILD)/compat/linux-posix $(BUILD)/compat/linux-dynamic \
    $(BUILD)/compat/linux-m12 \
    $(BUILD)/compat/ld-tushi.so.1 \
    $(BUILD)/compat/libtushilinux.so.1 \
    $(BUILD)/compat/win-posix.exe $(BUILD)/compat/win-gui.exe \
    $(BUILD)/compat/user32.dll $(BUILD)/compat/testdll.dll \
    $(BUILD)/compat/bad-elf $(MUSL_APPS) \
    $(BUILD)/compat/ld-musl-x86_64.so.1 \
    $(BUILD)/compat/libc.so $(BUILD)/compat/libmusltest.so \
    $(BUILD)/compat/interp-loadmin.so.1 musl-verify \
    $(APPS_BINS) tests/linux-compat/apps/lua_selftest.lua \
    $(BUILD)/compat/busybox \
    tests/linux-compat/busybox/busybox-test.sh \
    $(BUILD)/compat/musl-tls \
    $(TOOLS_BINS) $(BUILD)/compat/tools-httpd \
    tests/linux-compat/tools/tools-test.sh \
    $(PYTHON_IMAGE_FILES) $(PYTHON_DIR)/selftest.py \
    $(PYTHON_DIR)/lib-dynload-keep python-verify \
    tests/linux-compat/tools/curl-https-test.sh \
    $(BUILD)/m17-tls/ca.crt \
    $(BUILD)/compat/git \
    tests/linux-compat/git/git-test.sh \
    $(BUILD)/compat/cairo-test $(BUILD)/compat/DejaVuSans.ttf \
    tests/linux-compat/cairo/fonts.conf \
    $(GLIBC_IMAGE_FILES) glibc-verify
	# 48 MiB: union tools track D (~2 MiB) + musl-tls M17
	# filled the 16 MiB default (37 blocks free, M4 FS WRITE /
	# M5 permtest home-write failed, M6 skipped). At 32 MiB
	# the pre-git union had 2083/8126 blocks free (~8.1 MiB);
	# adding git 2.47.1 (3,956,824 B, SWARM3 track B) +
	# curl-https test/CA left only 775/8126 free (~3.0 MiB,
	# mkimage 2026-12-26), too tight for self-test writes
	# (M4 pattern, tools/busybox/glibc2/python/git workdirs
	# persist on the same disk). 48 MiB restores headroom;
	# with cairo-test 2594744 B + DejaVuSans.ttf (SWARM3
	# track C on a00a587) mkimage leaves 4015/12190 blocks
	# free (~15.7 MiB); no test asserts the disk size.
	./$(BUILD)/mkimage --size 48M $@ \
	    $(BUILD)/apps/hello:/bin/hello \
	    $(BUILD)/apps/sh:/bin/sh \
	    $(BUILD)/apps/permtest:/bin/permtest \
	    $(BUILD)/compat/linux-hello:/bin/linux-hello \
	    $(BUILD)/compat/win-hello.exe:/bin/win-hello.exe \
	    $(BUILD)/compat/win-bad.exe:/bin/win-bad.exe \
	    $(BUILD)/compat/kernel32.dll:/lib/kernel32.dll \
	    $(BUILD)/compat/linux-posix:/bin/linux-posix \
	    $(BUILD)/compat/linux-dynamic:/bin/linux-dynamic \
    $(BUILD)/compat/linux-m12:/bin/linux-m12 \
	    $(BUILD)/compat/ld-tushi.so.1:/lib/ld-tushi.so.1 \
	    $(BUILD)/compat/libtushilinux.so.1:/lib/libtushilinux.so.1 \
	    $(BUILD)/compat/win-posix.exe:/bin/win-posix.exe \
	    $(BUILD)/compat/win-gui.exe:/bin/win-gui.exe \
	    $(BUILD)/compat/user32.dll:/lib/user32.dll \
	    $(BUILD)/compat/testdll.dll:/lib/testdll.dll \
	    $(BUILD)/compat/bad-elf:/bin/bad-elf \
    $(BUILD)/compat/musl-hello:/bin/musl-hello \
    $(BUILD)/compat/musl-fileio:/bin/musl-fileio \
    $(BUILD)/compat/musl-stress:/bin/musl-stress \
    $(BUILD)/compat/musl-time-signal:/bin/musl-time-signal \
    $(BUILD)/compat/musl-proc:/bin/musl-proc \
    $(BUILD)/compat/musl-pthread:/bin/musl-pthread \
    $(BUILD)/compat/musl-syscall:/bin/musl-syscall \
    $(BUILD)/compat/musl-review:/bin/musl-review \
    $(BUILD)/compat/musl-epoll:/bin/musl-epoll \
    $(BUILD)/compat/musl-unix:/bin/musl-unix \
    $(BUILD)/compat/musl-inet:/bin/musl-inet \
    $(BUILD)/compat/musl-net:/bin/musl-net \
    $(BUILD)/compat/musl-tls:/bin/musl-tls \
    $(BUILD)/compat/musl-userspace:/usr/bin/musl-userspace \
    $(BUILD)/compat/musl-wayland:/bin/musl-wayland \
    $(BUILD)/compat/musl-wayland-real:/bin/musl-wayland-real \
    $(BUILD)/compat/musl-jobctl:/bin/musl-jobctl \
    $(BUILD)/compat/musl-timestamps:/bin/musl-timestamps \
    $(BUILD)/compat/musl-dyn-loadmin:/bin/musl-dyn-loadmin \
    $(BUILD)/compat/interp-loadmin.so.1:/lib/interp-loadmin.so.1 \
    $(BUILD)/compat/musl-dyn-hello:/bin/musl-dyn-hello \
    $(BUILD)/compat/musl-dyn-lib:/bin/musl-dyn-lib \
    $(BUILD)/compat/musl-dlopen:/bin/musl-dlopen \
    $(BUILD)/compat/musl-dyn-tls:/bin/musl-dyn-tls \
    $(BUILD)/compat/musl-badinterp-foreign:/bin/musl-badinterp-foreign \
    $(BUILD)/compat/musl-badinterp-malformed:/bin/musl-badinterp-malformed \
    $(BUILD)/compat/musl-badinterp-nonexec:/bin/musl-badinterp-nonexec \
    $(BUILD)/compat/musl-badinterp-relative:/bin/musl-badinterp-relative \
    $(BUILD)/compat/musl-badinterp-etexec:/bin/musl-badinterp-etexec \
    $(BUILD)/compat/musl-badinterp-selfinterp:/bin/musl-badinterp-selfinterp \
    $(BUILD)/compat/musl-static-pie:/bin/musl-static-pie \
    $(BUILD)/compat/musl-hardening:/bin/musl-hardening \
    $(BUILD)/compat/ld-musl-x86_64.so.1:/lib/ld-musl-x86_64.so.1 \
    $(BUILD)/compat/libc.so:/lib/libc.so \
    $(BUILD)/compat/libmusltest.so:/lib/libmusltest.so \
    $(BUILD)/compat/lua:/bin/lua \
    $(BUILD)/compat/sqlite3:/bin/sqlite3 \
    $(BUILD)/compat/sqlite-test:/bin/sqlite-test \
    tests/linux-compat/apps/lua_selftest.lua:/usr/share/lua/selftest.lua \
    $(BUILD)/compat/busybox:/bin/busybox \
    tests/linux-compat/busybox/busybox-test.sh:/etc/busybox-test.sh \
    $(BUILD)/compat/tools/make:/bin/make \
    $(BUILD)/compat/tools/tar:/bin/tar \
    $(BUILD)/compat/tools/gzip:/bin/gzip \
    $(BUILD)/compat/tools/curl:/bin/curl \
    $(BUILD)/compat/tools/ca-certificates.crt:/etc/ssl/certs/ca-certificates.crt \
    $(BUILD)/m17-tls/ca.crt:/etc/ssl/certs/tushi-test-ca.crt \
    $(BUILD)/compat/tools-httpd:/bin/tools-httpd \
    tests/linux-compat/tools/tools-test.sh:/etc/tools-test.sh \
    $(BUILD)/compat/python3:/bin/python3 \
    $(BUILD)/compat/python312.zip:/usr/lib/python312.zip \
    $(BUILD)/compat/python-os-landmark.py:/usr/lib/python3.12/os.py \
    $(PYTHON_DIR)/lib-dynload-keep:/usr/lib/python3.12/lib-dynload/.keep \
    $(PYTHON_DIR)/selftest.py:/usr/share/python/selftest.py \
    tests/linux-compat/tools/curl-https-test.sh:/etc/curl-https-test.sh \
    $(BUILD)/compat/git:/bin/git \
    tests/linux-compat/git/git-test.sh:/etc/git-test.sh \
    $(BUILD)/compat/cairo-test:/bin/cairo-test \
    $(BUILD)/compat/DejaVuSans.ttf:/usr/share/fonts/DejaVuSans.ttf \
    tests/linux-compat/cairo/fonts.conf:/etc/fonts/fonts.conf \
    $(BUILD)/compat/glibc-hello:/bin/glibc-hello \
    $(BUILD)/compat/glibc-fileio:/bin/glibc-fileio \
    $(BUILD)/compat/glibc-pthread:/bin/glibc-pthread \
    $(BUILD)/compat/glibc-dlopen:/bin/glibc-dlopen \
    $(BUILD)/compat/glibc-syscall:/bin/glibc-syscall \
    $(BUILD)/compat/glibc-pthread2:/bin/glibc-pthread2 \
    $(BUILD)/compat/sed-sys:/bin/sed-sys \
    $(BUILD)/compat/grep-sys:/bin/grep-sys \
    $(BUILD)/compat/ls-sys:/bin/ls-sys \
    $(BUILD)/compat/cat-sys:/bin/cat-sys \
    $(BUILD)/compat/cp-sys:/bin/cp-sys \
    $(BUILD)/compat/mkdir-sys:/bin/mkdir-sys \
    $(BUILD)/compat/rm-sys:/bin/rm-sys \
    $(BUILD)/compat/head-sys:/bin/head-sys \
    $(BUILD)/compat/wc-sys:/bin/wc-sys \
    $(BUILD)/compat/mawk-sys:/bin/mawk-sys \
    $(BUILD)/compat/glibc/ld-linux-x86-64.so.2:/lib64/ld-linux-x86-64.so.2 \
    $(BUILD)/compat/glibc/libc.so.6:/lib/x86_64-linux-gnu/libc.so.6 \
    $(BUILD)/compat/glibc/libpcre2-8.so.0:/lib/x86_64-linux-gnu/libpcre2-8.so.0 \
    $(BUILD)/compat/glibc/libacl.so.1:/lib/x86_64-linux-gnu/libacl.so.1 \
    $(BUILD)/compat/glibc/libselinux.so.1:/lib/x86_64-linux-gnu/libselinux.so.1 \
    $(BUILD)/compat/glibc/libattr.so.1:/lib/x86_64-linux-gnu/libattr.so.1 \
    $(BUILD)/compat/glibc/libm.so.6:/lib/x86_64-linux-gnu/libm.so.6 \
    $(BUILD)/compat/glibc/libnss_files.so.2:/lib/x86_64-linux-gnu/libnss_files.so.2 \
    $(BUILD)/compat/glibc/libgcc_s.so.1:/lib/x86_64-linux-gnu/libgcc_s.so.1 \
    $(BUILD)/compat/glibc/libglibctest.so:/lib/x86_64-linux-gnu/libglibctest.so \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_ADDRESS:/usr/lib/locale/C.utf8/LC_ADDRESS \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_COLLATE:/usr/lib/locale/C.utf8/LC_COLLATE \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_CTYPE:/usr/lib/locale/C.utf8/LC_CTYPE \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_IDENTIFICATION:/usr/lib/locale/C.utf8/LC_IDENTIFICATION \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_MEASUREMENT:/usr/lib/locale/C.utf8/LC_MEASUREMENT \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_MONETARY:/usr/lib/locale/C.utf8/LC_MONETARY \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_NAME:/usr/lib/locale/C.utf8/LC_NAME \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_NUMERIC:/usr/lib/locale/C.utf8/LC_NUMERIC \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_PAPER:/usr/lib/locale/C.utf8/LC_PAPER \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_TELEPHONE:/usr/lib/locale/C.utf8/LC_TELEPHONE \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_TIME:/usr/lib/locale/C.utf8/LC_TIME \
    $(BUILD)/compat/glibc/locale/C.utf8/LC_MESSAGES/SYS_LC_MESSAGES:/usr/lib/locale/C.utf8/LC_MESSAGES/SYS_LC_MESSAGES \
    $(BUILD)/apps/desktop:/bin/desktop \
    $(BUILD)/apps/welcome:/bin/welcome \
    $(BUILD)/apps/demo:/bin/demo \
    $(BUILD)/apps/explorer:/bin/explorer \
    $(BUILD)/apps/terminal:/bin/terminal \
    $(BUILD)/apps/text:/bin/text \
    $(BUILD)/apps/calculator:/bin/calculator \
    $(BUILD)/apps/taskmgr:/bin/taskmgr \
    $(BUILD)/apps/settings:/bin/settings \
    $(BUILD)/apps/crashclient:/bin/crashclient \
    $(BUILD)/apps/netinfo:/bin/netinfo \
    $(BUILD)/apps/serviced:/bin/serviced \
    $(BUILD)/apps/installer:/bin/installer \
    $(BUILD)/apps/updater:/bin/updater \
    $(BUILD)/BOOTX64.EFI:/install/BOOTX64.EFI \
    $(BUILD)/kernel.elf:/install/KERNEL.ELF \
    $(BUILD)/kernel.sig:/install/KERNEL.SIG \
    $(BUILD)/update.tupd:/update/pkg.tupd \
    $(BUILD)/update3.tupd:/update/pkg3.tupd \
    $(BUILD)/update-corrupt.tupd:/update/corrupt.tupd \
    $(BUILD)/update-wrongkey.tupd:/update/wrongkey.tupd \
    $(BUILD)/update-legacy.tupd:/update/legacy.tupd
$(BUILD)/disk-m5.img: $(BUILD)/mkimage $(NATIVE_APPS) \
    $(BUILD)/compat/win-bad.exe $(BUILD)/compat/bad-elf
	./$(BUILD)/mkimage $@ \
	    $(BUILD)/apps/hello:/bin/hello \
	    $(BUILD)/apps/sh:/bin/sh \
	    $(BUILD)/apps/permtest:/bin/permtest \
	    $(BUILD)/compat/win-bad.exe:/bin/win-bad.exe \
	    $(BUILD)/compat/bad-elf:/bin/bad-elf

# Live/test ESP: carries the \SELFTEST gate (kernel self-tests).
# The installer builds installed ESPs without it (M11 F4).
$(ESP): $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf $(BUILD)/kernel.sig scripts/make-esp.sh
	./scripts/make-esp.sh --selftest $@ $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf $(BUILD)/kernel.sig

run: $(ESP)
	./scripts/run-qemu.sh $(ESP)

test: test-host test-boot

test-host: | $(BUILD)
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Iboot -Ikernel -Iarch/x86_64 -Imm -Idrivers \
	    tests/host/test_main.c mm/pmm.c mm/vmm.c mm/heap.c \
	    arch/x86_64/gdt.c arch/x86_64/idt.c \
	    -o $(BUILD)/host-tests
	./$(BUILD)/host-tests
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Iarch/x86_64 -Idrivers \
	    tests/host/test_pci.c drivers/pci.c drivers/virtio_blk.c \
	    -o $(BUILD)/host-tests-pci
	./$(BUILD)/host-tests-pci
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Idrivers -Ifs \
	    tests/host/test_tushifs.c fs/tushifs.c \
	    -o $(BUILD)/host-tests-tushifs
	./$(BUILD)/host-tests-tushifs
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Iexec tests/host/test_elf64.c exec/elf64.c \
	    -o $(BUILD)/host-tests-elf64
	./$(BUILD)/host-tests-elf64
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Iexec tests/host/test_pe32.c exec/pe32.c \
	    -o $(BUILD)/host-tests-pe32
	./$(BUILD)/host-tests-pe32
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Isdk/include -Idrivers \
	    tests/host/test_gfx.c sdk/gfx.c \
	    -o $(BUILD)/host-tests-gfx
	./$(BUILD)/host-tests-gfx
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -DACPI_HOST_TEST -Ikernel \
	    tests/host/test_acpi.c kernel/acpi.c \
	    -o $(BUILD)/host-tests-acpi
	./$(BUILD)/host-tests-acpi
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Idrivers \
	    tests/host/test_net.c \
	    -o $(BUILD)/host-tests-net
	./$(BUILD)/host-tests-net
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Idrivers -Ifs -Icrypto \
	    tests/host/test_fat32.c fs/fat32.c kernel/sha256.c \
	    crypto/sha512.c crypto/ed25519.c \
	    -o $(BUILD)/host-tests-fat32
	./$(BUILD)/host-tests-fat32
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Idrivers -Ifs \
	    tests/host/test_gpt.c fs/gpt.c \
	    -o $(BUILD)/host-tests-gpt
	./$(BUILD)/host-tests-gpt
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Iarch/x86_64 -Imm -Idrivers \
	    tests/host/test_ahci.c drivers/ahci.c \
	    -o $(BUILD)/host-tests-ahci
	./$(BUILD)/host-tests-ahci
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Iarch/x86_64 -Imm -Idrivers \
	    tests/host/test_nvme.c drivers/nvme.c \
	    -o $(BUILD)/host-tests-nvme
	./$(BUILD)/host-tests-nvme
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Iarch/x86_64 -Imm -Idrivers \
	    tests/host/test_uhci.c \
	    -o $(BUILD)/host-tests-uhci
	./$(BUILD)/host-tests-uhci
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Iarch/x86_64 -Imm -Idrivers \
	    tests/host/test_ac97.c \
	    -o $(BUILD)/host-tests-ac97
	./$(BUILD)/host-tests-ac97
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Ikernel -Icrypto \
	    tests/host/test_security.c crypto/sha512.c crypto/ed25519.c \
	    kernel/sha256.c \
	    -o $(BUILD)/host-tests-security
	./$(BUILD)/host-tests-security
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Iexec -Ifs -Idrivers -Ikernel -Icompositor \
	    tests/host/test_fuzz.c exec/elf64.c exec/pe32.c fs/tushifs.c \
	    compositor/wayland_server.c \
	    -o $(BUILD)/host-tests-fuzz
	./$(BUILD)/host-tests-fuzz
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Icompositor \
	    tests/host/test_wayland.c compositor/wayland_server.c \
	    -o $(BUILD)/host-tests-wayland
	./$(BUILD)/host-tests-wayland
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    -Ikernel \
	    tests/host/test_random.c kernel/sha256.c \
	    -o $(BUILD)/host-tests-random
	./$(BUILD)/host-tests-random

test-boot: $(ESP) $(FAULT_ELFS) $(BUILD)/disk.img $(BUILD)/disk-m5.img $(BUILD)/tushi-gpt.img
	$(PYTHON) tests/boot_test.py

# --- M10 GPT boot image + local release candidate ---
$(BUILD)/tushi-gpt.img: $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf \
    $(BUILD)/kernel.sig scripts/make-gpt.py
	$(PYTHON) scripts/make-gpt.py $@ --esp-size-mib 64 \
	    --efi $(BUILD)/BOOTX64.EFI --kernel $(BUILD)/kernel.elf \
	    --kernel-sig $(BUILD)/kernel.sig --force

.PHONY: release
release: $(BUILD)/tushi-gpt.img $(ESP) $(BUILD)/disk.img
	mkdir -p $(BUILD)/release
	cp $(BUILD)/tushi-gpt.img $(BUILD)/release/tushi-os-next-0.1.0-rc1-gpt.img
	cp $(ESP) $(BUILD)/release/tushi-os-next-0.1.0-rc1-esp.img
	cp $(BUILD)/disk.img $(BUILD)/release/tushi-os-next-0.1.0-rc1-system.img
	cp docs/RELEASE-NOTES-0.1.0-rc1.md $(BUILD)/release/
	cp docs/THIRD-PARTY.md $(BUILD)/release/
	cp LICENSE $(BUILD)/release/
	cd $(BUILD)/release && sha256sum *.img *.md > SHA256SUMS && cat SHA256SUMS

clean:
	rm -rf $(BUILD)
