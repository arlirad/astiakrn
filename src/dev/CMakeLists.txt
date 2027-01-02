add_library(dev STATIC
        device.cpp
        blk/cache.cpp
        blk/blkdev.cpp
        blk/partitions.cpp
        device_file.cpp
        console.cpp
        chr/tty.cpp
        chr/tty/pty.cpp
        chr/tty/pty_vfs.cpp
        chr/tty/virtual_tty.cpp
        chr/tty/virtual_tty_register.cpp
        chr/tty/virtual_terminal.cpp
        chr/tty/psf_font.cpp
        chr/tty/framebuffer_renderer.cpp
        chr/tty/framebuffer_console.cpp
        chr/pseudo.cpp
        chr/pseudo_klog.cpp
        chr/pseudo_register.cpp
        chr/tty/uart16550_tty.cpp
        chr/tty/usb_acm.cpp
        gfx_descriptor.cpp
        gfx_irq.cpp
        debug_exit.cpp
        init.cpp
        pci_irq.cpp
)

if (ARCH STREQUAL "mips")
    # llvm-objcopy's binary input produces e_flags without EF_MIPS_ABI_O32,
    # which lld classifies as the n64 ABI.  Emit the font through the MIPS
    # assembler instead: .incbin keeps the _binary_* symbol names and the
    # object carries the port's own ABI flags.
    set(ASTIA_TTV0_FONT_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/aex2_font_psf.S)
    file(WRITE ${ASTIA_TTV0_FONT_OBJECT}
            "    .section .data\n"
            "    .global _binary_aex2_font_psf_start\n"
            "    .type _binary_aex2_font_psf_start, @object\n"
            "_binary_aex2_font_psf_start:\n"
            "    .incbin \"${CMAKE_CURRENT_SOURCE_DIR}/chr/tty/aex2_font.psf\"\n"
            "    .global _binary_aex2_font_psf_end\n"
            "_binary_aex2_font_psf_end:\n"
            "    .global _binary_aex2_font_psf_size\n"
            "    .set _binary_aex2_font_psf_size, _binary_aex2_font_psf_end - _binary_aex2_font_psf_start\n")
    target_sources(dev PRIVATE ${ASTIA_TTV0_FONT_OBJECT})
elseif (ARCH MATCHES "^riscv" OR ARCH STREQUAL "armv7" OR ARCH STREQUAL "ppc"
    OR ARCH STREQUAL "ppc64")
    # The font blob becomes an object through the target assembler.  objcopy's
    # output carries no target e_flags, so a non-host target rejects it as an
    # incompatible object; the assembler emits a matching object.
    set(ASTIA_TTV0_FONT_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/aex2_font.psf.S)
    file(WRITE ${ASTIA_TTV0_FONT_SOURCE}
            ".section .rodata.aex2_font, \"a\"
.global _binary_aex2_font_psf_start
_binary_aex2_font_psf_start:
.incbin \"${CMAKE_CURRENT_SOURCE_DIR}/chr/tty/aex2_font.psf\"
.global _binary_aex2_font_psf_end
_binary_aex2_font_psf_end:
")
    target_sources(dev PRIVATE ${ASTIA_TTV0_FONT_SOURCE})
elseif (ARCH STREQUAL "sparc")
    # The font object must match the kernel's ELF class and machine: the host
    # objcopy emits x86-64 objects, which sparc-elf GNU ld rejects.  Prefer
    # the SPARC binutils objcopy when the port toolchain provides it.
    find_program(ASTIA_TTV0_OBJCOPY NAMES llvm-objcopy objcopy REQUIRED)
    find_program(ASTIA_TTV0_SPARC_OBJCOPY
            NAMES sparc-elf-objcopy
            HINTS "$ENV{ASTIA_SPARC_BINUTILS}/bin")
    if (ASTIA_TTV0_SPARC_OBJCOPY)
        set(ASTIA_TTV0_OBJCOPY "${ASTIA_TTV0_SPARC_OBJCOPY}")
    endif ()
    set(ASTIA_TTV0_FONT_ARCH sparc)
    set(ASTIA_TTV0_FONT_FORMAT elf32-sparc)

    set(ASTIA_TTV0_FONT_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/aex2_font.psf.o)
    add_custom_command(
            OUTPUT ${ASTIA_TTV0_FONT_OBJECT}
            COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_SOURCE_DIR}/chr/tty
                    ${ASTIA_TTV0_OBJCOPY} -B ${ASTIA_TTV0_FONT_ARCH}
                    -O ${ASTIA_TTV0_FONT_FORMAT} -I binary
                    aex2_font.psf ${ASTIA_TTV0_FONT_OBJECT}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/chr/tty/aex2_font.psf
            VERBATIM
    )
    target_sources(dev PRIVATE ${ASTIA_TTV0_FONT_OBJECT})
elseif (ARCH STREQUAL "sparc64")
    # The host llvm-objcopy has no SPARC backend; the port's GNU objcopy does.
    set(ASTIA_TTV0_OBJCOPY ${CMAKE_OBJCOPY})
    set(ASTIA_TTV0_FONT_ARCH sparc)
    set(ASTIA_TTV0_FONT_FORMAT elf64-sparc)

    set(ASTIA_TTV0_FONT_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/aex2_font.psf.o)
    add_custom_command(
            OUTPUT ${ASTIA_TTV0_FONT_OBJECT}
            COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_SOURCE_DIR}/chr/tty
                    ${ASTIA_TTV0_OBJCOPY} -B ${ASTIA_TTV0_FONT_ARCH}
                    -O ${ASTIA_TTV0_FONT_FORMAT} -I binary
                    aex2_font.psf ${ASTIA_TTV0_FONT_OBJECT}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/chr/tty/aex2_font.psf
            VERBATIM
    )
    target_sources(dev PRIVATE ${ASTIA_TTV0_FONT_OBJECT})
else ()
    find_program(ASTIA_TTV0_OBJCOPY NAMES llvm-objcopy objcopy REQUIRED)

    if (ARCH STREQUAL "aarch64")
        set(ASTIA_TTV0_FONT_ARCH aarch64)
        set(ASTIA_TTV0_FONT_FORMAT elf64-littleaarch64)
    elseif (ARCH STREQUAL "i686")
        set(ASTIA_TTV0_FONT_ARCH i386)
        set(ASTIA_TTV0_FONT_FORMAT elf32-i386)
    elseif (ARCH STREQUAL "mips" OR ARCH STREQUAL "mips64")
        set(ASTIA_TTV0_FONT_ARCH mips)
        if (ARCH STREQUAL "mips64")
            set(ASTIA_TTV0_FONT_FORMAT elf64-tradbigmips)
        else ()
            set(ASTIA_TTV0_FONT_FORMAT elf32-tradbigmips)
        endif ()
    elseif (ARCH STREQUAL "x86_64")
        set(ASTIA_TTV0_FONT_ARCH i386:x86-64)
        set(ASTIA_TTV0_FONT_FORMAT elf64-x86-64)
    else ()
        # No silent host-format fallback: that produced an x86-64 font object
        # for ppc64 and only failed much later in the link (astiakrn#504).
        message(FATAL_ERROR
                "dev: no tty font blob path for ARCH=${ARCH} (astiakrn#504)")
    endif ()

    set(ASTIA_TTV0_FONT_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/aex2_font.psf.o)
    add_custom_command(
            OUTPUT ${ASTIA_TTV0_FONT_OBJECT}
            COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_SOURCE_DIR}/chr/tty
                    ${ASTIA_TTV0_OBJCOPY} -B ${ASTIA_TTV0_FONT_ARCH}
                    -O ${ASTIA_TTV0_FONT_FORMAT} -I binary
                    aex2_font.psf ${ASTIA_TTV0_FONT_OBJECT}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/chr/tty/aex2_font.psf
            VERBATIM
    )
    target_sources(dev PRIVATE ${ASTIA_TTV0_FONT_OBJECT})
endif ()

if (NOT ASTIA_TTV0_FONT_OBJECT AND NOT ASTIA_TTV0_FONT_SOURCE)
    message(FATAL_ERROR
            "dev: tty font blob was not selected for ARCH=${ARCH} (astiakrn#504)")
endif ()

target_include_directories(dev PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(dev PUBLIC libcore crypto arch_${ARCH} sys hw)
target_link_libraries(dev PRIVATE acpi)
