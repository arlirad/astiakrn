# Boot selection
set(BOOT "virt" CACHE STRING "Target boot: virt, pc")
set_property(CACHE BOOT PROPERTY STRINGS virt pc)

if (ARCH STREQUAL "i686")
    add_subdirectory(i686-pc)
else ()
    add_subdirectory(${BOOT})
endif ()

add_library(boot INTERFACE)
if (ARCH STREQUAL "i686")
    target_link_libraries(boot INTERFACE boot_i686_pc)
else ()
    target_link_libraries(boot INTERFACE boot_${BOOT})
endif ()
