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

# External module repositories keep module.yaml at the repository root (with
# the wrapper CMakeLists.txt beside it); legacy <repo>/<module>/module.yaml
# layouts remain supported.  Checkouts may be listed in
# ASTIA_EXTERNAL_MODULE_REPOS, passed through an ASTIAMOD_<name>_DIR cache
# variable, or sit beside the kernel checkout as ../astiamod-* siblings; every
# discovered module is staged into the devd manifest index and built as a
# loadable module.
set(_astia_external_module_repos ${ASTIA_EXTERNAL_MODULE_REPOS})

get_cmake_property(_astia_cmake_variables VARIABLES)
foreach(_astia_variable IN LISTS _astia_cmake_variables)
    if(_astia_variable MATCHES "^ASTIAMOD_.*_DIR$")
        if(NOT "${${_astia_variable}}" STREQUAL "")
            list(APPEND _astia_external_module_repos "${${_astia_variable}}")
        endif()
    endif()
endforeach()

file(GLOB _astia_sibling_module_repos LIST_DIRECTORIES true
        "${CMAKE_SOURCE_DIR}/../astiamod-*")
list(APPEND _astia_external_module_repos ${_astia_sibling_module_repos})

set(_astia_external_repo_paths)
foreach(_astia_repo IN LISTS _astia_external_module_repos)
    if(NOT IS_DIRECTORY "${_astia_repo}")
        message(WARNING
                "Astia: external module repository not found: ${_astia_repo}")
        continue()
    endif()
    get_filename_component(_astia_repo_abs "${_astia_repo}" ABSOLUTE)
    list(APPEND _astia_external_repo_paths "${_astia_repo_abs}")
endforeach()
list(REMOVE_DUPLICATES _astia_external_repo_paths)
list(SORT _astia_external_repo_paths)

function(_astia_manifest_module_name manifest out_var)
    file(STRINGS "${manifest}" _astia_name_lines REGEX "^name:[ \t]*")
    if(NOT _astia_name_lines)
        message(FATAL_ERROR
                "Astia: module manifest has no name: ${manifest}")
    endif()
    list(GET _astia_name_lines 0 _astia_name_line)
    string(REGEX REPLACE "^name:[ \t]*" "" _astia_name "${_astia_name_line}")
    string(REGEX REPLACE "[ \t]*#.*$" "" _astia_name "${_astia_name}")
    string(STRIP "${_astia_name}" _astia_name)
    string(REGEX REPLACE "^['\"]|['\"]$" "" _astia_name "${_astia_name}")
    if(_astia_name STREQUAL "")
        message(FATAL_ERROR
                "Astia: module manifest has an empty name: ${manifest}")
    endif()
    set(${out_var} "${_astia_name}" PARENT_SCOPE)
endfunction()

set(_astia_external_module_dirs)
foreach(_astia_repo IN LISTS _astia_external_repo_paths)
    if(EXISTS "${_astia_repo}/module.yaml" AND
       EXISTS "${_astia_repo}/CMakeLists.txt")
        list(APPEND _astia_external_module_dirs "${_astia_repo}")
        continue()
    endif()
    file(GLOB _astia_repo_manifests "${_astia_repo}/*/module.yaml")
    foreach(_astia_manifest IN LISTS _astia_repo_manifests)
        get_filename_component(_astia_module_dir "${_astia_manifest}" DIRECTORY)
        if(EXISTS "${_astia_module_dir}/CMakeLists.txt")
            list(APPEND _astia_external_module_dirs "${_astia_module_dir}")
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES _astia_external_module_dirs)
list(SORT _astia_external_module_dirs)

set(_astia_external_manifest_root ${CMAKE_BINARY_DIR}/modules/manifests)
file(REMOVE_RECURSE "${_astia_external_manifest_root}")
if(_astia_external_module_dirs)
    file(MAKE_DIRECTORY "${_astia_external_manifest_root}")
    list(APPEND _astia_module_dirs "${_astia_external_manifest_root}")
endif()

set(_astia_external_module_bin_dirs)
set(_astia_external_module_names)
foreach(_astia_module_dir IN LISTS _astia_external_module_dirs)
    set(_astia_module_manifest "${_astia_module_dir}/module.yaml")
    _astia_manifest_module_name("${_astia_module_manifest}" _astia_module)

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_astia_module}")
        message(FATAL_ERROR
                "Astia: external module '${_astia_module}' collides with an in-tree module")
    endif()
    list(FIND _astia_external_module_names "${_astia_module}" _astia_duplicate)
    if(NOT _astia_duplicate EQUAL -1)
        message(FATAL_ERROR
                "Astia: duplicate external module '${_astia_module}'")
    endif()
    list(APPEND _astia_external_module_names "${_astia_module}")

    file(MAKE_DIRECTORY
            "${_astia_external_manifest_root}/${_astia_module}")
    configure_file("${_astia_module_manifest}"
            "${_astia_external_manifest_root}/${_astia_module}/module.yaml"
            COPYONLY)
    list(APPEND _astia_module_manifests "${_astia_module_manifest}")

    set(_astia_module_bin_dir
            "${CMAKE_CURRENT_BINARY_DIR}/${_astia_module}")
    add_subdirectory("${_astia_module_dir}" "${_astia_module_bin_dir}")
    list(APPEND _astia_external_module_bin_dirs "${_astia_module_bin_dir}")
endforeach()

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
add_subdirectory(wifi)

function(_astia_collect_directory_targets directory out_var)
    set(_astia_pending "${directory}")
    set(_astia_targets)
    while(_astia_pending)
        list(POP_FRONT _astia_pending _astia_dir)
        get_property(_astia_dir_targets DIRECTORY "${_astia_dir}"
                PROPERTY BUILDSYSTEM_TARGETS)
        if(_astia_dir_targets)
            foreach(_astia_target IN LISTS _astia_dir_targets)
                # include(CTest) in an external module adds dashboard targets
                # (Experimental*, Nightly*, Continuous*) whose scripts are not
                # meant to be built as test binaries.
                if(_astia_target MATCHES "^(Experimental|Nightly|Continuous)([A-Z]|$)")
                    continue()
                endif()
                list(APPEND _astia_targets "${_astia_target}")
            endforeach()
        endif()
        get_property(_astia_subdirs DIRECTORY "${_astia_dir}"
                PROPERTY SUBDIRECTORIES)
        if(_astia_subdirs)
            list(APPEND _astia_pending ${_astia_subdirs})
        endif()
    endwhile()
    set(${out_var} "${_astia_targets}" PARENT_SCOPE)
endfunction()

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
            ppp_session_unit_target
            ppp_module)

    foreach(_astia_module_bin_dir IN LISTS _astia_external_module_bin_dirs)
        _astia_collect_directory_targets("${_astia_module_bin_dir}"
                _astia_external_targets)
        if(_astia_external_targets)
            add_dependencies(astia_module_test_binaries
                    ${_astia_external_targets})
        endif()
    endforeach()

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
