/* Kernel entry point (M2).
 *
 * The bootloader jumps here at the entry's PHYSICAL address (kernel is
 * linked higher-half, ADR-006) with RDI = tushi_boot_info* (physical)
 * and interrupts masked. Before calling C we install a temporary
 * trampoline mapping in the firmware page tables: the kernel's
 * higher-half VA range (8 MiB) mapped RWX onto its physical load
 * address. That makes absolute higher-half pointers (globals, string
 * tables, function pointers) valid during early boot while we still
 * execute at the physical alias. The mapping is replaced wholesale
 * when kernel_main loads the kernel's own page tables (W^X); it is
 * never present in the final tables.
 */
    .section .text.entry, "ax"
    .globl _start
    .type _start, @function
_start:
    cli
    cld
    /* Firmware maps its page tables read-only and CR0.WP is set;
     * clear WP for the trampoline install. The kernel re-enables WP
     * before loading its own tables (cpu_enable_protections). */
    mov %cr0, %rax
    and $-65537, %rax /* clear WP (bit 16) */
    mov %rax, %cr0
    /* Kernel loads at 1 MiB (not 2 MiB aligned), so the trampoline
     * uses 4 KiB PTs: early_pt[i] = (0x100000 + i*4096) | P|W for
     * i in 0..2047 (8 MiB window, four PT pages, PD entries 0-3;
     * raised from 4 MiB at M14 integration: IPC+M14 image >4 MiB). */
    lea early_pt(%rip), %rax
    mov $0x100003, %rcx
    mov $2048, %rdx
1:  mov %rcx, (%rax)
    add $4096, %rcx
    add $8, %rax
    dec %rdx
    jnz 1b
    lea early_pt(%rip), %rax
    or $0x3, %rax
    lea early_pd(%rip), %rcx
    mov %rax, (%rcx)
    add $4096, %rax
    mov %rax, 8(%rcx)
    add $4096, %rax
    mov %rax, 16(%rcx)
    add $4096, %rax
    mov %rax, 24(%rcx)
    mov %rcx, %rax
    /* early_pdpt[510] = phys(early_pd) | P|W  (VA 0xFFFFFFFF80000000) */
    lea early_pdpt(%rip), %rcx
    or $0x3, %rax
    mov %rax, 510*8(%rcx)
    /* PML4[511] = phys(early_pdpt) | P|W; no runtime services are
     * called after ExitBootServices, so replacing this entry is safe. */
    mov %cr3, %rax
    and $-4096, %rax
    or $0x3, %rcx
    mov %rcx, 511*8(%rax)
    mov %cr3, %rax
    mov %rax, %cr3 /* flush TLB */
    lea boot_stack_top(%rip), %rsp
    and $-16, %rsp
    xor %rbp, %rbp
    call kernel_main
    /* kernel_main must not return; if it does, halt cleanly. */
    cli
1:  hlt
    jmp 1b
    .size _start, . - _start

    .section .bss
    .align 4096
early_pdpt:
    .skip 4096
early_pd:
    .skip 4096
early_pt:
    .skip 16384
    .align 16
boot_stack:
    .skip 16384
boot_stack_top:
    .section .note.GNU-stack, "", @progbits
