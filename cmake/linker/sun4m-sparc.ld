/* Measured module-symbol table reservation, written by
   generate_module_symbols.py from the previous image's symbol count. */
INCLUDE kernel_symbols_size.ld

/*
 * SPARC V8 sun4m stage layout for the QEMU SS-5 target.
 *
 * QEMU's sun4m loader subtracts 0xf0000000 from every ELF load address
 * (hw/sparc/sun4m.c translate_kernel_address) and OpenBIOS enters the
 * client at the fw_cfg kernel address 0x4000.  The image therefore runs at
 * its physical identity address (VMA 0x4000) while the ELF load addresses
 * live in the 0xf0000000+ PROM window (LMA).  Every section's LMA is
 * KERNEL_LMA + (VMA - KERNEL_VMA), so for all LOAD segments
 * PhysAddr = 0xf0000000 + VirtAddr; the smoke test asserts exactly that.
 *
 * The layout mirrors port-common.ld: the boot header, the fixed
 * .kernel_symbols reservation filled by generate_module_symbols.py, and the
 * .initcall table the init plan walks.  Only the VMA/LMA split is
 * SPARC-specific.
 */

OUTPUT_FORMAT(elf32-sparc)
OUTPUT_ARCH(sparc)
ENTRY(_start)

KERNEL_VMA = 0x00004000;
KERNEL_LMA = 0xf0004000;
STACK_SIZE = 0x8000;

/*
 * QEMU's sun4m machine loads the kernel at 0x4000 and reserves the page at
 * 0x7ff000 for the kernel command line, with the initrd at 0x800000
 * (hw/sparc/sun4m.c: KERNEL_LOAD_ADDR, CMDLINE_ADDR, INITRD_LOAD_ADDR).
 * Those are compile-time QEMU constants, not command-line options, so the
 * image has to fit below them: QEMU refuses to start when a load segment
 * overlaps ("Some ROM regions are overlapping"), and past 0x800000 it would
 * overwrite the initrd.
 */
KERNEL_WINDOW_END = 0x007ff000;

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

    /* Boot header first (empty on SPARC, which has no multiboot header);
       keeping it here mirrors the shared layout. */
    .boot.header : AT(KERNEL_LMA)
    {
        KEEP(*(.multiboot))
        KEEP(*(.boot.header))
    } :text

    __text_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .text : AT(__text_lma)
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
        *(.srodata .srodata.*)
    } :rodata

    /* Fixed module-symbol table, filled by generate_module_symbols.py after
       the link.  The module loader reads it through the start/end symbols. */
    . = ALIGN(8);
    __kernel_symbols_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .kernel_symbols : AT(__kernel_symbols_lma)
    {
        __kernel_symbol_table_start = .;
        FILL(0)
        BYTE(0)
        . += __kernel_symbols_bytes - 1;
        __kernel_symbol_table_end = .;
    } :rodata

    __initcall_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .initcall : AT(__initcall_lma)
    {
        __init_steps_start = .;
        KEEP(*(.initcall))
        __init_steps_end = .;
    } :rodata

    /* AIO operation descriptors and syscall descriptors self-register from
       their handler translation units; the registries walk the bounds. */
    . = ALIGN(4096);
    __aio_handlers_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .aio_handlers : AT(__aio_handlers_lma)
    {
        __start_astia_aio_handlers = .;
        KEEP(*(astia_aio_handlers))
        __stop_astia_aio_handlers = .;
    } :rodata

    . = ALIGN(8);
    __syscall_handlers_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .syscall_handlers : AT(__syscall_handlers_lma)
    {
        __start_astia_syscall_handlers = .;
        KEEP(*(astia_syscall_handlers))
        __stop_astia_syscall_handlers = .;
    } :rodata

    . = ALIGN(8);
    __evt_handlers_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .evt_handlers : AT(__evt_handlers_lma)
    {
        __start_astia_evt_handlers = .;
        KEEP(*(astia_evt_handlers))
        __stop_astia_evt_handlers = .;
    } :rodata

    . = ALIGN(8);
    __netlink_handlers_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .netlink_handlers : AT(__netlink_handlers_lma)
    {
        __start_astia_netlink_handlers = .;
        KEEP(*(astia_netlink_handlers))
        __stop_astia_netlink_handlers = .;
    } :rodata

    __rodata_end = .;

    . = ALIGN(4096);
    __data_lma = KERNEL_LMA + (. - KERNEL_VMA);
    .data : AT(__data_lma)
    {
        __data_start = .;
        *(.data .data.*)
        /* Static constructors are collected here explicitly: an orphan
           .init_array would otherwise take its own LMA and collide with
           .bss. */
        *(.init_array .init_array.*)
        *(.fini_array .fini_array.*)
        *(.ctors)
        *(.dtors)
        *(.jcr)
        __data_end = .;
    } :data

    /* NOLOAD: .bss has no file image, so it needs no LMA of its own. */
    .bss (NOLOAD) :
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

    /*
     * Fail here, with the address, instead of failing in QEMU with a ROM
     * overlap.  A Debug build of the full generic kernel does not fit; use
     * -DCMAKE_BUILD_TYPE=RelWithDebInfo (or Release) for sun4m.
     */
    ASSERT(__image_end <= KERNEL_WINDOW_END,
           "sun4m kernel image overruns QEMU's low-memory window: __image_end is past 0x7ff000 (cmdline page) / 0x800000 (initrd load address); use -DCMAKE_BUILD_TYPE=RelWithDebInfo or trim the image")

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
