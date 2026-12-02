if(NOT DEFINED ARCH)
    set(ARCH "x86_64")
endif()
# Modules are built for one port, exactly like the kernel: the generic include
# root plus the build-selected port overlay.  A module that uses the
# port-owned context classes compiles with both.
set(ASTIA_ARCH_INCLUDE_DIR
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH})

include(${CMAKE_SOURCE_DIR}/cmake/AstiaCompile.cmake)
include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)

find_program(ASTIA_MODULE_QEMU qemu-system-x86_64)
if(ASTIA_BUILD_TESTS AND NOT ASTIA_MODULE_QEMU)
    message(STATUS
            "Astia modules: qemu-system-x86_64 not found; skipping module QEMU tests")
endif()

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

if(ASTIA_BUILD_TESTS)
    add_custom_target(astia_module_test_binaries)
    add_dependencies(astia_module_test_binaries
            astia_typed_contract_layout_target
            astia_typed_module
            astia_typed_header_alone
            astia_arch_context_module
            nvme_teardown_target
            nvme_start_target
            nvme_async_target
            virtio_blk_unit_target
            virtio_blk_teardown_target
            virtio_blk_start_target
            virtio_blk_async_error_target
            usb_unit_target
            usb_enumeration_unit_target
            usb_dma_unit_target
            usb_mmio_width_unit_target
            rtl8139_unit_target
            rtl8139_teardown_target
            rtl8139_start_target
            ps2_controller_unit_target
            ps2_scancode_unit_target
            ps2_keyboard_unit_target
            ps2_keyboard_module
            pci_bar_ownership_conformance_target
            ip_unit_target
            udp_unit_target
            tcp_unit_target
            ext4_unit_target
            ext4_disk_unit_target
            ext4_extent_unit_target
            ext4_dir_unit_target
            ext4_journal_unit_target
            eth_unit_target)

    astia_count_registered_tests(ASTIA_MODULES_TEST_COUNT
            "${CMAKE_CURRENT_SOURCE_DIR}")
    message(STATUS "Astia modules: ${ASTIA_MODULES_TEST_COUNT} test(s) registered")
    if(NOT CMAKE_TESTING_ENABLED OR ASTIA_MODULES_TEST_COUNT EQUAL 0)
        message(FATAL_ERROR
                "modules registered no CTest tests "
                "(${ASTIA_MODULES_TEST_COUNT} defined, testing "
                "${CMAKE_TESTING_ENABLED}).  enable_testing() must be called "
                "before add_subdirectory(modules), otherwise every add_test() "
                "under modules/ is dropped from standalone ctest.")
    endif()
endif()
