# FAT32 filesystem module (the FAT variant used by an EFI System Partition).

set(ASTIA_FAT_SOURCES
        module_main.cpp
        volume.cpp
        directory.cpp
        file.cpp
        mount.cpp)

set(ASTIA_FAT_LOCAL_HEADERS
        ${CMAKE_CURRENT_SOURCE_DIR}/fat32.hpp
        ${CMAKE_CURRENT_SOURCE_DIR}/directory.hpp)

set(ASTIA_FAT_ABI_HEADERS
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/aio.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/errno.h
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/arch/cpu.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/common.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/cancellation.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/sem.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/spinlock.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/core/task.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/error.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/contracts.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/file.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/filesystem.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/mount.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/namespace.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/open_file.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/search.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/fs/types.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/log.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mapping.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/heap.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/phys_region.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/share.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/mm/shptr.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/module.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/optional.hpp
        ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/span.hpp)

# Coroutine tasks need the resume queue and the host CPU/platform stubs when
# the module sources are linked into a standalone host test binary.
set(ASTIA_FAT_TASK_RUNTIME
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/interrupts_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/platform_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/cpu_relax_host.cpp)

set(ASTIA_FAT_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/fat.km)
set(ASTIA_FAT_OBJECTS)

foreach(_astia_fat_source IN LISTS ASTIA_FAT_SOURCES)
    get_filename_component(_astia_fat_name ${_astia_fat_source} NAME_WE)
    set(_astia_fat_object ${CMAKE_CURRENT_BINARY_DIR}/${_astia_fat_name}.module.o)
    astia_add_module_object(
            OUTPUT ${_astia_fat_object}
            SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/${_astia_fat_source}
            COMPILE_OPTIONS
                    -std=c++20 -O2
                    -ffreestanding -fno-builtin -fno-pic -fno-pie
                    -fno-exceptions -fno-rtti -fno-threadsafe-statics
                    -fno-stack-protector -fno-omit-frame-pointer -mno-red-zone
                    -mcmodel=large -fno-asynchronous-unwind-tables
                    -fno-use-cxa-atexit -mgeneral-regs-only -DASTIA_MODULE_ET_REL=1
                    -Wall -Wextra -Werror -pedantic
                    -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                    -I${CMAKE_CURRENT_SOURCE_DIR}
            DEPENDS ${ASTIA_FAT_ABI_HEADERS}
                    ${ASTIA_FAT_LOCAL_HEADERS}
            COMMENT "Compiling FAT32 module ${_astia_fat_source}")
    list(APPEND ASTIA_FAT_OBJECTS ${_astia_fat_object})
endforeach()

add_custom_command(
        OUTPUT ${ASTIA_FAT_OBJECT}
        COMMAND ${CMAKE_LINKER} -r ${ASTIA_FAT_OBJECTS} -o ${ASTIA_FAT_OBJECT}
        DEPENDS ${ASTIA_FAT_OBJECTS}
        COMMENT "Linking FAT32 loadable module fat.km"
        VERBATIM)

add_custom_target(fat_module ALL DEPENDS ${ASTIA_FAT_OBJECT})

set(ASTIA_FAT_UNIT ${CMAKE_CURRENT_BINARY_DIR}/fat_unit)

astia_add_host_unit(
        OUTPUT ${ASTIA_FAT_UNIT}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/tests/support
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/fat_test.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/volume.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/directory.cpp
                ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/main.cpp
                ${ASTIA_FAT_TASK_RUNTIME}
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/tests/support/test.hpp
                ${ASTIA_FAT_LOCAL_HEADERS}
                ${ASTIA_FAT_ABI_HEADERS})

add_custom_target(fat_unit_target ALL DEPENDS ${ASTIA_FAT_UNIT})

set(ASTIA_FAT_IMAGE_TOOL ${CMAKE_CURRENT_BINARY_DIR}/fat_image_tool)

astia_add_host_unit(
        OUTPUT ${ASTIA_FAT_IMAGE_TOOL}
        COMPILE_OPTIONS
                -std=c++20 -DASTIA_HOST_TEST=1
                -Wall -Wextra -Werror -pedantic
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_ARCH_INCLUDE_DIR}
                -I${ASTIA_KERNEL_SOURCE_DIR}/tests/support
                -I${CMAKE_CURRENT_SOURCE_DIR}
        SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/image_tool.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/volume.cpp
                ${CMAKE_CURRENT_SOURCE_DIR}/directory.cpp
                ${ASTIA_FAT_TASK_RUNTIME}
        DEPENDS ${ASTIA_FAT_LOCAL_HEADERS}
                ${ASTIA_FAT_ABI_HEADERS})

add_custom_target(fat_image_tool_target ALL DEPENDS ${ASTIA_FAT_IMAGE_TOOL})

if(ASTIA_BUILD_TESTS)
    add_test(NAME fat_unit COMMAND ${ASTIA_FAT_UNIT})
    astia_add_test_label(fat_unit "sanitizer-host")

    # A real dosfstools image is the compatibility fixture: mount it, verify a
    # file copied by mtools, write through the module, and let fsck.fat judge
    # the result.
    find_program(ASTIA_MKFS_FAT mkfs.fat)
    find_program(ASTIA_MCOPY mcopy)
    find_program(ASTIA_MMD mmd)
    find_program(ASTIA_FSCK_FAT fsck.fat)

    if(ASTIA_MKFS_FAT AND ASTIA_MCOPY AND ASTIA_MMD AND ASTIA_FSCK_FAT)
        add_test(NAME fat_mkfs_test
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_mkfs_test.sh
                        ${ASTIA_FAT_IMAGE_TOOL}
                        ${CMAKE_CURRENT_BINARY_DIR}/fat-mkfs-test)
        astia_add_test_label(fat_mkfs_test "fat;filesystem;host")
    endif()
endif()

add_custom_target(fat_qemu_probe_smoke
        COMMAND ${CMAKE_COMMAND} -E env
                ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/fat-artifacts
                ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu-load.sh
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
        VERBATIM)

if(ASTIA_BUILD_TESTS AND ASTIA_MODULE_QEMU)
    add_test(NAME fat_qemu_module_load
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu-load.sh)
    set_tests_properties(fat_qemu_module_load
                         PROPERTIES LABELS "module;fat;qemu;deterministic"
                         ENVIRONMENT "ASTIA_TEST_BUILD=${CMAKE_BINARY_DIR};ASTIA_TEST_ARTIFACTS=${CMAKE_CURRENT_BINARY_DIR}/fat-artifacts"
                         FIXTURES_REQUIRED astia-qemu-artifacts
                         RESOURCE_LOCK astia-qemu)
endif()
