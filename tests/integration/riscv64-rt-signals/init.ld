ENTRY(_start)
SECTIONS
{
    . = 0xFFFFFFC000000000;
    .text : { *(.text .text.*) *(.rodata .rodata.*) }
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
}
