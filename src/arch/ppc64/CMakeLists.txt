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
            ${ASTIA_KERNEL_SOURCE_DIR}/include)
endif ()
