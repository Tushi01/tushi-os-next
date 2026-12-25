# Tushi OS NEXT — build system (Milestone 0/1).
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
               -fshort-wchar -mno-red-zone $(WARN) $(COMMON_INC) -O2
# Kernel: freestanding ELF64, no red zone, no SSE (kernel must not rely on it).
KERN_CFLAGS := -target x86_64-unknown-elf -ffreestanding -fno-builtin -fno-stack-protector \
               -fno-pic -mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
               $(WARN) $(COMMON_INC) -Ikernel -O2

.PHONY: all run test test-host test-boot clean
all: $(ESP)

$(BUILD):
	mkdir -p $(BUILD)/esp/EFI/BOOT

$(BUILD)/boot.o: boot/boot.c boot/uefi.h boot/elf.h common/include/tushi/boot_info.h | $(BUILD)
	$(CLANG) $(BOOT_CFLAGS) -c $< -o $@

$(BUILD)/BOOTX64.EFI: $(BUILD)/boot.o
	$(LLDLINK) /subsystem:efi_application /entry:efi_main /out:$@ $<

$(BUILD)/entry.o: kernel/entry.S | $(BUILD)
	$(CLANG) -target x86_64-unknown-elf -c $< -o $@

$(BUILD)/main.o: kernel/main.c kernel/fb.h kernel/font5x7.h kernel/memmap.h \
                 common/include/tushi/boot_info.h | $(BUILD)
	$(CLANG) $(KERN_CFLAGS) -c $< -o $@

$(BUILD)/kernel.elf: $(BUILD)/entry.o $(BUILD)/main.o kernel/kernel.ld
	$(LLD) -T kernel/kernel.ld -o $@ $(BUILD)/entry.o $(BUILD)/main.o

$(ESP): $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf scripts/make-esp.sh
	./scripts/make-esp.sh $@ $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf

run: $(ESP)
	./scripts/run-qemu.sh $(ESP)

test: test-host test-boot

test-host: | $(BUILD)
	$(HOST_CC) -std=c11 $(WARN) -fsanitize=address,undefined \
	    $(COMMON_INC) -Iboot -Ikernel \
	    tests/host/test_main.c -o $(BUILD)/host-tests
	./$(BUILD)/host-tests

test-boot: $(ESP)
	$(PYTHON) tests/boot_test.py

clean:
	rm -rf $(BUILD)
