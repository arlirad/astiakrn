# pseries platform support: PAPR hypercalls, the hvterm console and the
# shared NS16550 fallback.  The hypercall interface and the hvterm console
# that speaks it are ppc64 architecture glue, so they live under arch/ppc64.
add_library(plat_pseries STATIC
        arch/ppc64/hcall.cpp
        arch/ppc64/console.cpp
        platform.cpp
)

target_include_directories(plat_pseries PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/ppc64
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

if (ASTIA_PPC64_GENERIC)
    target_sources(plat_pseries PRIVATE generic_console.cpp)
    target_compile_definitions(plat_pseries PUBLIC ASTIA_PPC64_GENERIC=1)
endif ()
