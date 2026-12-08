add_library(mm STATIC
        address_space.cpp
        frame_allocator.cpp
        heap/api.cpp
        heap/large.cpp
        heap/slab_allocator.cpp
        new.cpp
        placement_new.cpp
        phys_region.cpp
        pinned_buffer.cpp
        iovec.cpp
        dma_buffer.cpp
        init.cpp
)

target_include_directories(mm PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

# mm is designed to be replaceable; keep minimal deps
target_link_libraries(mm PUBLIC libcore)
