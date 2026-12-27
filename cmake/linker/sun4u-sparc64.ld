/* Measured module-symbol table reservation, written by
   generate_module_symbols.py from the previous image's symbol count. */
INCLUDE kernel_symbols_size.ld

/*
 * QEMU sun4u (OpenBIOS) kernel image layout for SPARC64.
 *
 * OpenBIOS maps the loaded image at IMAGE_VIRT_ADDR (0x40000000) and enters
 * at IMAGE_VIRT_ADDR + 0x4000.  The kernel is therefore linked at
 * 0x40004000 but loaded into low RAM at 0x400000, i.e. every section has a
 * VMA 0x3FC04000 above its LMA.  port-common.ld assumes VMA == LMA for every
 * section, so this port keeps the same section contract with an explicit
 * load address per section.
 *
 * The trailing pad keeps the loaded image larger than 0x4000 bytes: the
 * firmware mapping starts at the load address and the entry is one page
 * above it, so a smaller image would enter unmapped memory.
 */
OUTPUT_FORMAT(elf64-sparc)
ENTRY(_start)

KERNEL_BASE = 0x40004000;
KERNEL_LOAD = 0x400000;
LOAD_DELTA  = KERNEL_BASE - KERNEL_LOAD;
/* Exported for traps.S: the miss handlers reach the TSB through the
   physical-bypass ASI as TSB_VA - KERNEL_LOAD_DELTA. */
KERNEL_LOAD_DELTA = LOAD_DELTA;
STACK_SIZE  = 0x40000;

/* The SPARC V9 trap table is 512 entries of 32 bytes.  TBA holds
   TBA<63:15>, so the table must start on a 32 KiB boundary even though it
   only spans 16 KiB. */
VECTOR_ALIGN = 0x8000;

PHDRS
{
    text PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = KERNEL_BASE;
    __image_start = .;
    __kernel_start = .;

    /* The entry code must be the first byte: OpenBIOS enters at
       KERNEL_BASE and linked addresses are the runtime ones.  The trap
       table keeps its own output section so its 32 KiB alignment does not
       shift the entry. */
    .entry : AT(ADDR(.entry) - LOAD_DELTA)
    {
        __text_start = .;
        KEEP(*(.text.boot))
    } :text

    .vectors : AT(ADDR(.vectors) - LOAD_DELTA) ALIGN(VECTOR_ALIGN)
    {
        __vectors_start = .;
        KEEP(*(.vectors))
        __vectors_end = .;
    } :text

    .text : AT(ADDR(.text) - LOAD_DELTA)
    {
        *(.text .text.*)
        __text_end = .;
    } :text

    .rodata : AT(ADDR(.rodata) - LOAD_DELTA)
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
    } :rodata

    /* Fixed module-symbol table, filled by generate_module_symbols.py after
       the link.  The module loader reads it through the start/end symbols. */
    . = ALIGN(8);
    .kernel_symbols : AT(ADDR(.kernel_symbols) - LOAD_DELTA)
    {
        __kernel_symbol_table_start = .;
        FILL(0)
        BYTE(0)
        . += __kernel_symbols_bytes - 1;
        __kernel_symbol_table_end = .;
    } :rodata

    .initcall : AT(ADDR(.initcall) - LOAD_DELTA) ALIGN(8)
    {
        __init_steps_start = .;
        KEEP(*(.initcall))
        __init_steps_end = .;
    } :rodata

    /* Handler registries self-register from their translation units.
     * KEEP guards them against --gc-sections; dispatch walks the bounds. */
    . = ALIGN(4096);
    .aio_handlers : AT(ADDR(.aio_handlers) - LOAD_DELTA)
    {
        __start_astia_aio_handlers = .;
        KEEP(*(astia_aio_handlers))
        __stop_astia_aio_handlers = .;
    } :rodata

    . = ALIGN(8);
    .syscall_handlers : AT(ADDR(.syscall_handlers) - LOAD_DELTA)
    {
        __start_astia_syscall_handlers = .;
        KEEP(*(astia_syscall_handlers))
        __stop_astia_syscall_handlers = .;
    } :rodata

    . = ALIGN(8);
    .evt_handlers : AT(ADDR(.evt_handlers) - LOAD_DELTA)
    {
        __start_astia_evt_handlers = .;
        KEEP(*(astia_evt_handlers))
        __stop_astia_evt_handlers = .;
    } :rodata

    . = ALIGN(8);
    .netlink_handlers : AT(ADDR(.netlink_handlers) - LOAD_DELTA)
    {
        __start_astia_netlink_handlers = .;
        KEEP(*(astia_netlink_handlers))
        __stop_astia_netlink_handlers = .;
    } :rodata

    __rodata_end = .;

    .data : AT(ADDR(.data) - LOAD_DELTA) ALIGN(4096)
    {
        __data_start = .;
        *(.data .data.*)
    } :data

    .bss (NOLOAD) : AT(ADDR(.bss) - LOAD_DELTA) ALIGN(16)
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

    /* Keep the loaded span larger than the entry offset. */
    .pad : AT(ADDR(.pad) - LOAD_DELTA)
    {
        FILL(0)
        . += 0x4000;
    } :data

    __image_end = .;
    __kernel_end = .;

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame.*)
        *(.ARM.exidx .ARM.exidx.*)
        *(.ARM.extab .ARM.extab.*)
        *(.ARM.attributes)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
    }
}
