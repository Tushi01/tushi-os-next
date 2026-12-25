/* Linker script for linux_hello: a static ET_EXEC at 0x400000 with
 * page-aligned W^X PT_LOAD segments (RX text incl. ELF headers,
 * R rodata, RW data/bss). No PT_INTERP, no notes. */
ENTRY(_start)

PHDRS
{
    text   PT_LOAD FILEHDR PHDRS FLAGS(5); /* R+X, headers included */
    rodata PT_LOAD FLAGS(4); /* R   */
    data   PT_LOAD FLAGS(6); /* R+W */
}

SECTIONS
{
    /* Headers live at 0x400000 inside the RX load (AT_PHDR must be
     * derivable from the segment); code follows them. */
    . = 0x400000 + SIZEOF_HEADERS;
    .text : {
        *(.text*)
    } :text

    . = ALIGN(0x1000);
    .rodata : {
        *(.rodata*)
    } :rodata

    . = ALIGN(0x1000);
    .data : {
        *(.data*)
    } :data
    .bss : {
        *(.bss*)
        *(COMMON)
    } :data

    /DISCARD/ : {
        *(.note*)
        *(.eh_frame*)
        *(.comment*)
    }
}
