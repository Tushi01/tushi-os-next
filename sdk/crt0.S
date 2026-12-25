/* Native program entry (M5).
 *
 * The kernel loader builds a SysV-style initial stack:
 *   [rsp]            argc
 *   [rsp+8]          argv[0..argc-1], NULL
 *   then             envp[0..], NULL
 *   then             auxv (type,value) pairs, AT_NULL terminated
 * rsp is 16-byte aligned at entry. _start extracts argc/argv/envp,
 * publishes environ and tushi_auxv, re-aligns the stack for the
 * SysV call into main(argc, argv, envp) and exits with its return
 * value. There is no return address: main must not be returned to
 * from _start, only through exit().
 */
    .text
    .globl _start
    .type _start, @function
_start:
    xorl %ebp, %ebp             /* mark outermost frame */
    movq (%rsp), %rdi           /* argc */
    leaq 8(%rsp), %rsi          /* argv */
    leaq 16(%rsp,%rdi,8), %rdx  /* envp = &argv[argc + 1] */
    movq %rdx, environ(%rip)
    /* Scan envp for its NULL terminator; auxv follows it. */
    movq %rdx, %rax
1:
    cmpq $0, (%rax)
    je 2f
    addq $8, %rax
    jmp 1b
2:
    addq $8, %rax
    movq %rax, tushi_auxv(%rip)
    andq $-16, %rsp             /* SysV: rsp % 16 == 0 before call */
    call main
    movl %eax, %edi             /* exit(main's return value) */
    call exit
    ud2                         /* exit is noreturn; trap if not */
    .size _start, . - _start

    .bss
    .globl environ
    .type environ, @object
    .align 8
environ:
    .quad 0
    .size environ, 8

    .globl tushi_auxv
    .type tushi_auxv, @object
    .align 8
tushi_auxv:
    .quad 0
    .size tushi_auxv, 8

/* Native-binary marker: ELF note, name "Tushi", type 1,
 * desc = ABI version (uint32). The kernel loader checks this
 * PT_NOTE to tell native binaries from Linux/Windows ones.
 * Namesz includes the NUL and is padded to a 4-byte boundary. */
    .section .note.tushi,"a",@note
    .align 4
    .long 6                     /* namesz: "Tushi\0" */
    .long 4                     /* descsz */
    .long 1                     /* type: ABI version */
    .ascii "Tushi\0"
    .byte 0, 0                  /* pad name to 4-byte alignment */
    .long 1                     /* desc: TUSHI_ABI_VERSION */

    .section .note.GNU-stack,"",@progbits
