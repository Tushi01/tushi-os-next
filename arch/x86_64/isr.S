/* Interrupt entry stubs for vectors 0-47 (exceptions + PIC IRQs).
 *
 * Each stub normalises the stack to [int_no][err_code] above the CPU
 * iretq frame: vectors where the CPU pushes an error code
 * (8, 10-14, 17, 21, 29, 30) only push int_no, the rest push a dummy
 * error code of 0 first. The common stub then saves every general
 * register, forming the regs_t frame described in idt.h (r15 at the
 * lowest address), and calls isr_dispatch(regs_t *).
 *
 * All gates are interrupt gates, so IF is already clear on entry and
 * iretq restores the interrupted rflags. */

    .section .text
    .code64

/* Vector with a CPU-pushed error code. */
    .macro ISR_ERR n
    .globl isr\n
    .type isr\n, @function
isr\n:
    pushq $\n
    jmp isr_common
    .size isr\n, . - isr\n
    .endm

/* Vector without an error code: push a dummy 0 to keep the frame
 * layout identical. */
    .macro ISR_NOERR n
    .globl isr\n
    .type isr\n, @function
isr\n:
    pushq $0
    pushq $\n
    jmp isr_common
    .size isr\n, . - isr\n
    .endm

    ISR_NOERR 0     /* #DE divide error */
    ISR_NOERR 1     /* #DB debug */
    ISR_NOERR 2     /* NMI */
    ISR_NOERR 3     /* #BP breakpoint */
    ISR_NOERR 4     /* #OF overflow */
    ISR_NOERR 5     /* #BR bound range */
    ISR_NOERR 6     /* #UD invalid opcode */
    ISR_NOERR 7     /* #NM device not available */
    ISR_ERR   8     /* #DF double fault (IST1) */
    ISR_NOERR 9     /* coprocessor segment overrun (legacy) */
    ISR_ERR   10    /* #TS invalid TSS */
    ISR_ERR   11    /* #NP segment not present */
    ISR_ERR   12    /* #SS stack fault */
    ISR_ERR   13    /* #GP general protection */
    ISR_ERR   14    /* #PF page fault */
    ISR_NOERR 15    /* reserved */
    ISR_NOERR 16    /* #MF x87 floating point */
    ISR_ERR   17    /* #AC alignment check */
    ISR_NOERR 18    /* #MC machine check */
    ISR_NOERR 19    /* #XM SIMD floating point */
    ISR_NOERR 20    /* #VE virtualization */
    ISR_ERR   21    /* #CP control protection */
    ISR_NOERR 22    /* reserved */
    ISR_NOERR 23    /* reserved */
    ISR_NOERR 24    /* reserved */
    ISR_NOERR 25    /* reserved */
    ISR_NOERR 26    /* reserved */
    ISR_NOERR 27    /* reserved */
    ISR_NOERR 28    /* #HV hypervisor injection */
    ISR_ERR   29    /* #VC VMM communication */
    ISR_ERR   30    /* #SX security exception */
    ISR_NOERR 31    /* reserved */

    /* PIC IRQ0-15, remapped to vectors 32-47. */
    ISR_NOERR 32
    ISR_NOERR 33
    ISR_NOERR 34
    ISR_NOERR 35
    ISR_NOERR 36
    ISR_NOERR 37
    ISR_NOERR 38
    ISR_NOERR 39
    ISR_NOERR 40
    ISR_NOERR 41
    ISR_NOERR 42
    ISR_NOERR 43
    ISR_NOERR 44
    ISR_NOERR 45
    ISR_NOERR 46
    ISR_NOERR 47

    /* Local APIC vectors: 48-63 reserved (present gates, ignored),
     * 64 timer, 65 IPI ping, 66 TLB shootdown, 255 spurious. */
    ISR_NOERR 48
    ISR_NOERR 49
    ISR_NOERR 50
    ISR_NOERR 51
    ISR_NOERR 52
    ISR_NOERR 53
    ISR_NOERR 54
    ISR_NOERR 55
    ISR_NOERR 56
    ISR_NOERR 57
    ISR_NOERR 58
    ISR_NOERR 59
    ISR_NOERR 60
    ISR_NOERR 61
    ISR_NOERR 62
    ISR_NOERR 63
    ISR_NOERR 64
    ISR_NOERR 65
    ISR_NOERR 66
    ISR_NOERR 255

    .type isr_common, @function
isr_common:
    /* Save registers in reverse regs_t order so r15 ends up at the
     * lowest address (offset 0 of the frame). */
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    cld                     /* SysV: DF must be clear for C code */
    movq %rsp, %rdi         /* regs_t *frame */

    /* Realign the stack to 16 bytes regardless of how the CPU/IST
     * left it: save the frame pointer in rbp, align, call, restore.
     * After `call` pushes the return address the callee sees the
     * standard rsp % 16 == 8. */
    pushq %rbp
    movq %rsp, %rbp
    andq $-16, %rsp
    call isr_dispatch
    movq %rbp, %rsp
    popq %rbp

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax

    addq $16, %rsp          /* drop int_no + err_code */
    iretq
    .size isr_common, . - isr_common

    .section .note.GNU-stack, "", @progbits
