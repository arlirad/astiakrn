add_library(gfx STATIC
        device.cpp
        i915_cmd.cpp
        i915.cpp
)

target_include_directories(gfx PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(gfx PUBLIC libcore mm hw log)
