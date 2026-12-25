/* Context switch, ring-3 entry and SYSCALL entry (M3). */

    .section .text
    .code64

/* void context_switch(uint64_t *old_rsp, uint64_t new_rsp)
 * Saves callee-saved registers + RFLAGS on the old stack, switches
 * stacks, restores the new task's. The return address on each stack
 * is wherever that task last called schedule()/context_switch()
 * (or task_trampoline for a fresh task). */
    .globl context_switch
    .type context_switch, @function
context_switch:
    pushfq
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    popfq
    ret
    .size context_switch, . - context_switch

/* Fresh-task entry: stack top is 16-byte aligned here, so the call
 * below gives task_trampoline_c the standard entry alignment. */
    .globl task_trampoline
    .type task_trampoline, @function
task_trampoline:
    xorq %rbp, %rbp
    call task_trampoline_c
    ud2 /* trampoline_c exits via task_exit, never returns */
    .size task_trampoline, . - task_trampoline

/* _Noreturn void enter_user(uint64_t rip, uint64_t rsp,
 *                           uint64_t arg, uint64_t arg2)
 * iretq to ring 3: CS = user code | 3, SS = user data | 3,
 * RFLAGS = IF + reserved. Entry registers: RDI = RCX = arg,
 * RSI = RDX = arg2 (native/Linux read RDI/RSI, Windows reads
 * RCX/RDX = image base / PEB), everything else zeroed so no
 * kernel state leaks into user mode. FS/GS selectors are left
 * alone: their bases were programmed per-task by the scheduler
 * (Linux TLS / Windows TEB) and loading a selector would zero
 * the base. */
    .globl enter_user
    .type enter_user, @function
enter_user:
    movq %rdx, %r8         /* arg */
    movq %rcx, %r9         /* arg2 */
    pushq $0x1b            /* SS: GDT_USER_DS | RPL3 */
    pushq %rsi             /* user rsp */
    pushq $0x202           /* RFLAGS: IF=1 */
    pushq $0x23            /* CS: GDT_USER_CS | RPL3 */
    pushq %rdi             /* rip */
    xorq %rax, %rax
    xorq %rbx, %rbx
    xorq %rbp, %rbp
    xorq %r10, %r10
    xorq %r11, %r11
    xorq %r12, %r12
    xorq %r13, %r13
    xorq %r14, %r14
    xorq %r15, %r15
    movw $0x1b, %ax
    movw %ax, %ds
    movw %ax, %es
    xorq %rax, %rax
    movq %r8, %rdi
    movq %r8, %rcx
    movq %r9, %rsi
    movq %r9, %rdx
    xorq %r8, %r8
    xorq %r9, %r9
    iretq
    .size enter_user, . - enter_user

/* SYSCALL entry. CPU state: rcx = user RIP, r11 = user RFLAGS,
 * rax = number, rdi/rsi/rdx/r10/r8/r9 = args, IF masked by SFMASK,
 * still on the USER stack.
 *
 * No swapgs: on a single CPU the per-CPU block is reached by
 * RIP-relative addressing from kernel text, which user mode cannot
 * touch. This avoids GS-base state leaking across context switches
 * that happen inside a syscall (sleep/exit/IPC), where a swapgs
 * pairing would break. GS stays 0 in both modes; per-CPU GS blocks
 * arrive with SMP. The user rsp is saved in the stack frame itself,
 * so blocking syscalls resume onto the right user stack.
 *   g_percpu+0  kernel stack top for the current task
 *   g_percpu+8  scratch: user rsp during entry only (IF masked) */
    .globl syscall_entry
    .type syscall_entry, @function
syscall_entry:
    movq %rsp, g_percpu+8(%rip)
    movq g_percpu(%rip), %rsp
    pushq g_percpu+8(%rip)  /* user rsp, popped last into rsp */
    pushq %rcx
    pushq %r11
    pushq %rax
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %r10
    pushq %r8
    pushq %r9
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    cld
    sti                     /* dispatch with interrupts on: long
                             * writes must not mask the timer */
    movq %rsp, %rdi        /* frame pointer */
    pushq %rbp
    movq %rsp, %rbp
    andq $-16, %rsp
    call syscall_dispatch
    cli                     /* no IRQ on the user stack at sysret */
    movq %rbp, %rsp
    popq %rbp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    popq %r9
    popq %r8
    popq %r10
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rax              /* return value, written by dispatcher */
    popq %r11
    popq %rcx
    popq %rsp              /* back to the user stack */
    sysretq
    .size syscall_entry, . - syscall_entry


/* _Noreturn void enter_user_frame(const user_frame_t *f)
 * Resume ring 3 with a full saved context (fork/clone/thread):
 * struct offsets must match user_frame_t in kernel/process.h:
 * rax0 rbx8 rcx16 rdx24 rsi32 rdi40 rbp48 r8..r15 56..112,
 * rip120 rflags128 rsp136. Uses SYSRET: rcx=rip, r11=rflags. */
    .globl enter_user_frame
    .type enter_user_frame, @function
enter_user_frame:
    movq %rdi, %rax
    movq 136(%rax), %rsp
    movq 120(%rax), %rcx
    movq 128(%rax), %r11
    movq 8(%rax), %rbx
    movq 24(%rax), %rdx
    movq 32(%rax), %rsi
    movq 40(%rax), %rdi
    movq 48(%rax), %rbp
    movq 56(%rax), %r8
    movq 64(%rax), %r9
    movq 72(%rax), %r10
    movq 88(%rax), %r12
    movq 96(%rax), %r13
    movq 104(%rax), %r14
    movq 112(%rax), %r15
    movq 0(%rax), %rax
    sysretq
    .size enter_user_frame, . - enter_user_frame
    .section .note.GNU-stack, "", @progbits
