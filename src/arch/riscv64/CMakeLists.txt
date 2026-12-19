add_library(arch_riscv64 STATIC
        start.S
        exception.S
        context.S
        context.cpp
        cpu.cpp
        page_map.cpp
        pci_intx.cpp
        plic.cpp
        port.cpp
        sbi.cpp
        signal.cpp
        smp.cpp
        smp_entry.S
        support.cpp
        timer.cpp
)

target_include_directories(arch_riscv64 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

if (ASTIA_RISCV64_GENERIC)
    target_compile_definitions(arch_riscv64 PRIVATE ASTIA_RISCV64_GENERIC=1)
endif ()
