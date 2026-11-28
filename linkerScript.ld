ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

/* Do not let GNU ld create an ELF-header PT_LOAD at VMA 0x10000 / PADDR 0xF000.
 * The in-guest ELF converter intentionally accepts only identity-mapped loads.
 */
PHDRS
{
    text PT_LOAD FLAGS(5); /* R-X */
    data PT_LOAD FLAGS(6); /* RW- */
}

SECTIONS
{
    /* BIOS loads a 0x100-byte trampoline at 0x10000; ELF payload begins at 0x10100. */
    . = 0x10100;

    .text : { *(.text) *(.text.*) } :text
    .rodata : { *(.rodata) *(.rodata.*) } :text
    .eh_frame : { *(.eh_frame) } :text
    .gcc_except_table : { *(.gcc_except_table) *(.gcc_except_table.*) } :text

    .data : { *(.data) *(.data.*) } :data
    .init_array : { KEEP(*(.init_array)) KEEP(*(.init_array.*)) } :data
    .fini_array : { KEEP(*(.fini_array)) KEEP(*(.fini_array.*)) } :data

    /* Keep kernel BSS above the legacy VGA/BIOS memory hole. */
    . = MAX(., 0x00100000);
    .bss (NOLOAD) :
    {
        __bss_start = .;
        *(COMMON)
        *(.bss)
        *(.bss.*)
        __bss_end = .;
    } :data

    . = ALIGN(4096);
    kernel_end = .;
}
