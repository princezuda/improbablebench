ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

SECTIONS
{
    . = 0xC0100000;
    _kernel_start = .;
    .text : AT(ADDR(.text) - 0xC0000000)
    {
        *(.text.entry)
        *(.text .text.*)
    }
    _text_end = .;
    .rodata ALIGN(4096) : AT(ADDR(.rodata) - 0xC0000000)
    {
        *(.rodata .rodata.*)
    }
    .fixup ALIGN(16) : AT(ADDR(.fixup) - 0xC0000000)
    {
        __fixup_start = .;
        *(.fixup)
        __fixup_end = .;
    }
    .data ALIGN(4096) : AT(ADDR(.data) - 0xC0000000)
    {
        *(.data .data.*)
    }
    .ksyms ALIGN(16) : AT(ADDR(.ksyms) - 0xC0000000)
    {
        *(.ksyms .ksyms.*)
    }
    _data_end = .;
    .bss ALIGN(4096) : AT(ADDR(.bss) - 0xC0000000)
    {
        _bss_start = .;
        *(COMMON)
        *(.bss .bss.*)
        _bss_end = .;
    }
    _kernel_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
