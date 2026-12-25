# Tushi OS NEXT — build system (Milestone 4).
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
# Kernel: freestanding ELF64, higher-half (mcmodel=kernel), no red zone,
# no SSE (kernel must not rely on it).
KERN_INC := $(COMMON_INC) -Ikernel -Iarch/x86_64 -Imm -Idrivers -Ifs -Iuser -I$(BUILD)/generated
KERN_CFLAGS := -target x86_64-unknown-elf -ffreestanding -fno-builtin -fno-stack-protector \
               -fno-pic -mcmodel=kernel -mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
               $(WARN) $(KERN_INC) -O2

KERN_SRCS := kernel/main.c kernel/log.c kernel/sched.c \
             kernel/process.c kernel/syscall.c kernel/m3_test.c \
             kernel/m4_test.c \
             drivers/serial.c drivers/pci.c drivers/virtio_blk.c \
             fs/vfs.c fs/tushifs.c \
             arch/x86_64/gdt.c arch/x86_64/idt.c arch/x86_64/pic.c \
             arch/x86_64/pit.c mm/pmm.c mm/vmm.c mm/heap.c
KERN_ASM  := kernel/entry.S arch/x86_64/isr.S arch/x86_64/switch.S
KERN_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(KERN_SRCS)) \
             $(patsubst %.S,$(BUILD)/%.o,$(KERN_ASM))
KERN_HDRS := $(wildcard kernel/*.h arch/x86_64/*.h mm/*.h drivers/*.h \
                        fs/*.h user/*.h common/include/tushi/*.h)

# Induced-fault kernel variants for the boot test (FAULT_MODE in main.c).
FAULTS := pf-unmapped pf-ro pf-nx div0 pf-guard pf-identity
FAULT_ELFS := $(foreach f,$(FAULTS),$(BUILD)/kernel-fault-$(f).elf)

.PHONY: all run test test-host test-boot clean
all: $(ESP)

$(BUILD):
	mkdir -p $(BUILD)/esp/EFI/BOOT

$(BUILD)/boot.o: boot/boot.c boot/uefi.h boot/elf.h common/include/tushi/boot_info.h | $(BUILD)
	$(CLANG) $(BOOT_CFLAGS) -c $< -o $@

$(BUILD)/BOOTX64.EFI: $(BUILD)/boot.o
	$(LLDLINK) /subsystem:efi_application /entry:efi_main /out:$@ $<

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

$(ESP): $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf scripts/make-esp.sh
	./scripts/make-esp.sh $@ $(BUILD)/BOOTX64.EFI $(BUILD)/kernel.elf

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

test-boot: $(ESP) $(FAULT_ELFS)
	$(PYTHON) tests/boot_test.py

clean:
	rm -rf $(BUILD)
