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
        chr/pseudo_register.cpp
        chr/tty/uart16550.cpp
        debug_exit.cpp
        init.cpp
        pci_irq.cpp
)

# The font blob becomes an object through the target assembler.  objcopy's
# output carries no target e_flags, so a hard-float target rejects it as a
# soft-float object; the assembler emits a matching object for every port.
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

target_include_directories(dev PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(dev PUBLIC libcore crypto arch_${ARCH} sys hw)
target_link_libraries(dev PRIVATE acpi)
