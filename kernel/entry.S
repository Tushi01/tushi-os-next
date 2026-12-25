/* Kernel entry point. The bootloader hands over with a valid stack and
 * RDI = tushi_boot_info* (System V AMD64). Interrupts are left as UEFI
 * left them; we mask them until the IDT exists (Milestone 2). */
    .section .text.entry, "ax"
    .globl _start
    .type _start, @function
_start:
    cli
    xor %rbp, %rbp
    call kernel_main
    /* kernel_main must not return; if it does, halt cleanly. */
    cli
1:  hlt
    jmp 1b
    .size _start, . - _start
    .section .note.GNU-stack, "", @progbits
