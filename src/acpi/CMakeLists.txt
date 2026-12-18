if (ARCH STREQUAL "aarch64" OR ARCH STREQUAL "sparc" OR ARCH STREQUAL "sparc64" OR
        ARCH STREQUAL "armv7" OR ARCH STREQUAL "ppc64" OR
        ARCH STREQUAL "ppc" OR ARCH STREQUAL "riscv32" OR
        ARCH STREQUAL "mips" OR ARCH STREQUAL "mips64")
    # No ACPI firmware interface on these ports yet: the generic graph links
    # the stub so acpi-dependent init steps report "unsupported" honestly.
    add_library(acpi STATIC stub.cpp)

    target_include_directories(acpi PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
    )

    return()
endif ()

add_library(acpi_madt STATIC
        madt.cpp
)

target_include_directories(acpi_madt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(acpi_madt PUBLIC libcore)

add_library(acpi STATIC
        tables.cpp
        hpet.cpp
        mcfg.cpp
        aml/core.cpp
        aml/decode.cpp
        aml/eval.cpp
        aml/namespace.cpp
        aml/parse.cpp
        power.cpp
        prt.cpp
        resources.cpp
        init.cpp
)

target_include_directories(acpi PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_include_directories(acpi PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/${ARCH}/platform
)

target_link_libraries(acpi PUBLIC libcore core log hw arch_${ARCH} mm acpi_madt)
