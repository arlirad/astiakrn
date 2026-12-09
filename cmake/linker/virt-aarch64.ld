OUTPUT_FORMAT(elf64-littleaarch64)
OUTPUT_ARCH(aarch64)
ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x40400000;
    __image_start = .;
    __kernel_start = .;

    /* Each permission group starts on its own page so the boot map can give
       text, rodata, and data different protections. */
    .text : ALIGN(4096)
    {
        __text_start = .;
        KEEP(*(.text.boot))
        . = ALIGN(2048);
        KEEP(*(.vectors))
        *(.text .text.*)
        __text_end = .;
    } :text

    .rodata : ALIGN(4096)
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
    } :rodata

    /* Fixed module-symbol table, filled by generate_module_symbols.py after
       the link.  The module loader reads it through the start/end symbols. */
    . = ALIGN(8);
    .kernel_symbols : {
        __kernel_symbol_table_start = .;
        FILL(0)
        BYTE(0)
        . += 1048575;
        __kernel_symbol_table_end = .;
    } :rodata

    .initcall : ALIGN(8)
    {
        __init_steps_start = .;
        KEEP(*(.initcall))
        __init_steps_end = .;
    } :rodata

    __rodata_end = .;

    .data : ALIGN(4096)
    {
        __data_start = .;
        *(.data .data.*)
    } :data

    .bss (NOLOAD) : ALIGN(16)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(16);
        __stack_bottom = .;
        /* The flattened-device-tree parser keeps node frames for 64 levels on
           the stack; leave room for it plus the boot self-test frames. */
        . += 0x20000;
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
        *(.ARM.exidx .ARM.exidx.*)
        *(.ARM.attributes)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
    }
}
