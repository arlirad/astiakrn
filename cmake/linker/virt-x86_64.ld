/* Measured module-symbol table reservation, written by
   generate_module_symbols.py from the previous image's symbol count. */
INCLUDE kernel_symbols_size.ld

/* The UKI stub jumps to e_entry; PVH and Multiboot2 use their own entry
 * fields (.note.Xen and the multiboot2 entry-address tag). */
ENTRY(_start_efi)

/* Virtual base of the kernel image; every section below carries an explicit
 * AT() so its physical (LMA) address is the same offset from 0. Must match
 * astia::arch::image_base (src/arch/x86_64/mm/layout.cpp) and the boot page
 * tables (src/boot/virt/boot.S). */
kernel_image_base = 0xFFFFFFFF80000000;

SECTIONS
{
    /* AP reset vectors must be below 1 MiB. The frame allocator reserves
     * this region and the boot identity map covers it. */
    . = 0x8000;
    .ap_trampoline : {
        KEEP(*(.ap_trampoline))
    }

    /* Physical base. QEMU's PVH loader reads segments at their p_paddr and
     * jumps to the physical entry from the .note.Xen descriptor.  16 MiB
     * keeps the image above the low memory firmware reserves for ACPI, SMM
     * and option ROMs (Linux uses the same default); the image is ~33 MiB
     * because of the static AIO/RCU storage, so it cannot sit at 1 MiB. */
    . = 16M;
    __kernel_start = .;

    /* Multiboot2 requires the complete header within the first 32768 bytes
     * and on an 8-byte boundary. */
    .multiboot2 : ALIGN(8) {
        KEEP(*(.multiboot2))
    }
    ASSERT(SIZEOF(.multiboot2) > 0, "missing Multiboot2 header")
    ASSERT(ADDR(.multiboot2) - __kernel_start < 32768,
           "Multiboot2 header is outside first 32 KiB")

    /* Must precede the .note collection below. */
    /DISCARD/ : {
        *(.comment)
        *(.note.GNU-stack)
        *(.note.gnu.property)
    }

    /* .note.Xen holds the PVH entry point used by QEMU -kernel.
     * Alignment/type must stay SHT_NOTE so a PT_NOTE segment is emitted. */
    .note : ALIGN(4) {
        KEEP(*(.note))
        KEEP(*(.note.*))
    }

    . = ALIGN(4096);

    /* Boot code and data, identity-linked (VMA == LMA): the 32-bit entry
     * addresses tables/stack/GDT through truncated 32-bit pointers. */
    .boot.text : {
        *(.boot.text)
        *(.boot.text.*)
    }

    . = ALIGN(4096);

    .boot.rodata : {
        *(.boot.rodata)
        *(.boot.rodata.*)
    }

    . = ALIGN(4096);

    .boot.bss : {
        *(.boot.bss)
        *(.boot.bss.*)
    }

    . = ALIGN(4096);

    /* Jump to the higher half: from here VMA = image_base + physical, while
     * the explicit AT() keeps the physical load addresses continuous from
     * where the boot sections end. */
    . += kernel_image_base;

    .text : AT(ADDR(.text) - kernel_image_base) {
        *(.text)
        *(.text.*)
    }

    . = ALIGN(4096);

    /* .eh_frame is collected here on purpose: left as an orphan it would
     * pick up its LMA from the high half of the location counter. */
    .rodata : AT(ADDR(.rodata) - kernel_image_base) {
        *(.rodata)
        *(.rodata.*)
        *(.eh_frame)
        *(.eh_frame.*)
    }

    /* Handler descriptors are link-time data with function-pointer
     * relocations. Keep them in a named, mapped section so lld
     * cannot place the orphan input section at an unmapped low address.
     * Page-align the boundary: the paging step maps permissions per page and
     * treats this span as writable, separate from the read-only rodata. */
    . = ALIGN(4096);
    .aio_handlers : AT(ADDR(.aio_handlers) - kernel_image_base) {
        __start_astia_aio_handlers = .;
        KEEP(*(astia_aio_handlers))
        __stop_astia_aio_handlers = .;
    }

    /* Syscall descriptors self-register from their handler translation unit
     * (sys::syscall_handler::registration).  KEEP guards them against
     * --gc-sections; dispatch walks the bounds. */
    . = ALIGN(8);
    .syscall_handlers : AT(ADDR(.syscall_handlers) - kernel_image_base) {
        __start_astia_syscall_handlers = .;
        KEEP(*(astia_syscall_handlers))
        __stop_astia_syscall_handlers = .;
    }

    . = ALIGN(8);
    .evt_handlers : AT(ADDR(.evt_handlers) - kernel_image_base) {
        __start_astia_evt_handlers = .;
        KEEP(*(astia_evt_handlers))
        __stop_astia_evt_handlers = .;
    }

    . = ALIGN(8);
    .netlink_handlers : AT(ADDR(.netlink_handlers) - kernel_image_base)
    {
        __start_astia_netlink_handlers = .;
        KEEP(*(astia_netlink_handlers))
        __stop_astia_netlink_handlers = .;
    }

    /* Filled after the final link from this image's own ELF symtab. The
     * reserved bytes keep the linked addresses stable while the build tool
     * writes the exact names and addresses into the loadable image.
     *
     * The reservation is deliberately generous: the table's size grows with
     * every exported symbol, and GCC emits roughly 500 more default-visibility
     * weak template instantiations than Clang for the same sources. At 512 KiB
     * a GCC build of the tree sat ~0.1% below the limit, so any change adding
     * a handful of symbols failed to link with a bare "section is too small".
     * The generator warns at 85% and fails with the exact numbers, so growth
     * is visible long before it becomes urgent. */
    . = ALIGN(8);
    .kernel_symbols : AT(ADDR(.kernel_symbols) - kernel_image_base) {
        __kernel_symbol_table_start = .;
        FILL(0)
        BYTE(0)
        . += __kernel_symbols_bytes - 1;
        __kernel_symbol_table_end = .;
    }

    /* Init steps registered with ASTIA_INIT_STEP* land here. KEEP guards them
     * against --gc-sections; the bounds are what astia::init::run() walks. */
    . = ALIGN(8);
    .initcall : AT(ADDR(.initcall) - kernel_image_base) {
        __init_steps_start = .;
        KEEP(*(.initcall))
        __init_steps_end = .;
    }

    . = ALIGN(4096);

    .data : AT(ADDR(.data) - kernel_image_base) {
        *(.data)
        *(.data.*)
    }

    /* Kept explicitly so the zero-size ASSERT below can name it, and so a
       reappearing dynamic initializer lands here instead of in an orphan
       section.  The x86_64 entry runs no C++ static constructors. */
    .init_array : AT(ADDR(.init_array) - kernel_image_base) {
        KEEP(*(.init_array .init_array.*))
    }

    . = ALIGN(4096);

    .bss : AT(ADDR(.bss) - kernel_image_base) {
        *(COMMON)
        *(.bss)
        *(.bss.*)
    }

    . = ALIGN(4096);

    /* __kernel_start / __kernel_end stay *physical*: the frame allocator
     * reserves [start, end) in physical memory and parks its bitmap right
     * after end. The arch maps that range at image_base + phys. */
    __kernel_end = . - kernel_image_base;

    /* Physical permission-class boundaries inside [__kernel_start, __kernel_end).
     * Derived here rather than from the ELF program headers: the loader
     * consumes those, and lld merges .rodata with .data into one RW PT_LOAD. */
    PROVIDE_HIDDEN(__image_boot_headers_start = __kernel_start);
    PROVIDE_HIDDEN(__image_boot_headers_end = ADDR(.boot.text));
    PROVIDE_HIDDEN(__image_boot_text_start = ADDR(.boot.text));
    PROVIDE_HIDDEN(__image_boot_text_end = ADDR(.boot.rodata));
    PROVIDE_HIDDEN(__image_boot_rodata_start = ADDR(.boot.rodata));
    PROVIDE_HIDDEN(__image_boot_rodata_end = ADDR(.boot.bss));
    PROVIDE_HIDDEN(__image_boot_bss_start = ADDR(.boot.bss));
    PROVIDE_HIDDEN(__image_boot_bss_end = ADDR(.text) - kernel_image_base);
    PROVIDE_HIDDEN(__image_text_start = ADDR(.text) - kernel_image_base);
    PROVIDE_HIDDEN(__image_text_end = ADDR(.rodata) - kernel_image_base);
    PROVIDE_HIDDEN(__image_rodata_start = ADDR(.rodata) - kernel_image_base);
    PROVIDE_HIDDEN(__image_rodata_end = ADDR(.aio_handlers) - kernel_image_base);
    PROVIDE_HIDDEN(__image_tables_start = ADDR(.aio_handlers) - kernel_image_base);
    PROVIDE_HIDDEN(__image_tables_end = ADDR(.data) - kernel_image_base);
    PROVIDE_HIDDEN(__image_data_start = ADDR(.data) - kernel_image_base);

    /* The x86_64 entry runs no C++ static constructors: a new dynamic
       initializer must fail the link instead of leaving zero-initialized
       state at runtime (astiakrn#419/#1255). */
    ASSERT(SIZEOF(.init_array) == 0,
           "the kernel does not run C++ static constructors (astiakrn#419)")
}
