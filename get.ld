OUTPUT_FORMAT(elf32-i386)
ENTRY(main)

PHDRS
{
    text PT_LOAD FLAGS(5); /* R-X */
    data PT_LOAD FLAGS(6); /* RW- */
}

SECTIONS
{
    . = 0x00C00000;

    .text : { *(.text) *(.text.*) } :text
    .rodata : { *(.rodata) *(.rodata.*) } :text
    .eh_frame : { *(.eh_frame) } :text
    .gcc_except_table : { *(.gcc_except_table) *(.gcc_except_table.*) } :text

    . = ALIGN(16);
    .data : { *(.data) *(.data.*) } :data
    .bss (NOLOAD) :
    {
        *(COMMON)
        *(.bss)
        *(.bss.*)
    } :data
}
