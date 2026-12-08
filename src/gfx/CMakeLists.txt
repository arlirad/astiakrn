set(_gfx_sources
        device.cpp
)

if (ARCH STREQUAL "x86_64")
    list(APPEND _gfx_sources
            i915_cmd.cpp
            i915.cpp)
endif ()

add_library(gfx STATIC ${_gfx_sources})

target_include_directories(gfx PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(gfx PUBLIC libcore mm hw log)
