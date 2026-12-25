/* User program layout: text RX at 0x400000, data/bss RW+NX on
 * separate pages so the kernel loader can enforce W^X. */
ENTRY(_start)

SECTIONS
{
    . = 0x400000;
    .text ALIGN(4096) : {
        *(.text .text.*)
    }
    .rodata ALIGN(4096) : {
        *(.rodata .rodata.*)
    }
    .data ALIGN(4096) : {
        *(.data .data.*)
    }
    .bss ALIGN(4096) : {
        *(COMMON)
        *(.bss .bss.*)
    }
    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
