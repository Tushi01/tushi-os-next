/* Native user program layout (M5): base 0x400000, page-aligned
 * W^X segments (text RX, rodata R, data/bss RW+NX) so the kernel
 * loader can map each PT_LOAD with exactly its segment flags,
 * plus a PT_NOTE segment for the .note.tushi ABI marker that
 * identifies native binaries. The note lives in the rodata page
 * and is also covered by the rodata PT_LOAD. */
ENTRY(_start)

PHDRS
{
    note   PT_NOTE FLAGS(4);
    text   PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data   PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x400000;
    .text ALIGN(4096) : {
        *(.text .text.*)
    } :text

    /* Own output section so PT_NOTE covers exactly the note;
     * .rodata follows in the same page/segment. */
    .note.tushi ALIGN(4096) : {
        KEEP(*(.note.tushi))
    } :rodata :note

    .rodata : {
        *(.rodata .rodata.*)
    } :rodata

    .data ALIGN(4096) : {
        *(.data .data.*)
    } :data

    .bss ALIGN(4096) : {
        *(COMMON)
        *(.bss .bss.*)
    } :data

    /DISCARD/ : {
        *(.comment)
        *(.note.gnu.property)
        *(.eh_frame*)
    }
}
