if (ARCH STREQUAL "ppc64")
    add_library(arch_ppc64 STATIC
            start.S
            exception.S
            exception.cpp
            freestanding.cpp
            hypercall.cpp
            mmu.cpp
            timer.cpp
    )
    target_include_directories(arch_ppc64 PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${CMAKE_CURRENT_SOURCE_DIR})

    if (ASTIA_PPC64_GENERIC)
        target_sources(arch_ppc64 PRIVATE
                context.S
                page_map.cpp
                generic_support.cpp
                port.cpp
        )
        target_compile_definitions(arch_ppc64 PUBLIC ASTIA_PPC64_GENERIC=1)
    endif ()
endif ()
