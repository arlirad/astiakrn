# Platform selection - can extend to more platforms
set(PLATFORM "virt" CACHE STRING "Target platform: virt, pc")
set_property(CACHE PLATFORM PROPERTY STRINGS virt pc)

# Both x86-64 platform libraries are compiled so every platform source has a
# compile_commands entry: the clang-tidy job analyses one configuration, and a
# source that only exists under the other platform would otherwise have no
# entry there.  Only plat_${PLATFORM} is linked into the kernel.
if (ARCH STREQUAL "i686")
    add_subdirectory(i686-pc)
elseif (ARCH STREQUAL "x86_64")
    add_subdirectory(virt)
    add_subdirectory(pc)
else ()
    add_subdirectory(${PLATFORM})
endif ()

add_library(plat INTERFACE)
if (ARCH STREQUAL "i686")
    target_link_libraries(plat INTERFACE plat_i686_pc)
else ()
    target_link_libraries(plat INTERFACE plat_${PLATFORM})
endif ()
