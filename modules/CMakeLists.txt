if(NOT DEFINED ARCH)
    set(ARCH "x86_64")
endif()
# Modules are built for one port, exactly like the kernel: the generic include
# root plus the build-selected port overlay.  A module that uses the
# port-owned context classes compiles with both.
set(ASTIA_ARCH_INCLUDE_DIR
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH})

include(${CMAKE_SOURCE_DIR}/cmake/AstiaCompile.cmake)

if(ASTIA_BUILD_TESTS)
    add_test(NAME astia_custom_command_depfiles
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_SOURCE_DIR}/tools/check_custom_command_depfiles.py
                    ${CMAKE_CURRENT_SOURCE_DIR})
    astia_add_test_label(astia_custom_command_depfiles "build;deterministic")
    add_test(NAME astia_custom_command_depfiles_self_test
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_SOURCE_DIR}/tools/check_custom_command_depfiles.py
                    --self-test)
    astia_add_test_label(astia_custom_command_depfiles_self_test
            "build;deterministic")
endif()

add_subdirectory(tests)
add_subdirectory(devfs)
add_subdirectory(nvme)
add_subdirectory(virtio-blk)
add_subdirectory(usb)
add_subdirectory(rtl8139)
add_subdirectory(ps2-keyboard)
add_subdirectory(ip)
add_subdirectory(udp)
add_subdirectory(tcp)
add_subdirectory(eth)
add_subdirectory(ext4)
