add_library(input STATIC
        device.cpp
        keymap.cpp
        event_device.cpp
)

target_include_directories(input PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(input PUBLIC libcore util dev fs)
