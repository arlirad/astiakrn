OUTPUT_FORMAT(elf64-powerpc)
OUTPUT_ARCH(powerpc:common64)
ENTRY(_start)
SECTIONS
{
    . = 0x100000000;
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame .eh_frame.*) }
}
