/* Measured module-symbol table reservation, written by
   generate_module_symbols.py from the previous image's symbol count. */
INCLUDE kernel_symbols_size.ld

/*
 * Shared section layout for Astia's ports.
 *
 * A per-architecture script sets the target format, the entry symbol and the
 * tunables, then includes this file:
 *
 *   OUTPUT_ARCH(aarch64)
 *   ENTRY(_start)
 *   KERNEL_BASE  = 0x40400000;
 *   STACK_SIZE   = 0x20000;
 *   VECTOR_ALIGN = 2048;
 *   INCLUDE port-common.ld
 *
 * OUTPUT_FORMAT is optional: per-arch scripts should omit it when lld rejects
 * the format (MIPS is the reference case).  The including script is passed
 * with -T; add -L <this directory> so the linker resolves the INCLUDE.
 *
 * KERNEL_BASE, STACK_SIZE and VECTOR_ALIGN are overridable; the defaults below
 * keep a minimal per-arch script working.
 */

KERNEL_BASE  = DEFINED(KERNEL_BASE)  ? KERNEL_BASE  : 0x40400000;
/* Ports that load at a different address than they run (sparc sun4m) set
   both; the handler registries below keep that LMA offset. */
KERNEL_VMA   = DEFINED(KERNEL_VMA)   ? KERNEL_VMA   : KERNEL_BASE;
KERNEL_LMA   = DEFINED(KERNEL_LMA)   ? KERNEL_LMA   : KERNEL_VMA;
STACK_SIZE   = DEFINED(STACK_SIZE)   ? STACK_SIZE   : 0x20000;
VECTOR_ALIGN = DEFINED(VECTOR_ALIGN) ? VECTOR_ALIGN : 2048;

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

    /* Boot header first: Multiboot1 requires it in the first 8 KiB of the
       image.  Ports without one leave this empty. */
    .boot.header : ALIGN(4)
    {
        KEEP(*(.multiboot))
        KEEP(*(.boot.header))
    } :text

    /* Each permission group starts on its own page so the boot map can give
       text, rodata, and data different protections. */
    .text : ALIGN(4096)
    {
        __text_start = .;
        KEEP(*(.text.boot))
        . = ALIGN(VECTOR_ALIGN);
        KEEP(*(.text.trap))
        . = ALIGN(VECTOR_ALIGN);
        KEEP(*(.vectors))
        *(.text .text.*)
        __text_end = .;
    } :text

    .rodata : ALIGN(4096)
    {
        __rodata_start = .;
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
    } :rodata


    .initcall : ALIGN(8)
    {
        __init_steps_start = .;
        KEEP(*(.initcall))
        __init_steps_end = .;
    } :rodata

    /* Handler registries self-register from their translation units.
     * KEEP guards them against --gc-sections; dispatch walks the bounds.
     * Ports with VMA != LMA (sparc sun4m) keep their LMA offset. */
    . = ALIGN(4096);
    .aio_handlers :
        AT(ADDR(.aio_handlers) - KERNEL_VMA + KERNEL_LMA)
    {
        __start_astia_aio_handlers = .;
        KEEP(*(astia_aio_handlers))
        __stop_astia_aio_handlers = .;
    } :rodata

    . = ALIGN(8);
    .syscall_handlers :
        AT(ADDR(.syscall_handlers) - KERNEL_VMA + KERNEL_LMA)
    {
        __start_astia_syscall_handlers = .;
        KEEP(*(astia_syscall_handlers))
        __stop_astia_syscall_handlers = .;
    } :rodata

    . = ALIGN(8);
    .evt_handlers :
        AT(ADDR(.evt_handlers) - KERNEL_VMA + KERNEL_LMA)
    {
        __start_astia_evt_handlers = .;
        KEEP(*(astia_evt_handlers))
        __stop_astia_evt_handlers = .;
    } :rodata

    . = ALIGN(8);
    .netlink_handlers :
        AT(ADDR(.netlink_handlers) - KERNEL_VMA + KERNEL_LMA)
    {
        __start_astia_netlink_handlers = .;
        KEEP(*(astia_netlink_handlers))
        __stop_astia_netlink_handlers = .;
    } :rodata

    __rodata_end = .;

    .data : ALIGN(4096)
    {
        __data_start = .;
        /* RISC-V small-data anchor; unused on other ports. */
        PROVIDE(__global_pointer$ = . + 0x800);
        *(.sdata .sdata.*)
        *(.data .data.*)
        __data_end = .;
    } :data

    /* Fixed module-symbol table, filled by generate_module_symbols.py after
       the link.  The module loader reads it through the start/end symbols. */
    . = ALIGN(8);
    .kernel_symbols : {
        __kernel_symbol_table_start = .;
        FILL(0)
        BYTE(0)
        . += __kernel_symbols_bytes - 1;
        __kernel_symbol_table_end = .;
    } :data

    /* C++ static constructors: _start runs them before any C++ code, and
       namespace-scope objects with virtual functions need their vtables. */
    .init_array : ALIGN(8)
    {
        __init_array_start = .;
        KEEP(*(.init_array .init_array.*))
        __init_array_end = .;
    } :data

    /* A port whose entry does not run C++ static constructors opts in with
       ASTIA_ASSERT_NO_INIT_ARRAY: a new dynamic initializer then fails the
       link instead of leaving zero-initialized state at runtime (astiakrn#419). */
    ASSERT(!DEFINED(ASTIA_ASSERT_NO_INIT_ARRAY) || SIZEOF(.init_array) == 0,
           "the kernel does not run C++ static constructors (astiakrn#419)")

    .bss (NOLOAD) : ALIGN(16)
    {
        __bss_start = .;
        *(.sbss .sbss.*)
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
        *(.ARM.exidx .ARM.exidx.*)
        *(.ARM.extab .ARM.extab.*)
        *(.ARM.attributes)
        *(.riscv.attributes)
        *(.MIPS.abiflags)
        *(.MIPS.options)
        *(.reginfo)
        *(.interp)
        *(.dynamic)
        *(.dynsym)
        *(.dynstr)
        *(.hash)
        *(.gnu.hash)
    }
}
