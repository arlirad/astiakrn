/*
 * SPARC V8 sun4m stage layout for the QEMU SS-5 target.
 *
 * QEMU's sun4m loader subtracts 0xf0000000 from every ELF load address
 * (hw/sparc/sun4m.c translate_kernel_address) and OpenBIOS enters the
 * client at the fw_cfg kernel address 0x4000.  The image therefore runs at
 * its physical identity address (VMA 0x4000) while the ELF load addresses
 * live in the 0xf0000000+ PROM window (LMA).  The section layout mirrors
 * port-common.ld; only the VMA/LMA split is SPARC-specific.
 */

OUTPUT_FORMAT(elf32-sparc)
OUTPUT_ARCH(sparc)
ENTRY(_start)

KERNEL_VMA = 0x00004000;
KERNEL_LMA = 0xf0004000;
STACK_SIZE = 0x8000;

PHDRS
{
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = KERNEL_VMA;
    __image_start = .;
    __kernel_start = .;

    .text : AT(KERNEL_LMA)
    {
        __text_start = .;
        KEEP(*(.text.boot))
        /* The V8 trap table must be 4096-byte aligned (TBR bits 31:12). */
        . = ALIGN(4096);
        KEEP(*(.trap_table))
        *(.text .text.*)
        __text_end = .;
    } :text

    . = ALIGN(4096);
    __rodata_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .rodata : AT(__rodata_lma)
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
        __rodata_end = .;
    } :rodata

    . = ALIGN(4096);
    __data_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .data : AT(__data_lma)
    {
        __data_start = .;
        *(.data .data.*)
        __data_end = .;
    } :data

    __bss_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .bss (NOLOAD) : AT(__bss_lma)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __stack_bottom = .;
        . += STACK_SIZE;
        __stack_top = .;
        __bss_end = .;
    } :data

    __image_end = .;
    __kernel_end = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame.*)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
    }
}
