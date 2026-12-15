OUTPUT_FORMAT(elf32-i386)
ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
 . = 0x10000;
 .text : { *(.start) . = ALIGN(4096); text_start = .; *(.text*) *(.rodata*) . = ALIGN(4096); text_end = .; } :text
 .data : { *(.data*) } :data
 ASSERT(. <= 0x80000, "Image exceeds boot loader limit")
 . = 0x1000000;
 .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) __bss_end = .; } :data
 ASSERT(. < 0x3e00000, "Not enough stack space")
 /DISCARD/ : { *(.comment*) *(.note*) *(.eh_frame*) }
}
