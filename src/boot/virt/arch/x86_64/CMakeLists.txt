add_library(boot_virt STATIC
        boot.S
        efi.S
        efi.cpp
        pvh.cpp
        multiboot2.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/init.cpp
        init.cpp
)

target_include_directories(boot_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(boot_virt PUBLIC libcore mm)
