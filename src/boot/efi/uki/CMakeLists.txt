# Astia UEFI (UKI) boot stub.
#
# The stub is a PE32+ EFI application built with the host clang's Windows
# target: EFI uses the Microsoft x64 ABI and COFF objects.  It runs against
# firmware services rather than the kernel's freestanding runtime, so the
# kernel's CMAKE_CXX_FLAGS (higher-half -mcmodel=kernel, -fno-pie) must not
# leak into it.
#
# After linking, the kernel ELF and the initrd are appended as .astia and
# .initrd sections.  The loader finds them by name in its own loaded image;
# the names are ours, not the systemd UKI ones (.linux), because this stub
# is the only consumer.

if (NOT ARCH STREQUAL "x86_64")
    message(STATUS "astia: UKI stub is built for x86_64 only (ARCH=${ARCH})")
    return()
endif ()

find_program(ASTIA_UKI_CLANG NAMES clang NO_CACHE)
find_program(ASTIA_UKI_LLD_LINK NAMES lld-link NO_CACHE)
find_program(ASTIA_UKI_OBJCOPY NAMES llvm-objcopy NO_CACHE)
if (NOT ASTIA_UKI_CLANG OR NOT ASTIA_UKI_LLD_LINK OR NOT ASTIA_UKI_OBJCOPY)
    message(STATUS "astia: clang/lld-link/llvm-objcopy not found; skipping the UKI stub")
    return()
endif ()

set(CMAKE_CXX_FLAGS "")

# Clang 18 computes a Windows data layout for the uefi triple in the
# frontend but an ELF one in the backend, so that triple does not compile
# there.  The Windows triple produces the same COFF objects and ABI.
set(ASTIA_UKI_TARGET "x86_64-unknown-windows")
set(ASTIA_UKI_LINKED "${CMAKE_CURRENT_BINARY_DIR}/astia-uki-base.efi")
set(ASTIA_UKI_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/astia-uki.efi")

# A real target (rather than only add_custom_command) keeps the sources in
# compile_commands.json, so the changed-lines clang-tidy job can analyse them.
add_library(astia_uki_stub OBJECT
        loader.cpp
        kernel_image.cpp
        main.cpp
        memory_map.cpp
        pe.cpp
        runtime.cpp
        serial.cpp)
target_compile_options(astia_uki_stub PRIVATE
        --target=${ASTIA_UKI_TARGET}
        -std=c++20
        -ffreestanding
        -fno-builtin
        -fno-exceptions
        -fno-rtti
        -fno-stack-protector
        -fno-omit-frame-pointer
        -mno-red-zone
        -mno-stack-arg-probe
        -O2
        -Wall
        -Wextra
        -Werror
        -pedantic)
target_include_directories(astia_uki_stub PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

add_custom_command(
        OUTPUT ${ASTIA_UKI_LINKED}
        COMMAND ${ASTIA_UKI_LLD_LINK}
                /subsystem:efi_application
                /entry:efi_main
                /nodefaultlib
                /machine:x64
                $<TARGET_OBJECTS:astia_uki_stub>
                /out:${ASTIA_UKI_LINKED}
        DEPENDS astia_uki_stub $<TARGET_OBJECTS:astia_uki_stub>
        COMMENT "Linking Astia UKI stub (${ASTIA_UKI_TARGET})"
        COMMAND_EXPAND_LISTS
        VERBATIM
)

# The payload sections need a kernel image and an initrd.  A real-hardware
# image points ASTIA_UKI_INITRD at an initrd with /sbin/init; otherwise the
# test fixture is used when available, and an empty file keeps the section
# present for a kernel that boots without a ramdisk.
set(ASTIA_UKI_INITRD "${CMAKE_CURRENT_BINARY_DIR}/empty.initrd")
file(WRITE "${ASTIA_UKI_INITRD}" "")
set(ASTIA_UKI_INITRD_OVERRIDE "" CACHE FILEPATH
        "Initrd to embed into the UKI image instead of the test fixture")

if (TARGET astiakrn)
    set(ASTIA_UKI_KERNEL "$<TARGET_FILE:astiakrn>")
    set(ASTIA_UKI_KERNEL_TARGET astiakrn)
else ()
    message(STATUS "astia: no kernel target; UKI stub will not boot")
    set(ASTIA_UKI_KERNEL "")
    set(ASTIA_UKI_KERNEL_TARGET "")
endif ()

if (ASTIA_UKI_INITRD_OVERRIDE)
    set(ASTIA_UKI_INITRD "${ASTIA_UKI_INITRD_OVERRIDE}")
    set(ASTIA_UKI_INITRD_TARGET "")
elseif (TARGET astia_boot_initrd_zstd)
    # The kernel detects the container from its magic and decompresses the
    # archive, so the image carries the compressed initrd.
    set(ASTIA_UKI_INITRD "${ASTIA_TEST_FIXTURES_DIR}/boot_initrd.cpio.zst")
    if(NOT EXISTS "${ASTIA_TEST_FIXTURES_DIR}")
        message(FATAL_ERROR
                "Astia: UKI initrd fixture directory not found: "
                "${ASTIA_TEST_FIXTURES_DIR} (expected ${ASTIA_UKI_INITRD} "
                "from target astia_boot_initrd_zstd)")
    endif()
    set(ASTIA_UKI_INITRD_TARGET astia_boot_initrd_zstd)
else ()
    set(ASTIA_UKI_INITRD_TARGET "")
endif ()

set(ASTIA_UKI_DEPENDS ${ASTIA_UKI_LINKED})
if (ASTIA_UKI_KERNEL_TARGET)
    list(APPEND ASTIA_UKI_DEPENDS ${ASTIA_UKI_KERNEL_TARGET})
endif ()
if (ASTIA_UKI_INITRD_TARGET)
    list(APPEND ASTIA_UKI_DEPENDS ${ASTIA_UKI_INITRD_TARGET})
endif ()

if (ASTIA_UKI_KERNEL)
    add_custom_command(
            OUTPUT ${ASTIA_UKI_OUTPUT}
            COMMAND ${ASTIA_UKI_OBJCOPY}
                    --add-section .astia=${ASTIA_UKI_KERNEL}
                    --add-section .initrd=${ASTIA_UKI_INITRD}
                    --set-section-flags .astia=contents,alloc,load,readonly,data
                    --set-section-flags .initrd=contents,alloc,load,readonly,data
                    ${ASTIA_UKI_LINKED} ${ASTIA_UKI_OUTPUT}
            DEPENDS ${ASTIA_UKI_DEPENDS}
            COMMENT "Embedding kernel and initrd into the UKI image"
            COMMAND_EXPAND_LISTS
            VERBATIM
    )

    add_custom_target(astia_uki ALL DEPENDS ${ASTIA_UKI_OUTPUT})
endif ()

# Boot the stub under OVMF.  Registered only where the firmware, QEMU and
# mtools are all present; elsewhere the target still builds.
if (ASTIA_BUILD_TESTS AND TARGET astia_uki)
    find_program(ASTIA_UKI_QEMU NAMES qemu-system-x86_64)
    find_program(ASTIA_UKI_MCOPY NAMES mcopy)
    set(ASTIA_UKI_OVMF_CODE "/usr/share/ovmf/x64/OVMF_CODE.4m.fd" CACHE FILEPATH
            "OVMF firmware image used by the UKI EFI boot test")
    if (ASTIA_UKI_QEMU AND ASTIA_UKI_MCOPY AND EXISTS "${ASTIA_UKI_OVMF_CODE}")
        add_test(NAME astia_uki_efi_boot
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/run-qemu.sh ${ASTIA_UKI_OUTPUT})
        set_tests_properties(astia_uki_efi_boot PROPERTIES
                LABELS "qemu;efi"
                TIMEOUT 180)
    endif ()
endif ()
