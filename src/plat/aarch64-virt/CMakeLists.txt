add_library(plat_aarch64_virt STATIC
        arch/aarch64/psci.cpp
        platform.cpp
)

target_include_directories(plat_aarch64_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/aarch64
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
