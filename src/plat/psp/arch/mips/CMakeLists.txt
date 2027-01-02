# The font goes through the MIPS assembler for the same reason as in
# src/dev/CMakeLists.txt: an objcopy'd binary object carries no O32 ABI flags.
set(_psp_font_object ${CMAKE_CURRENT_BINARY_DIR}/psp_font.S)
file(WRITE ${_psp_font_object}
        "    .section .rodata\n"
        "    .global astia_psp_font_psf\n"
        "    .type astia_psp_font_psf, @object\n"
        "astia_psp_font_psf:\n"
        "    .incbin \"${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/aex2_font.psf\"\n"
        "    .global astia_psp_font_psf_end\n"
        "astia_psp_font_psf_end:\n")

add_library(plat_mips_psp STATIC
        psp_uart.cpp
        psp_fb.cpp
        ${_psp_font_object}
)
target_include_directories(plat_mips_psp PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

# Pieces only the generic kernel graph needs.
if (ASTIA_MIPS_GENERIC)
    target_sources(plat_mips_psp PRIVATE
            psp_console.cpp
            psp_intc.cpp
            platform.cpp)
    target_include_directories(plat_mips_psp PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/src)
endif ()
