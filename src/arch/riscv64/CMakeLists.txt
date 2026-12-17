add_library(arch_riscv64 STATIC
        start.S
        exception.S
        context.S
        context.cpp
        cpu.cpp
        page_map.cpp
        plic.cpp
        port.cpp
        sbi.cpp
        signal.cpp
        support.cpp
        timer.cpp
)

target_include_directories(arch_riscv64 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
