if(NOT DEFINED ARCH)
    set(ARCH "x86_64")
endif()
# Modules are built for one port, exactly like the kernel: the generic include
# root plus the build-selected port overlay.  A module that uses the
# port-owned context classes compiles with both.
set(ASTIA_ARCH_INCLUDE_DIR
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH})

if(NOT COMMAND astia_add_compile_command)
    include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCompile.cmake)
endif()
include(${ASTIA_KERNEL_SOURCE_DIR}/cmake/AstiaCTest.cmake)

# Target-only codegen switches shared by the loadable modules.  The x86_64
# port needs its red-zone and large code model disabled; ARMv7 selects the
# ARM-mode soft-float ABI the kernel and userspace both use.
if(ARCH STREQUAL "x86_64")
    set(ASTIA_MODULE_ARCH_FLAGS -mno-red-zone -mcmodel=large)
elseif(ARCH STREQUAL "armv7")
    set(ASTIA_MODULE_ARCH_FLAGS -march=armv7-a -marm -mfloat-abi=soft)
else()
    set(ASTIA_MODULE_ARCH_FLAGS "")
endif()

find_program(ASTIA_MODULE_QEMU qemu-system-x86_64)
if(ASTIA_BUILD_TESTS AND NOT ASTIA_MODULE_QEMU)
    message(STATUS
            "Astia modules: qemu-system-x86_64 not found; skipping module QEMU tests")
endif()

# Per-module manifests are validated and compiled into the index devd reads
# at runtime; devd itself never parses YAML.
file(GLOB _astia_module_manifests CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/*/module.yaml)
set(_astia_module_dirs ${CMAKE_CURRENT_SOURCE_DIR})

# Modules living in their own repositories contribute their manifests from
# the checkout's parent directory (devd_manifest scans <dir>/*/module.yaml).
if(ASTIAMOD_INTEL8265_DIR)
    # Stage the checkout's manifest under its module name so the index
    # sees intel8265/module.yaml regardless of the repository name.
    set(_astiamod_manifest_root ${CMAKE_BINARY_DIR}/modules/manifests)
    file(MAKE_DIRECTORY ${_astiamod_manifest_root}/intel8265)
    configure_file(${ASTIAMOD_INTEL8265_DIR}/intel8265/module.yaml
            ${_astiamod_manifest_root}/intel8265/module.yaml COPYONLY)
    list(APPEND _astia_module_manifests
            ${ASTIAMOD_INTEL8265_DIR}/intel8265/module.yaml)
    list(APPEND _astia_module_dirs ${_astiamod_manifest_root})
endif()

if(ASTIAMOD_LINUXDRM_DIR)
    # The DRM front end keeps its manifest beside its module directory
    # (astiamod-linuxdrm/linuxdrm/module.yaml).  Stage it under the module
    # name so devd_manifest sees linuxdrm/module.yaml.
    set(_astiamod_manifest_root ${CMAKE_BINARY_DIR}/modules/manifests)
    file(MAKE_DIRECTORY ${_astiamod_manifest_root}/linuxdrm)
    configure_file(${ASTIAMOD_LINUXDRM_DIR}/linuxdrm/module.yaml
            ${_astiamod_manifest_root}/linuxdrm/module.yaml COPYONLY)
    list(APPEND _astia_module_manifests
            ${ASTIAMOD_LINUXDRM_DIR}/linuxdrm/module.yaml)
    list(APPEND _astia_module_dirs ${_astiamod_manifest_root})
endif()

set(_astia_module_dir_args)

foreach(_astia_module_dir IN LISTS _astia_module_dirs)
    list(APPEND _astia_module_dir_args --modules ${_astia_module_dir})
endforeach()

add_custom_command(
        OUTPUT ${CMAKE_BINARY_DIR}/modules/devd.index
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_KERNEL_SOURCE_DIR}/tools/devd_manifest.py
                ${_astia_module_dir_args}
                --output ${CMAKE_BINARY_DIR}/modules/devd.index
        DEPENDS ${_astia_module_manifests}
                ${ASTIA_KERNEL_SOURCE_DIR}/tools/devd_manifest.py
        COMMENT "Generating devd module index")
add_custom_target(devd_index ALL DEPENDS ${CMAKE_BINARY_DIR}/modules/devd.index)

add_subdirectory(tests)
add_subdirectory(devfs)
add_subdirectory(nvme)
add_subdirectory(ahci)
add_subdirectory(virtio-blk)
add_subdirectory(usb)
add_subdirectory(rtl8139)
add_subdirectory(rtl8168)
add_subdirectory(ppp)
add_subdirectory(ps2)
add_subdirectory(ip)
add_subdirectory(udp)
add_subdirectory(tcp)
add_subdirectory(eth)
add_subdirectory(e1000e)
add_subdirectory(ext4)
add_subdirectory(fat32)
# The Intel 8265 Wi-Fi driver lives in its own repository
# (astiamod-intel8265).  Point ASTIAMOD_INTEL8265_DIR at a checkout to
# build it into the wifi module; a sibling checkout is picked up
# automatically.
if(ASTIAMOD_INTEL8265_DIR)
    add_subdirectory(${ASTIAMOD_INTEL8265_DIR} intel8265)
elseif(EXISTS ${CMAKE_SOURCE_DIR}/../astiamod-intel8265/CMakeLists.txt)
    add_subdirectory(${CMAKE_SOURCE_DIR}/../astiamod-intel8265 intel8265)
endif()
# The DRM uAPI front end lives in its own repository (astiamod-linuxdrm).
# Point ASTIAMOD_LINUXDRM_DIR at a checkout to build linuxdrm.km into the
# image; a sibling checkout is picked up automatically.
if(ASTIAMOD_LINUXDRM_DIR)
    add_subdirectory(${ASTIAMOD_LINUXDRM_DIR}/linuxdrm linuxdrm)
elseif(EXISTS ${CMAKE_SOURCE_DIR}/../astiamod-linuxdrm/linuxdrm/CMakeLists.txt)
    add_subdirectory(${CMAKE_SOURCE_DIR}/../astiamod-linuxdrm/linuxdrm linuxdrm)
endif()
add_subdirectory(wifi)

if(ASTIA_BUILD_TESTS)
    add_custom_target(astia_module_test_binaries)
    add_dependencies(astia_module_test_binaries
            astia_typed_contract_layout_target
            astia_typed_module
            astia_typed_header_alone
            astia_arch_context_module
            nvme_teardown_target
            ahci_unit_target
            ahci_submit_target
            ahci_module
            nvme_start_target
            nvme_async_target
            virtio_blk_unit_target
            wifi_unit_target
            wifi_wpa2_unit_target
            rtl8188cu_chip_unit_target
            rtl8188cu_firmware_unit_target
            rtl8188cu_loader_unit_target
            rtl8188cu_mac_init_unit_target
            rtl8188cu_phy_init_unit_target
            rtl8188cu_efuse_unit_target
            rtl8188cu_usb_data_unit_target
            virtio_blk_teardown_target
            virtio_blk_start_target
            virtio_blk_async_error_target
            usb_unit_target
            usb_enumeration_unit_target
            usb_dma_unit_target
            usb_mmio_width_unit_target
            usb_ehci_unit_target
            usb_musb_unit_target
            usb_ohci_unit_target
            usb_ohci_transfer_unit_target
            usb_uhci_unit_target
            rtl8139_unit_target
            rtl8139_teardown_target
            rtl8139_start_target
            rtl8168_unit_target
            rtl8168_start_target
            rtl8168_module
            e1000e_unit_target
            e1000e_start_target
            e1000e_module
            ps2_controller_unit_target
            ps2_scancode_unit_target
            ps2_keyboard_unit_target
            ps2_mouse_unit_target
            ps2_module
            pci_bar_ownership_conformance_target
            ip_unit_target
            udp_unit_target
            tcp_unit_target
            ext4_unit_target
            ext4_disk_unit_target
            ext4_extent_unit_target
            ext4_dir_unit_target
            ext4_journal_unit_target
            fat_unit_target
            fat_image_tool_target
            eth_unit_target
            ppp_unit_target
            ppp_link_unit_target
            ppp_control_unit_target
            ppp_device_unit_target
            ppp_tty_unit_target
            ppp_module)

    if(TARGET intel8265_unit_target)
        add_dependencies(astia_module_test_binaries
                intel8265_unit_target
                intel8265_transport_unit_target
                intel8265_firmware_loader_unit_target
                intel8265_rx_unit_target
                intel8265_tx_unit_target
                intel8265_alive_unit_target
                intel8265_mvm_unit_target)
    endif()

    if(TARGET linuxdrm_unit_target)
        add_dependencies(astia_module_test_binaries linuxdrm_unit_target)
    endif()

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
