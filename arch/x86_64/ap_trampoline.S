/* AP trampoline (M11 fase 4): real mode -> protected -> long mode.
 *
 * Copied by the BSP to physical 0x8000 (one page, PMM-reserved low
 * memory) and identity-mapped RX in the kernel page tables for the
 * duration of bring-up only; unmapped + TLB-shootdown afterwards.
 * SIPI vector is therefore 0x08. The BSP patches the mailbox at
 * page offset 0xF00 and the GDTR base at 0xF20 before each SIPI:
 *   0xF00 u64 cr3 (kernel PML4 physical)
 *   0xF08 u64 entry (higher-half ap_entry)
 *   0xF10 u64 stack top (per-CPU kernel stack, higher-half VA)
 *   0xF18 u32 cpu index
 *   0xF20 GDTR (u16 limit, u32 base = 0x8000 + gdt offset)
 * No stack is used until the per-CPU stack is loaded in long mode
 * (far jumps and MSR access push nothing), so the RX identity page
 * never needs to be writable. Interrupts stay off until ap_entry
 * has loaded the real IDT/GDT and enabled the local APIC. */

    .section .text
    .globl ap_tramp_start
    .globl ap_tramp_end
    .globl ap_tramp_gdt
    .type ap_tramp_start, @function
    .code16
ap_tramp_start:
    cli
    cld
    movw $0x800, %ax        /* DS/ES/SS base = 0x8000 */
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0xFF0, %sp
    lgdt 0xF20              /* DS-relative GDTR in the mailbox */
    movl %cr0, %eax
    orl $1, %eax            /* PE */
    movl %eax, %cr0
    ljmp $0x08, $(0x8000 + (ap32 - ap_tramp_start))

    .code32
ap32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl $0x8FF0, %esp      /* unused until long mode, known value */
    movl %cr4, %eax
    orl $0x6A0, %eax        /* PAE|PGE|OSFXSR|OSXMMEXCPT */
    movl %eax, %cr4
    movl 0x8F00, %eax       /* mailbox cr3 (identity address) */
    movl %eax, %cr3
    movl $0xC0000080, %ecx  /* EFER */
    rdmsr
    orl $0x901, %eax        /* SCE|LME|NXE */
    wrmsr
    movl %cr0, %eax
    orl $0x80010002, %eax   /* PG|WP|MP (PE already set) */
    andl $~4, %eax          /* EM=0 */
    movl %eax, %cr0
    ljmp $0x18, $(0x8000 + (ap64 - ap_tramp_start))

    .code64
ap64:
    movw $0x20, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorw %ax, %ax
    movw %ax, %fs
    movw %ax, %gs
    movq 0x8F10, %rsp       /* per-CPU kernel stack */
    xorq %rbp, %rbp
    movl 0x8F18, %edi       /* cpu index */
    movq 0x8F08, %rax       /* ap_entry */
    call *%rax
1:  cli
    hlt
    jmp 1b

    .align 16
/* Accessed bit (access byte bit 0) pre-set in every descriptor:
 * the identity page is RX and the CPU would otherwise fault
 * trying to set it on segment load (found via QEMU -d int). */
ap_tramp_gdt:
    .quad 0x0000000000000000 /* null */
    .quad 0x00CF9B000000FFFF /* 0x08: 32-bit code, flat */
    .quad 0x00CF93000000FFFF /* 0x10: 32-bit data, flat */
    .quad 0x00AF9B000000FFFF /* 0x18: 64-bit code */
    .quad 0x00AF93000000FFFF /* 0x20: 64-bit data */
ap_tramp_end:
    .size ap_tramp_start, . - ap_tramp_start

    .section .note.GNU-stack, "", @progbits
