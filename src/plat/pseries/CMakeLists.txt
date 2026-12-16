add_library(plat_pseries STATIC
        hcall.cpp
        console.cpp
)

target_include_directories(plat_pseries PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
