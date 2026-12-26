/* Tushi Kernel link layout (M2, ADR-006).
 *
 * Linked higher-half at 0xFFFFFFFF80000000 (top 2 GiB, -mcmodel=kernel),
 * loaded physically at 1 MiB. The bootloader jumps to the entry's
 * physical address; early kernel code runs on the UEFI identity mapping
 * (RIP-relative accesses only) until it loads its own page tables and
 * jumps to the higher-half alias. Sections are page-aligned and split
 * into PT_LOAD segments so the VMM can apply W^X per segment:
 * text RX, rodata R+NX, data/bss RW+NX. */
ENTRY(_start)

KERNEL_VBASE = 0xFFFFFFFF80000000;
KERNEL_PBASE = 0x100000;

PHDRS
{
    text   PT_LOAD FLAGS(5); /* R+X */
    rodata PT_LOAD FLAGS(4); /* R   */
    data   PT_LOAD FLAGS(6); /* R+W */
}

SECTIONS
{
    . = KERNEL_VBASE;

    .text ALIGN(4096) : AT(ADDR(.text) - KERNEL_VBASE + KERNEL_PBASE) {
        __text_start = .;
        *(.text.entry)
        *(.text .text.*)
        . = ALIGN(4096);
        __text_end = .;
    } :text

    .rodata ALIGN(4096) : AT(ADDR(.rodata) - KERNEL_VBASE + KERNEL_PBASE) {
        __rodata_start = .;
        *(.rodata .rodata.*)
        . = ALIGN(4096);
        __rodata_end = .;
    } :rodata

    .data ALIGN(4096) : AT(ADDR(.data) - KERNEL_VBASE + KERNEL_PBASE) {
        __data_start = .;
        *(.data .data.*)
        . = ALIGN(4096);
        __data_end = .;
    } :data

    .bss ALIGN(4096) : AT(ADDR(.bss) - KERNEL_VBASE + KERNEL_PBASE) {
        __bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        . = ALIGN(4096);
        __bss_end = .;
    } :data

    __kernel_end = .;
    /* Early trampoline maps 8 MiB at the higher-half base (entry.S). */
    ASSERT(__kernel_end - KERNEL_VBASE < 8M, "kernel image exceeds trampoline")

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
