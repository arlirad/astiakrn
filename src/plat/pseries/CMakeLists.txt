# pseries platform support: PAPR hypercalls, the hvterm console and the
# shared NS16550 fallback.
add_library(plat_pseries STATIC
        hcall.cpp
        console.cpp
        platform.cpp
)

target_include_directories(plat_pseries PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

if (ASTIA_PPC64_GENERIC)
    target_sources(plat_pseries PRIVATE generic_console.cpp)
    target_compile_definitions(plat_pseries PUBLIC ASTIA_PPC64_GENERIC=1)
endif ()
