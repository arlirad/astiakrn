add_library(libcore STATIC
        assert.cpp
        memory.cpp
        string.cpp
)

target_include_directories(libcore PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

add_library(libcore_freestanding STATIC
        cxxabi.cpp
)

target_include_directories(libcore_freestanding PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
