add_library(arch_mips STATIC
        start.S
        exception.S
        context.S
        timer.cpp
        support.cpp
        port.cpp
        page_map.cpp
        interrupts.cpp
        tls.cpp
        signal.cpp
)
target_include_directories(arch_mips PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
target_include_directories(arch_mips PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
