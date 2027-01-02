# Host-side unit tests. Unlike everything else in the tree these build with the
# *system* toolchain and link against the host C library, so undo the
# freestanding compile/link settings inherited from the parent directory.
set(CMAKE_CXX_FLAGS "-Wall -Wextra")
set(CMAKE_C_FLAGS "-Wall -Wextra")
set_property(DIRECTORY PROPERTY LINK_OPTIONS "")
option(ASTIA_CROSS_USERSPACE "Use the Clang Astia sysroot for init_libc" OFF)
if(EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/../kernel")
    set(ASTIA_SOURCE_TREE_ROOT "${ASTIA_KERNEL_SOURCE_DIR}/..")
else()
    set(ASTIA_SOURCE_TREE_ROOT "${ASTIA_KERNEL_SOURCE_DIR}")
endif()
include("${ASTIA_CMAKE_DIR}/AstiaCTest.cmake")
include("${ASTIA_CMAKE_DIR}/port-qemu.cmake")

# The test allocation shim deliberately returns null to exercise the kernel's
# out-of-memory paths.  That violates operator new's nonnull contract on
# purpose, so keep UBSan's nonnull-attribute check out of the shim (clang-18
# does not honour the function attribute there).
set_source_files_properties(support/freestanding_new.cpp PROPERTIES
        COMPILE_OPTIONS "-fno-sanitize=nonnull-attribute")

# Fixture images and helper programs are built by add_custom_command rather
# than a compiler target, so CMake cannot see their include graph.  Route
# every compile through the shared wrapper: it appends
# -MMD -MF <output>.d -MT <output> and declares DEPFILE, so a header edit
# invalidates the fixture instead of leaving a stale test image behind.
if(NOT COMMAND astia_add_compile_command)
    include("${ASTIA_CMAKE_DIR}/AstiaCompile.cmake")
endif()

if(EXISTS "${ASTIA_SOURCE_TREE_ROOT}/docs/manifest.json")
add_test(NAME astia_man_generator_layout
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/man/test_syscall_layout.py)
set_tests_properties(astia_man_generator_layout PROPERTIES
        LABELS "docs;deterministic")
add_test(NAME astia_syscall_abi_migration
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/man/test_syscall_layout.py --abi-only)
set_tests_properties(astia_syscall_abi_migration PROPERTIES
        LABELS "docs;abi;deterministic")
add_test(NAME astia_man_generator_unit
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/man/test_generate.py)
set_tests_properties(astia_man_generator_unit PROPERTIES
        LABELS "docs;deterministic")

endif()

# A filesystem source that no target compiles is invisible to every other
# check: it builds, tests pass, and a fix lands in dead code.  Keep the
# orphaned-source check next to the other repository-wide guards.
add_test(NAME astia_filesystem_sources_are_built
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/check_filesystem_sources.py)
set_tests_properties(astia_filesystem_sources_are_built PROPERTIES
        LABELS "build;deterministic")
add_test(NAME astia_filesystem_sources_guard_unit
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/test_check_filesystem_sources.py)
set_tests_properties(astia_filesystem_sources_guard_unit PROPERTIES
        LABELS "build;deterministic")

# Module manifests are the only source of the devd device index, so a broken
# one must fail here rather than at runtime on a device nobody tested.
add_test(NAME astia_devd_manifests_validate
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/devd_manifest.py
                --modules ${ASTIA_KERNEL_SOURCE_DIR}/modules --check)
set_tests_properties(astia_devd_manifests_validate PROPERTIES
        LABELS "build;deterministic")
add_test(NAME astia_devd_manifest_guard_unit
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/test_devd_manifest.py)
set_tests_properties(astia_devd_manifest_guard_unit PROPERTIES
        LABELS "build;deterministic")

# The depfile guard registers here, not in modules/, because this directory is
# processed after the top-level enable_testing(); add_test in modules/ runs
# before it and never reaches CTest.  The ordering itself is tracked in #37.
add_test(NAME astia_custom_command_depfiles
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/check_custom_command_depfiles.py
                ${ASTIA_KERNEL_SOURCE_DIR})
set_tests_properties(astia_custom_command_depfiles PROPERTIES
        LABELS "build;deterministic")
add_test(NAME astia_custom_command_depfiles_self_test
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/check_custom_command_depfiles.py
                --self-test)
set_tests_properties(astia_custom_command_depfiles_self_test PROPERTIES
        LABELS "build;deterministic")

# A test that writes build output into the source tree leaves build-* behind
# and hides real changes from git status.  The guard is the primary protection;
# .gitignore covers artifacts created before this check existed.
add_test(NAME astia_source_tree_clean
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/check_clean_source_tree.py
                --root ${ASTIA_SOURCE_TREE_ROOT})
set_tests_properties(astia_source_tree_clean PROPERTIES
        LABELS "build;deterministic")
add_test(NAME astia_source_tree_clean_guard_unit
        COMMAND ${Python3_EXECUTABLE}
                ${ASTIA_SOURCE_TREE_ROOT}/tools/check_clean_source_tree.py
                --self-test)
set_tests_properties(astia_source_tree_clean_guard_unit PROPERTIES
        LABELS "build;deterministic")

find_package(Threads REQUIRED)
find_program(ASTIA_OBJDUMP NAMES llvm-objdump objdump REQUIRED)

# Fail at configure time with an actionable diagnostic instead of registering
# ELF tests that cannot be built later.
find_program(ASTIA_XXD xxd REQUIRED)
find_program(ASTIA_CPIO cpio REQUIRED)
find_program(ASTIA_GZIP gzip REQUIRED)
find_program(ASTIA_ZSTD zstd REQUIRED)

find_program(ASTIA_SETARCH setarch)
if (NOT ASTIA_SETARCH)
    message(FATAL_ERROR
            "setarch is required to run fixed-arena host tests with ASLR disabled")
endif ()
execute_process(
        COMMAND ${ASTIA_SETARCH} -R ${CMAKE_COMMAND} -E true
        RESULT_VARIABLE ASTIA_SETARCH_RESULT
        OUTPUT_QUIET ERROR_QUIET)
if (NOT ASTIA_SETARCH_RESULT EQUAL 0)
    message(FATAL_ERROR
            "setarch -R is unavailable; fixed-arena host tests require ASLR disabled")
endif ()
set(ASTIA_ARENA_TEST_LAUNCHER ${ASTIA_SETARCH} -R)

add_library(astia_test_support STATIC
        support/main.cpp
        support/di_host.cpp
        support/arena.cpp
        support/cpu_relax_host.cpp
        support/interrupts_host.cpp
        support/platform_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/request_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        # arch layout constants referenced by inline kernel headers (e.g.
        # kernel_span_ok's kernel_base) that tests include.
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
        support/task_runtime_host.cpp
)
set_source_files_properties(support/main.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-threadsafe-statics")
set_source_files_properties(
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        PROPERTIES COMPILE_DEFINITIONS ASTIA_HOST_TEST=1)
set_source_files_properties(
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/request_queue.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-sanitize=vptr")
astia_apply_host_sanitizers(astia_test_support)
target_include_directories(astia_test_support PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/support
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

# The real kernel sources are compiled straight into the test binaries, so the
# tests exercise shipping code rather than copies.
set(_astia_test_includes

# The 32-bit userspace ABI marker (<astia/api/aio.h>): fixtures compiled by
# direct compiler invocations do not inherit add_compile_definitions, so
# every such command appends this list.
set(ASTIA_API_WIDTH_FLAGS "")
if (CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(ASTIA_API_WIDTH_FLAGS -DASTIA_API_32BIT)
endif ()
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/lib
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf
        ${ASTIA_KERNEL_SOURCE_DIR}/src/initrd
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/syscalls/thread
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/aio
        ${ASTIA_KERNEL_SOURCE_DIR}/src
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/x86_64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/boot
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/cpu
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/irq
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/pci
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/platform
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/debug
)

set(ASTIA_HEAP_SOURCES
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/heap/api.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/heap/large.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/heap/slab_allocator.cpp
)

add_library(astia_host_file_runtime OBJECT
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs.cpp)
target_include_directories(astia_host_file_runtime PRIVATE ${_astia_test_includes})
target_compile_options(astia_host_file_runtime PRIVATE
        -fno-pie -fno-rtti -ffunction-sections -fdata-sections -fno-sanitize=all)

# Shared generated fixtures need exactly one producer: the Makefile generator
# copies a custom command's recipe into every consumer's build.make, so a file
# listed in several targets' DEPENDS is built once per target and races under
# -j. Register the output and have consumers depend on the target instead.
function(astia_add_fixture_producer target output)
    add_custom_target(${target} DEPENDS ${output})
    set_property(GLOBAL PROPERTY "ASTIA_FIXTURE_PRODUCER_${output}" ${target})
endfunction()

function(astia_fixture_dep out_var output)
    get_property(_producer GLOBAL PROPERTY "ASTIA_FIXTURE_PRODUCER_${output}")
    if (_producer)
        set(${out_var} ${_producer} PARENT_SCOPE)
    else ()
        set(${out_var} ${output} PARENT_SCOPE)
    endif ()
endfunction()

function(astia_register_embed_dependencies target)
    foreach (_source IN LISTS ARGN)
        get_property(_producer GLOBAL PROPERTY "ASTIA_EMBED_PRODUCER_${_source}")
        if (_producer)
            add_dependencies(${target} ${_producer})
        endif ()
    endforeach ()
endfunction()

function(astia_add_host_test name)
    add_executable(${name} ${ARGN} support/freestanding_new.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/file.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/mount.cpp)
    set_target_properties(${name} PROPERTIES LINK_OPTIONS "")
    astia_register_embed_dependencies(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE c astia_test_support)
    target_include_directories(${name} PRIVATE ${_astia_test_includes})
    target_compile_options(${name} PRIVATE -fno-threadsafe-statics)
    # Host tests link no log backend; unix_control.cpp keeps its SCM_RIGHTS
    # diagnostic predicate but compiles out the warning (see the source).
    target_compile_definitions(${name} PRIVATE ASTIA_UNIX_CONTROL_NO_LOG=1)
    astia_apply_host_sanitizers(${name})
    if (ASTIA_HOST_TEST_LAUNCHER)
        add_test(NAME ${name} COMMAND ${ASTIA_HOST_TEST_LAUNCHER}
                $<TARGET_FILE:${name}>)
    else ()
        add_test(NAME ${name} COMMAND ${name})
    endif ()
    astia_add_test_label(${name} "sanitizer-host")
endfunction()

# Fixed-arena host tests map a fake "RAM" window at 0x08000000 with
# MAP_FIXED_NOREPLACE. Linux randomizes brk by up to 1 GiB, so a randomized
# heap can land inside that window and abort the test with errno=17 (EEXIST).
# Every test that touches the arena must therefore launch through
# ${ASTIA_ARENA_TEST_LAUNCHER} (setarch -R), and registering it here is the only
# step a caller takes, so the wrapper cannot be forgotten. Pass NO_ASLR_WRAPPER
# only for a test that must observe address randomization; such a test cannot
# use the fixed arena.
function(astia_add_arena_test name)
    cmake_parse_arguments(ASTIA_ARENA "NO_ASLR_WRAPPER" "ARENA_BASE" "" ${ARGN})
    if (ASTIA_ARENA_NO_ASLR_WRAPPER)
        set(ASTIA_HOST_TEST_LAUNCHER "")
    else ()
        set(ASTIA_HOST_TEST_LAUNCHER ${ASTIA_ARENA_TEST_LAUNCHER})
    endif ()
    if (ASTIA_ARENA_ARENA_BASE)
        set(_arena_base ${ASTIA_ARENA_ARENA_BASE})
        math(EXPR _arena_end "${_arena_base} + 0x2000" OUTPUT_FORMAT HEXADECIMAL)
    else ()
        set(_arena_base 0x08000000)
        set(_arena_end 0x08002000)
    endif ()
    astia_add_host_test(${name} ${ASTIA_ARENA_UNPARSED_ARGUMENTS})
    # The __kernel_* values are absolute; build non-PIE so the dynamic loader
    # does not add the load bias to them (which would move the bitmap far away).
    target_compile_options(${name} PRIVATE -fno-pie)
    target_link_options(${name} PRIVATE
            "-Wl,-no-pie"
            "-Wl,--defsym=__kernel_start=${_arena_base}"
            "-Wl,--defsym=__kernel_end=${_arena_end}"
    )
    # Compiles out the privileged invlpg / mov cr3 in page_map.cpp.
    target_compile_definitions(${name} PRIVATE ASTIA_HOST_TEST=1)
    unset(ASTIA_HOST_TEST_LAUNCHER)
endfunction()

# --- Pure logic: no hardware, no fake memory needed. ------------------------
astia_add_host_test(acpi_host_test acpi_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/madt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/mcfg.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/tables.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/core.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/decode.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/eval.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/namespace.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/parse.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/power.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/prt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/resources.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/shutdown.cpp)
target_include_directories(acpi_host_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi)
target_compile_definitions(acpi_host_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_test_label(acpi_host_test "acpi;host;deterministic")
astia_add_host_test(acpi_corpus_test acpi_corpus_test.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/support/acpi_corpus.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/madt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/tables.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/core.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/decode.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/eval.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/namespace.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/aml/parse.cpp)
target_include_directories(acpi_corpus_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi)
target_compile_definitions(acpi_corpus_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_test_label(acpi_corpus_test "acpi;host;deterministic")
astia_add_host_test(astia_shutdown_host_test shutdown_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/shutdown.cpp)
target_compile_definitions(astia_shutdown_host_test PRIVATE ASTIA_HOST_TEST=1)
target_link_libraries(astia_shutdown_host_test PRIVATE Threads::Threads)
astia_add_test_label(astia_shutdown_host_test "core;shutdown;host;deterministic")
astia_add_host_test(astia_memory_map_test memory_map_test.cpp)
astia_add_host_test(astia_pvh_test pvh_test.cpp ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/x86_64/pvh.cpp)
astia_add_host_test(astia_multiboot2_test multiboot2_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/x86_64/multiboot2.cpp)
astia_add_host_test(astia_boot_init_test boot_init_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/init.cpp)
astia_add_host_test(astia_efi_handoff_test efi_handoff_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/x86_64/efi.cpp)
astia_add_host_test(astia_uki_pe_test uki_pe_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/efi/uki/pe.cpp)
astia_add_test_label(astia_uki_pe_test "efi;uki;host;deterministic")
astia_add_host_test(astia_uki_memory_map_test uki_memory_map_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/efi/uki/memory_map.cpp)
astia_add_test_label(astia_uki_memory_map_test "efi;uki;host;deterministic")
astia_add_host_test(astia_uki_kernel_image_test uki_kernel_image_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/efi/uki/kernel_image.cpp)
astia_add_test_label(astia_uki_kernel_image_test "efi;uki;host;deterministic")
astia_add_host_test(astia_aarch64_fdt_test aarch64_fdt_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/aarch64/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/aarch64/boot_handoff.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
target_include_directories(astia_aarch64_fdt_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/aarch64)
astia_add_host_test(astia_riscv64_fdt_test riscv64_fdt_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/riscv64/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
target_include_directories(astia_riscv64_fdt_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/riscv64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/riscv64)
astia_add_test_label(astia_riscv64_fdt_test "boot;fdt;riscv64;host;deterministic")
astia_add_host_test(astia_riscv64_fdt_error_test riscv64_fdt_error_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/riscv64/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
target_include_directories(astia_riscv64_fdt_error_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/riscv64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/riscv64)
astia_add_test_label(astia_riscv64_fdt_error_test "boot;fdt;riscv64;host;deterministic")
astia_add_host_test(astia_fdt_walker_test fdt_walker_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
astia_add_test_label(astia_fdt_walker_test "boot;fdt;host;deterministic")
astia_add_host_test(astia_ppc_fdt_test ppc_fdt_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/ppc/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
astia_add_test_label(astia_ppc_fdt_test "boot;fdt;ppc;host;deterministic")
astia_add_host_test(astia_armv7_fdt_test armv7_fdt_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/armv7/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
target_include_directories(astia_armv7_fdt_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/virt/arch/armv7)
astia_add_test_label(astia_armv7_fdt_test "boot;fdt;armv7;host;deterministic")
astia_add_host_test(astia_sun4i_handoff_test sun4i_handoff_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/sun4i/handoff.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
target_include_directories(astia_sun4i_handoff_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/sun4i
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i/arch/armv7)
astia_add_test_label(astia_sun4i_handoff_test "boot;fdt;host;deterministic")
astia_add_host_test(astia_pl011_test pl011_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/serial/pl011.cpp)
target_include_directories(astia_pl011_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw)
astia_add_test_label(astia_pl011_test "hw;serial;pl011;host;deterministic")
astia_add_host_test(astia_timer_source_test timer_source_test.cpp)
astia_add_test_label(astia_timer_source_test "arch;timer;host;deterministic")
astia_add_host_test(astia_armv7_timer_source_test
        armv7_timer_source_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7/timer.cpp)
astia_add_test_label(astia_armv7_timer_source_test "arch;timer;armv7;host;deterministic")
astia_add_host_test(astia_aarch64_page_map_test
        aarch64_page_map_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64/page_map.cpp)
# The Sv32 page_map, compiled for the host against the fixed arena.  The
# generic-port macro selects the frame allocator path (the shipping kernel
# configuration) instead of the early static table arena.
astia_add_arena_test(astia_riscv32_page_map_publish_test
        riscv32_page_map_publish_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp)
target_compile_definitions(astia_riscv32_page_map_publish_test PRIVATE
        ASTIA_RISCV32_GENERIC=1)
astia_add_test_label(astia_riscv32_page_map_publish_test
        "riscv32;page_map;host;deterministic")
astia_add_host_test(astia_heap_slab_race_test
        heap_slab_race_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/heap/slab_allocator.cpp)
target_compile_definitions(astia_heap_slab_race_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_test_label(astia_heap_slab_race_test "mm;heap;host;deterministic")
astia_add_host_test(astia_timer_deadline_test timer_deadline_test.cpp)
astia_add_test_label(astia_timer_deadline_test "arch;timer;host;deterministic")
astia_add_arena_test(astia_riscv64_page_map_publish_test
        riscv64_page_map_publish_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp)
target_compile_definitions(astia_riscv64_page_map_publish_test PRIVATE
        ASTIA_RISCV64_GENERIC=1)
astia_add_test_label(astia_riscv64_page_map_publish_test
        "riscv64;page_map;host;deterministic")
astia_add_host_test(astia_riscv64_identity_map_test riscv64_identity_map_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64/page_map.cpp)
target_compile_definitions(astia_riscv64_identity_map_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_test_label(astia_riscv64_identity_map_test
        "riscv64;page_map;host;deterministic")
astia_add_host_test(astia_sparc_timer_test
        sparc_timer_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc/timer.cpp)
target_include_directories(astia_sparc_timer_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc)
astia_add_host_test(astia_lance_rx_test lance_rx_test.cpp)
target_include_directories(astia_lance_rx_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc)
astia_add_test_label(astia_lance_rx_test "sparc;lance;host;deterministic")
astia_add_host_test(astia_idprom_mac_test idprom_mac_test.cpp)
target_include_directories(astia_idprom_mac_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc)
astia_add_test_label(astia_idprom_mac_test "sparc;net;host;deterministic")
astia_add_host_test(astia_sparc_context_registry_test sparc_context_registry_test.cpp)
target_include_directories(astia_sparc_context_registry_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc)
astia_add_test_label(astia_sparc_context_registry_test "sparc;deterministic;host")

# sparc64 context FPU image: the switch assembly addresses it by offset and
# the fork wiring will copy it whole.  Host layout pins only; the host cannot
# execute SPARC instructions.
astia_add_host_test(astia_sparc64_context_layout_test sparc64_context_layout_test.cpp)
target_include_directories(astia_sparc64_context_layout_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc64)
astia_add_test_label(astia_sparc64_context_layout_test "sparc64;arch;host;deterministic")
astia_add_host_test(astia_sparc_mmu_access_test sparc_mmu_access_test.cpp)
target_include_directories(astia_sparc_mmu_access_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc)
astia_add_test_label(astia_sparc_mmu_access_test "sparc;deterministic;host")

# sparc64 signal FP extension: the public header is the ABI contract between
# the assembly save/restore and the C signal path.  Header-only compile test;
# the host cannot execute SPARC instructions.
astia_add_host_test(astia_sparc64_signal_context_test sparc64_signal_context_test.cpp)
target_include_directories(astia_sparc64_signal_context_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/sparc64)
astia_add_test_label(astia_sparc64_signal_context_test
        "sparc64;arch;signal;host;deterministic")
target_include_directories(astia_aarch64_page_map_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64)
target_compile_definitions(astia_aarch64_page_map_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_host_test(astia_aarch64_pci_mmio_test
        aarch64_pci_mmio_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64/pci_mmio.cpp)
target_include_directories(astia_aarch64_pci_mmio_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64)
target_compile_definitions(astia_aarch64_pci_mmio_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_test_label(astia_aarch64_pci_mmio_test "aarch64;host;deterministic")
astia_add_host_test(astia_csprng_test
        csprng_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/csprng.cpp)
astia_add_host_test(astia_entropy_pool_test
        entropy_pool_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/entropy_pool.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/csprng.cpp)
astia_add_test_label(astia_entropy_pool_test "crypto;host;deterministic")
astia_add_host_test(astia_random_seed_test
        random_seed_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/csprng.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/entropy_pool.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/random.cpp
        support/entropy_weak_host.cpp)
astia_add_test_label(astia_random_seed_test "crypto;host;deterministic")
astia_add_host_test(rtc_time_test
        rtc_time_test.cpp)
astia_add_test_label(rtc_time_test "arch;host;deterministic")

astia_add_host_test(astia_aarch64_exception_frame_test
        aarch64_exception_frame_test.cpp)
target_include_directories(astia_aarch64_exception_frame_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/aarch64)
astia_add_host_test(astia_ppc_exception_frame_test ppc_exception_frame_test.cpp)
astia_add_test_label(astia_ppc_exception_frame_test "ppc;host;deterministic")
astia_add_host_test(astia_aarch64_gic_test aarch64_gic_test.cpp)
target_include_directories(astia_aarch64_gic_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64)
astia_add_host_test(astia_aarch64_user_layout_test aarch64_user_layout_test.cpp)
astia_add_test_label(astia_aarch64_user_layout_test "aarch64;host;deterministic")
astia_add_host_test(astia_ppc_user_layout_test ppc_user_layout_test.cpp)
astia_add_test_label(astia_ppc_user_layout_test "ppc;host;deterministic")
astia_add_host_test(astia_riscv32_user_layout_test riscv32_user_layout_test.cpp)
astia_add_test_label(astia_riscv32_user_layout_test "riscv32;host;deterministic")
astia_add_host_test(astia_armv7_user_layout_test armv7_user_layout_test.cpp)
astia_add_test_label(astia_armv7_user_layout_test "armv7;host;deterministic")
astia_add_host_test(astia_riscv64_user_layout_test riscv64_user_layout_test.cpp)
astia_add_test_label(astia_riscv64_user_layout_test "riscv64;host;deterministic")

# riscv32 signal: compile the shipping port sources against the riscv32 arch
# headers.  The host build selects include/arch/x86_64 first, so this target
# puts the riscv32 overlay in front of it.  It cannot reuse
# astia_add_host_test: that also pulls in the fs sources, which include the
# host raw_syscall.h, and the overlay would hand them the RISC-V asm one.
add_executable(astia_riscv32_signal_test
        riscv32_signal_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32/signal.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32/context.cpp
        support/freestanding_new.cpp)
set_target_properties(astia_riscv32_signal_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_riscv32_signal_test PRIVATE c astia_test_support)
target_include_directories(astia_riscv32_signal_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/riscv32
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32)
target_include_directories(astia_riscv32_signal_test PRIVATE ${_astia_test_includes})
target_compile_options(astia_riscv32_signal_test PRIVATE
        -fno-threadsafe-statics -ffunction-sections -fdata-sections)
target_link_options(astia_riscv32_signal_test PRIVATE -Wl,--gc-sections)
# context.cpp's weak retirement fallback uses the RISC-V wfi instruction,
# which the host assembler cannot encode.
set_source_files_properties(
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32/context.cpp
        PROPERTIES COMPILE_DEFINITIONS ASTIA_HOST_TEST=1)
astia_apply_host_sanitizers(astia_riscv32_signal_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_riscv32_signal_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_riscv32_signal_test>)
else ()
    add_test(NAME astia_riscv32_signal_test COMMAND astia_riscv32_signal_test)
endif ()
astia_add_test_label(astia_riscv32_signal_test "riscv32;signal;host;deterministic")

# x86_64 signal FP: compile the shipping signal-context path against the
# x86_64 host and drive an FXSAVE capture/restore round trip.  The kernel
# builds x86_64 with -mgeneral-regs-only; matching that here keeps the FP
# unit untouched between the inline asm and the capture/restore calls.  No
# host sanitizers: their runtime calls may use XMM and would clobber the very
# registers under test.
if (NOT "${CMAKE_CXX_FLAGS} ${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS}" MATCHES "-fsanitize")
add_executable(astia_x86_64_signal_fp_test
        x86_64_signal_fp_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/cpu/context.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/cpu/exception_fixup.cpp
        support/freestanding_new.cpp)
set_target_properties(astia_x86_64_signal_fp_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_x86_64_signal_fp_test PRIVATE c astia_test_support)
target_include_directories(astia_x86_64_signal_fp_test PRIVATE ${_astia_test_includes})
# The shipping TU keeps the kernel's -mgeneral-regs-only guarantee; the test
# TU cannot use it because the host C++ headers require long-double support.
set_source_files_properties(${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/cpu/context.cpp
        PROPERTIES COMPILE_OPTIONS "-mgeneral-regs-only")
target_compile_options(astia_x86_64_signal_fp_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_x86_64_signal_fp_test PRIVATE -Wl,--gc-sections)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_x86_64_signal_fp_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_x86_64_signal_fp_test>)
else ()
    add_test(NAME astia_x86_64_signal_fp_test COMMAND astia_x86_64_signal_fp_test)
endif ()
astia_add_test_label(astia_x86_64_signal_fp_test "x86_64;signal;host;deterministic")
endif () # skipped in sanitizer builds: the runtime clobbers the XMM registers under test

# armv7 signal: the pure context decisions and FSR translation, compiled
# against the armv7 arch headers.  signal.cpp itself is not host-buildable
# (its capture helpers are ARM inline assembly), so the test drives the
# header-level logic that file delegates to.
add_executable(astia_armv7_signal_test
        armv7_signal_test.cpp
        support/freestanding_new.cpp)
set_target_properties(astia_armv7_signal_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_armv7_signal_test PRIVATE c astia_test_support)
target_include_directories(astia_armv7_signal_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7)
target_include_directories(astia_armv7_signal_test PRIVATE ${_astia_test_includes})
target_compile_options(astia_armv7_signal_test PRIVATE
        -fno-threadsafe-statics -ffunction-sections -fdata-sections)
target_link_options(astia_armv7_signal_test PRIVATE -Wl,--gc-sections)
astia_apply_host_sanitizers(astia_armv7_signal_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_armv7_signal_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_armv7_signal_test>)
else ()
    add_test(NAME astia_armv7_signal_test COMMAND astia_armv7_signal_test)
endif ()
astia_add_test_label(astia_armv7_signal_test "armv7;signal;host;deterministic")

# armv7 IRQ line table: the shipping support unit compiled against the armv7
# arch headers, driven without a GIC.  Pins the in-flight refusal, the masked
# claim, and listener ordering.
add_executable(astia_armv7_irq_test
        armv7_irq_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7/generic_support.cpp
        support/main.cpp
        support/di_host.cpp
        support/cpu_relax_host.cpp
        support/freestanding_new.cpp
)
set_target_properties(astia_armv7_irq_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_armv7_irq_test PRIVATE c)
target_include_directories(astia_armv7_irq_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7)
target_include_directories(astia_armv7_irq_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/support ${_astia_test_includes})
target_compile_options(astia_armv7_irq_test PRIVATE
        -fno-threadsafe-statics -ffunction-sections -fdata-sections)
target_link_options(astia_armv7_irq_test PRIVATE -Wl,--gc-sections)
astia_apply_host_sanitizers(astia_armv7_irq_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_armv7_irq_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_armv7_irq_test>)
else ()
    add_test(NAME astia_armv7_irq_test COMMAND astia_armv7_irq_test)
endif ()
astia_add_test_label(astia_armv7_irq_test "armv7;irq;host;deterministic")

# riscv32 user-fault dispatch: the plumbing lives in its own shipping TU so a
# host test can drive it against the riscv32 arch headers.
add_executable(astia_riscv32_user_fault_test
        riscv32_user_fault_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32/user_fault.cpp)
target_link_libraries(astia_riscv32_user_fault_test PRIVATE c astia_test_support)
target_include_directories(astia_riscv32_user_fault_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/riscv32
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32)
target_include_directories(astia_riscv32_user_fault_test PRIVATE ${_astia_test_includes})
target_compile_options(astia_riscv32_user_fault_test PRIVATE -fno-threadsafe-statics)
astia_apply_host_sanitizers(astia_riscv32_user_fault_test)
add_test(NAME astia_riscv32_user_fault_test COMMAND astia_riscv32_user_fault_test)
astia_add_test_label(astia_riscv32_user_fault_test "riscv32;host;deterministic")
add_executable(astia_riscv32_pci_ecam_test riscv32_pci_ecam_test.cpp)
target_link_libraries(astia_riscv32_pci_ecam_test PRIVATE c astia_test_support)
target_include_directories(astia_riscv32_pci_ecam_test PRIVATE ${_astia_test_includes})
astia_apply_host_sanitizers(astia_riscv32_pci_ecam_test)
add_test(NAME astia_riscv32_pci_ecam_test COMMAND astia_riscv32_pci_ecam_test)
astia_add_test_label(astia_riscv32_pci_ecam_test "riscv32;host;deterministic")
add_executable(astia_riscv32_plic_test riscv32_plic_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv32/plic.cpp)
target_link_libraries(astia_riscv32_plic_test PRIVATE c astia_test_support)
target_include_directories(astia_riscv32_plic_test PRIVATE ${_astia_test_includes})
astia_apply_host_sanitizers(astia_riscv32_plic_test)
add_test(NAME astia_riscv32_plic_test COMMAND astia_riscv32_plic_test)
astia_add_test_label(astia_riscv32_plic_test "riscv32;host;deterministic")

# riscv64 exec TLS handoff: compile the shipping riscv64 context source
# against the riscv64 arch headers.  The host build selects include/arch/x86_64
# first, so this target puts the riscv64 overlay in front of it.
add_executable(astia_riscv64_context_tls_test
        riscv64_context_tls_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64/context.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64/signal.cpp
        support/freestanding_new.cpp)
set_target_properties(astia_riscv64_context_tls_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_riscv64_context_tls_test PRIVATE c astia_test_support)
target_include_directories(astia_riscv64_context_tls_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/riscv64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64)
target_include_directories(astia_riscv64_context_tls_test PRIVATE ${_astia_test_includes})
target_compile_options(astia_riscv64_context_tls_test PRIVATE
        -fno-threadsafe-statics -ffunction-sections -fdata-sections)
target_link_options(astia_riscv64_context_tls_test PRIVATE -Wl,--gc-sections)
# context.cpp's weak retirement fallback is guarded for the host assembler.
set_source_files_properties(
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64/context.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/riscv64/signal.cpp
        PROPERTIES COMPILE_DEFINITIONS ASTIA_HOST_TEST=1)
astia_apply_host_sanitizers(astia_riscv64_context_tls_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_riscv64_context_tls_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_riscv64_context_tls_test>)
else ()
    add_test(NAME astia_riscv64_context_tls_test COMMAND astia_riscv64_context_tls_test)
endif ()
astia_add_test_label(astia_riscv64_context_tls_test "riscv64;tls;exec;host;deterministic")

# ppc32 syscall image: header-only thread-pointer round-trip against the ppc
# overlay (the host build otherwise selects x86_64).
add_executable(astia_ppc_syscall_image_test ppc_syscall_image_test.cpp)
set_target_properties(astia_ppc_syscall_image_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_ppc_syscall_image_test PRIVATE c astia_test_support)
target_include_directories(astia_ppc_syscall_image_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/ppc)
target_include_directories(astia_ppc_syscall_image_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc)
target_include_directories(astia_ppc_syscall_image_test PRIVATE ${_astia_test_includes})
astia_apply_host_sanitizers(astia_ppc_syscall_image_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_ppc_syscall_image_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_ppc_syscall_image_test>)
else ()
    add_test(NAME astia_ppc_syscall_image_test COMMAND astia_ppc_syscall_image_test)
endif ()
astia_add_test_label(astia_ppc_syscall_image_test "ppc;tls;exec;host;deterministic")

# ppc32 sigreturn image policy: the pure validator generic_support.cpp uses,
# exercised against legitimate and forged images (supervisor MSR, reserved
# bits, misaligned stack, kernel-range addresses).
add_executable(astia_ppc_signal_image_test ppc_signal_image_test.cpp)
set_target_properties(astia_ppc_signal_image_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_ppc_signal_image_test PRIVATE c astia_test_support)
target_include_directories(astia_ppc_signal_image_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/ppc)
target_include_directories(astia_ppc_signal_image_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc)
target_include_directories(astia_ppc_signal_image_test PRIVATE ${_astia_test_includes})
astia_apply_host_sanitizers(astia_ppc_signal_image_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_ppc_signal_image_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_ppc_signal_image_test>)
else ()
    add_test(NAME astia_ppc_signal_image_test COMMAND astia_ppc_signal_image_test)
endif ()
astia_add_test_label(astia_ppc_signal_image_test "ppc;signal;host;deterministic")

# ppc32 kernel-entry stack contract: the bootstrap calls the C start hook, so
# the initial SP must leave the ABI linkage area below the stack top instead of
# letting the callee's LR save land in the next heap block's header.
astia_add_host_test(astia_ppc_context_entry_test ppc_context_entry_test.cpp)
# The ppc arch include dirs apply to the test source only: the shared host-test
# sources (fs/file.cpp) must keep resolving the generic raw_syscall header, or
# the ppc inline asm gets compiled for the host target.
set_source_files_properties(ppc_context_entry_test.cpp PROPERTIES INCLUDE_DIRECTORIES
        "${ASTIA_KERNEL_SOURCE_DIR}/include/arch/ppc;${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc")
astia_add_test_label(astia_ppc_context_entry_test "ppc;heap;host;deterministic")

# ppc32 FPR context fixture (#896): e500v2 under QEMU has no classic FPR
# facility, so the context.S moves cannot run in a smoke.  The host test pins
# the context/signal layouts and simulates the guarded switch and fork over
# the image structs instead.
astia_add_host_test(astia_ppc_fpr_context_test ppc_fpr_context_test.cpp)
set_source_files_properties(ppc_fpr_context_test.cpp PROPERTIES INCLUDE_DIRECTORIES
        "${ASTIA_KERNEL_SOURCE_DIR}/include/arch/ppc;${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc")
astia_add_test_label(astia_ppc_fpr_context_test "ppc;context;host;deterministic")

# ppc64 context pool: concurrent claim/release of the shipping header.  A host
# build is required (the tests are the system toolchain's), and TSAN is only
# added when the suite itself carries no other sanitizer: ASAN and TSAN
# cannot share one binary.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=thread")
set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=thread")
check_cxx_source_compiles("int main() { return 0; }" ASTIA_HOST_TSAN_AVAILABLE)
unset(CMAKE_REQUIRED_FLAGS)
unset(CMAKE_REQUIRED_LINK_OPTIONS)
if (NOT CMAKE_CROSSCOMPILING AND ASTIA_HOST_TSAN_AVAILABLE AND
        NOT "${CMAKE_CXX_FLAGS} ${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS}" MATCHES "-fsanitize")
    # Deliberately not astia_add_host_test(): that links
    # support/freestanding_new.cpp, whose global operator new/delete collide
    # with the ones the TSAN runtime provides.  The host runtime already
    # supplies them for this test.
    add_executable(astia_ppc64_context_pool_test ppc64_context_pool_test.cpp)
    set_target_properties(astia_ppc64_context_pool_test PROPERTIES LINK_OPTIONS "")
    target_link_libraries(astia_ppc64_context_pool_test PRIVATE c astia_test_support
            Threads::Threads)
    target_include_directories(astia_ppc64_context_pool_test PRIVATE
            ${_astia_test_includes}
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc64)
    target_compile_options(astia_ppc64_context_pool_test PRIVATE
            -fno-threadsafe-statics -fsanitize=thread)
    target_link_options(astia_ppc64_context_pool_test PRIVATE -fsanitize=thread)
    if (ASTIA_HOST_TEST_LAUNCHER)
        add_test(NAME astia_ppc64_context_pool_test
                COMMAND ${ASTIA_HOST_TEST_LAUNCHER}
                        $<TARGET_FILE:astia_ppc64_context_pool_test>)
    else ()
        add_test(NAME astia_ppc64_context_pool_test
                COMMAND astia_ppc64_context_pool_test)
    endif ()
    astia_add_test_label(astia_ppc64_context_pool_test "ppc64;proc;thread;host;deterministic")
endif ()

# ppc64 rfid/sigreturn image policy: PR must agree with the address window,
# and a restored MSR is judged against the fixed user allowlist.
astia_add_host_test(astia_ppc64_return_image_test ppc64_return_image_test.cpp)
target_include_directories(astia_ppc64_return_image_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc64)
astia_add_test_label(astia_ppc64_return_image_test "ppc64;arch;signal;host;deterministic")

astia_add_host_test(astia_user_layout_policy_test user_layout_policy_test.cpp)
astia_add_test_label(astia_user_layout_policy_test "arch;host;deterministic")
astia_add_host_test(astia_i686_irq_dispatch_test i686_irq_dispatch_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/i686/irq/interrupts.cpp)
target_include_directories(astia_i686_irq_dispatch_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/i686/irq)
# Compiles out the IDT and 32-bit interrupt-frame code.  The test support
# library also provides astia::arch IRQ stubs on the host, so the real i686
# symbols under test are renamed to keep both definitions linkable.
target_compile_definitions(astia_i686_irq_dispatch_test PRIVATE
        ASTIA_HOST_TEST=1
        register_irq_handler=astia_i686_test_register_irq_handler
        mask_irq_handler=astia_i686_test_mask_irq_handler
        unmask_irq_handler=astia_i686_test_unmask_irq_handler
        unregister_irq_handler=astia_i686_test_unregister_irq_handler)
astia_add_test_label(astia_i686_irq_dispatch_test "i686;host;deterministic")

# i686 signal FP/SSE image: the compact conversion is header-only and shared
# with the shipping context TU, so the 64-bit host assembles and executes the
# same FXSAVE/FXRSTOR field copies.  Skipped in sanitizer builds: the runtime
# clobbers the XMM registers under test.
if (NOT "${CMAKE_CXX_FLAGS} ${ASTIA_HOST_SANITIZER_COMPILE_OPTIONS}" MATCHES "-fsanitize")
astia_add_host_test(astia_i686_signal_fp_test i686_signal_fp_test.cpp)
target_include_directories(astia_i686_signal_fp_test BEFORE PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/i686)
target_include_directories(astia_i686_signal_fp_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/i686/cpu)
astia_add_test_label(astia_i686_signal_fp_test "i686;arch;signal;host;deterministic")
endif () # skipped in sanitizer builds
astia_add_host_test(astia_aarch64_irq_test aarch64_irq_test.cpp)
target_include_directories(astia_aarch64_irq_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64)
astia_add_test_label(astia_aarch64_irq_test "aarch64;host;deterministic")
astia_add_host_test(astia_aarch64_scheduler_test aarch64_scheduler_test.cpp)
target_include_directories(astia_aarch64_scheduler_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/virt/arch/aarch64)
astia_add_test_label(astia_aarch64_scheduler_test "aarch64;host;deterministic")
astia_add_host_test(astia_run_queue_test run_queue_test.cpp)
astia_add_test_label(astia_run_queue_test "host;deterministic")
astia_add_host_test(astia_wake_test wake_test.cpp)
astia_add_test_label(astia_wake_test "host;deterministic;proc")
astia_add_host_test(astia_cpu_offline_test cpu_offline_test.cpp)
astia_add_test_label(astia_cpu_offline_test "host;deterministic;proc")
astia_add_host_test(astia_ipi_targets_test ipi_targets_test.cpp)
astia_add_test_label(astia_ipi_targets_test "arch;host;deterministic;smp")
add_test(NAME astia_init_launch_shape
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/init_launch_shape.py
                ${ASTIA_KERNEL_SOURCE_DIR})
astia_add_test_label(astia_init_launch_shape "init;deterministic")
add_test(NAME astia_normalize_init_log
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_normalize_init_log.py)
astia_add_test_label(astia_normalize_init_log "deterministic;init")

# error_t / optional<T>: header-only carriers for fallible kernel operations.
astia_add_host_test(astia_optional_test optional_test.cpp)
astia_add_host_test(astia_completion_test
        completion_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
astia_add_host_test(astia_atomic_test atomic_test.cpp)
astia_add_test_label(astia_atomic_test "deterministic;core")
astia_add_host_test(astia_partition_test
        partition_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/partitions.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp)
target_compile_options(astia_partition_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(astia_partition_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_partition_test "blk;host;deterministic")
astia_add_host_test(astia_sem_test sem_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
astia_add_test_label(astia_sem_test "deterministic;core")
astia_add_host_test(astia_wait_queue_test wait_queue_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
        support/timer_host.cpp)
astia_add_test_label(astia_wait_queue_test "deterministic;core")
astia_add_host_test(astia_hook_test hook_test.cpp)
astia_add_host_test(astia_dl_test dl_test.cpp)
astia_add_host_test(astia_dl_address_space_test dl_address_space_test.cpp)
astia_add_test_label(astia_dl_address_space_test "dl;host;deterministic")
# The loader host tests compile the sibling dl/ sources.
if(EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/../dl/symcount.c")
astia_add_host_test(astia_dl_symcount_test dl_symcount_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/symcount.c)
astia_add_test_label(astia_dl_symcount_test "dl;host;deterministic")
astia_add_host_test(astia_dl_mode_test dl_mode_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/mode.c)
astia_add_test_label(astia_dl_mode_test "dl;host;deterministic")
set(_dl_ld_host_sources
        dl_unload_host.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/aio_wait.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/error.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/mode.c
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/symcount.c)
set(_dl_unload_includes
        "${ASTIA_KERNEL_SOURCE_DIR}/../dl"
        "${ASTIA_KERNEL_SOURCE_DIR}/../dl/arch/x86_64"
        "${ASTIA_KERNEL_SOURCE_DIR}/../libc/include")
set_source_files_properties(dl_unload_host.c PROPERTIES
        INCLUDE_DIRECTORIES "${_dl_unload_includes}")
astia_add_host_test(astia_dl_unload_test dl_unload_test.cpp ${_dl_ld_host_sources})
astia_add_test_label(astia_dl_unload_test "dl;host;deterministic")
astia_add_host_test(astia_dl_iterate_phdr_test
        dl_iterate_phdr_test.cpp ${_dl_ld_host_sources})
astia_add_test_label(astia_dl_iterate_phdr_test "dl;host;deterministic")
astia_add_host_test(astia_dl_image_bounds_test
        dl_image_bounds_test.cpp ${_dl_ld_host_sources})
astia_add_test_label(astia_dl_image_bounds_test "dl;host;deterministic")
astia_add_host_test(astia_dl_error_test dl_error_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/error.c)
target_include_directories(astia_dl_error_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl)
target_link_libraries(astia_dl_error_test PRIVATE Threads::Threads)
astia_add_test_label(astia_dl_error_test "dl;host;deterministic")
astia_add_host_test(astia_dl_aio_wait_test dl_aio_wait_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/../dl/aio_wait.c)
astia_add_test_label(astia_dl_aio_wait_test "dl;host;deterministic")
endif()
astia_add_host_test(astia_task_test
        task_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
)
# Exercises the frame-pool ABA hook in task.hpp; the definition is private to
# this target so production builds never see the hook.
target_compile_definitions(astia_task_test PRIVATE ASTIA_TASK_POOL_TEST_HOOK)
astia_add_host_test(astia_thread_park_test
        thread_park_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
)
target_compile_options(astia_thread_park_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_thread_park_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_thread_park_test "deterministic;proc")
astia_add_host_test(astia_thread_cpu_accounting_test
        thread_cpu_accounting_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
)
target_compile_options(astia_thread_cpu_accounting_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_thread_cpu_accounting_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_thread_cpu_accounting_test "deterministic;proc")
astia_add_host_test(astia_waiter_registry_test
        waiter_registry_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
)
target_compile_options(astia_waiter_registry_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_waiter_registry_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_waiter_registry_test "deterministic;proc")
astia_add_host_test(astia_signal_waiter_registry_test
        signal_waiter_registry_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
)
target_compile_options(astia_signal_waiter_registry_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_signal_waiter_registry_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_signal_waiter_registry_test "deterministic;proc")
astia_add_host_test(astia_fs_async_test
        fs_async_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        support/device_ready_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
)
target_compile_options(astia_fs_async_test PRIVATE -fno-sanitize=vptr)
target_link_options(astia_fs_async_test PRIVATE -fno-sanitize=vptr)
astia_add_host_test(astia_pipe_test
        pipe_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/pipe.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/pipe_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        support/device_ready_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
)
target_compile_options(astia_pipe_test PRIVATE -fno-sanitize=vptr)
target_link_options(astia_pipe_test PRIVATE -fno-sanitize=vptr)
astia_add_test_label(astia_pipe_test "deterministic;ipc")
astia_add_host_test(astia_epoll_scan_test
        epoll_scan_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/pipe.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/pipe_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        support/device_ready_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
)
target_compile_options(astia_epoll_scan_test PRIVATE -fno-sanitize=vptr)
target_link_options(astia_epoll_scan_test PRIVATE -fno-sanitize=vptr)
astia_add_test_label(astia_epoll_scan_test "deterministic;fs")
astia_add_host_test(astia_fs_position_test
        fs_position_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        support/device_ready_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
)
target_sources(astia_fs_position_test PRIVATE
        $<TARGET_OBJECTS:astia_host_file_runtime>)
target_compile_options(astia_fs_position_test PRIVATE
        -fno-pie -fno-rtti -ffunction-sections -fdata-sections -fno-sanitize=vptr)
target_link_options(astia_fs_position_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections" -fno-sanitize=vptr)
target_link_libraries(astia_fs_position_test PRIVATE Threads::Threads)
astia_add_test_label(astia_fs_position_test "deterministic;fs")
astia_add_host_test(astia_futex_test
        futex_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/futex.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
)
target_compile_definitions(astia_futex_test PRIVATE ASTIA_FUTEX_HOST_TEST=1)
target_compile_options(astia_futex_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_futex_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_futex_test "deterministic;ipc")
astia_add_host_test(astia_mapping_test mapping_test.cpp)
astia_add_host_test(astia_mmap_chunk_test mmap_chunk_test.cpp)
astia_add_host_test(astia_user_layout_test user_layout_test.cpp)
astia_add_host_test(astia_common_test common_test.cpp)
astia_add_host_test(astia_core_name_test
        core_name_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/name.cpp)
astia_add_test_label(astia_core_name_test "deterministic;core")
astia_add_host_test(astia_resume_queue_init_test
        resume_queue_init_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/init.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp)
target_compile_definitions(astia_resume_queue_init_test PRIVATE ASTIA_HOST_TEST=1)
astia_add_test_label(astia_resume_queue_init_test "core;host;deterministic")
astia_add_host_test(astia_utsname_test utsname_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/utsname.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/string.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/platform/identity.cpp)
# astiakrn_runtime is defined by the x86_64 kernel graph only; other ARCH
# selections still build the host unit tests without the budget check.
if (TARGET astiakrn_runtime)
    add_test(NAME astia_kernel_stack_usage_budget
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/stack_usage_budget.py
                    ${ASTIA_OBJDUMP} $<TARGET_FILE:astiakrn_runtime> 0x3000)
    set_tests_properties(astia_kernel_stack_usage_budget PROPERTIES
            LABELS "build;kernel;deterministic")
endif ()
add_test(NAME astia_kernel_stack_usage_budget_fixtures
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/stack_usage_budget.py --fixture)
set_tests_properties(astia_kernel_stack_usage_budget_fixtures PROPERTIES
        LABELS "build;kernel;deterministic")
astia_add_host_test(astia_pci_mmio_policy_test pci_mmio_policy_test.cpp)
astia_add_host_test(astia_pci_mmio_owner_test
        pci_mmio_owner_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/pci/pci_mmio_owner.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp)
astia_add_host_test(astia_platform_test platform_test.cpp)
astia_add_host_test(astia_resource_limits_test resource_limits_test.cpp)
astia_add_host_test(astia_process_limit_sysvars_test
        process_limit_sysvars_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/limits.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/registry.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/string.cpp)
astia_add_host_test(astia_sysctl_syscall_test
        sysctl_syscall_test.cpp
        power_syscall_host.cpp
        sysctl_syscall_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/limits.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/registry.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/string.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/dispatch.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/syscall.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
target_compile_definitions(astia_sysctl_syscall_test PRIVATE
        ASTIA_MODULE_HOST_TEST=1)
target_compile_options(astia_sysctl_syscall_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_sysctl_syscall_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")
astia_add_test_label(astia_sysctl_syscall_test "deterministic;sys;proc")
astia_add_host_test(astia_regs_test regs_test.cpp)
astia_add_host_test(astia_capabilities_test capabilities_test.cpp)
astia_add_host_test(astia_capabilities_header_test capabilities_header_test.cpp)
astia_add_host_test(astia_io_header_test io_header_test.cpp)
astia_add_host_test(astia_io_request_test
        io_request_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        support/resume_queue_host.cpp)
astia_add_host_test(astia_irq_header_test irq_header_test.cpp)
astia_add_host_test(astia_interrupts_guard_test interrupts_guard_test.cpp)
astia_add_test_label(astia_interrupts_guard_test "kernel;deterministic")
astia_add_host_test(astia_endian_test endian_test.cpp)
astia_add_host_test(astia_time_test
        time_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/time.cpp)
target_compile_options(astia_time_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(astia_time_test PRIVATE -Wl,--gc-sections)
astia_add_host_test(astia_clock_syscalls_test clock_syscalls_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/time.cpp)
target_compile_options(astia_clock_syscalls_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_clock_syscalls_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_clock_syscalls_test "deterministic;sys")
astia_add_host_test(astia_getcpu_syscall_test getcpu_syscall_test.cpp)
astia_add_test_label(astia_getcpu_syscall_test "deterministic;sys;proc")
astia_add_host_test(astia_times_syscall_test times_syscall_test.cpp)
target_compile_options(astia_times_syscall_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_times_syscall_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_times_syscall_test "deterministic;sys")
astia_add_host_test(astia_syscall_handler_prototype_test
        syscall_handler_prototype_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/dispatch.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/syscall.cpp
        support/resume_queue_host.cpp)
target_compile_definitions(astia_syscall_handler_prototype_test PRIVATE
        ASTIA_MODULE_HOST_TEST=1)
target_compile_options(astia_syscall_handler_prototype_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_syscall_handler_prototype_test PRIVATE
        -Wl,--gc-sections)
astia_add_host_test(astia_power_syscall_test
        power_syscall_test.cpp
        power_syscall_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/syscalls/power.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/dispatch.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/syscall.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
target_compile_options(astia_power_syscall_test PRIVATE
        -ffunction-sections -fdata-sections)
target_compile_definitions(astia_power_syscall_test PRIVATE
        ASTIA_MODULE_HOST_TEST=1)
target_link_options(astia_power_syscall_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")
astia_add_host_test(astia_console_test
        console_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/console.cpp)
target_link_libraries(astia_console_test PRIVATE Threads::Threads)
astia_add_host_test(astia_ownership_test ownership_test.cpp)
astia_add_host_test(astia_signal_test signal_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp)
target_compile_options(astia_signal_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_signal_test PRIVATE -Wl,--gc-sections)
target_compile_definitions(astia_signal_test PRIVATE ASTIA_SIGNAL_HOST_TEST=1)
astia_add_arena_test(astia_sigaltstack_test
        sigaltstack_test.cpp
        process_mmap_stubs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/mmap.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
)
target_compile_options(astia_sigaltstack_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_sigaltstack_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_sigaltstack_test PRIVATE Threads::Threads)
astia_add_test_label(astia_sigaltstack_test "deterministic;proc;signal")
astia_add_host_test(astia_aio_test aio_test.cpp)
astia_add_host_test(astia_aio_ring_metadata_test aio_ring_metadata_test.cpp)
file(GLOB ASTIA_AIO_CORE_HANDLER_TEST_SOURCES CONFIGURE_DEPENDS
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/aio/core/*.cpp)
file(GLOB ASTIA_AIO_FS_HANDLER_TEST_SOURCES CONFIGURE_DEPENDS
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/aio/*.cpp)
file(GLOB ASTIA_AIO_NET_HANDLER_TEST_SOURCES CONFIGURE_DEPENDS
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/aio/*.cpp)
file(GLOB ASTIA_AIO_READINESS_HANDLER_TEST_SOURCES CONFIGURE_DEPENDS
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/readiness/aio/*.cpp)
set(ASTIA_AIO_HANDLER_TEST_SOURCES
        ${ASTIA_AIO_CORE_HANDLER_TEST_SOURCES}
        ${ASTIA_AIO_FS_HANDLER_TEST_SOURCES}
        ${ASTIA_AIO_NET_HANDLER_TEST_SOURCES}
        ${ASTIA_AIO_READINESS_HANDLER_TEST_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/socketer.cpp)
set(ASTIA_AIO_REGISTRY_TEST_SOURCES
        aio_registry_test_support.cpp
        support/interrupts_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/aio/dispatch.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/aio/registry.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/aio/runner.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/unix_control.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/control.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
        ${ASTIA_AIO_HANDLER_TEST_SOURCES})
astia_add_host_test(astia_aio_static_handlers_test
        aio_static_handlers_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
astia_add_host_test(astia_aio_filesystem_test
        aio_filesystem_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
astia_add_host_test(astia_aio_device_file_cancel_test
        aio_device_file_cancel_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp)
astia_add_host_test(astia_aio_readiness_test
        aio_readiness_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
astia_add_host_test(astia_aio_completion_idempotence_test
        aio_completion_idempotence_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
astia_add_host_test(astia_aio_deferred_lifetime_test
        aio_deferred_lifetime_test.cpp)
astia_add_host_test(astia_aio_pending_reclaim_test
        aio_pending_reclaim_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
astia_add_host_test(astia_aio_socket_test
        aio_socket_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
target_link_libraries(astia_aio_socket_test PRIVATE Threads::Threads)

astia_add_host_test(astia_ip_control_test
        ip_control_test.cpp)
astia_add_host_test(astia_unix_socket_accept_test
        unix_socket_accept_test.cpp ${ASTIA_AIO_REGISTRY_TEST_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/unix_socket.cpp
        support/core_timer_stub.cpp)
target_compile_definitions(astia_unix_socket_accept_test PRIVATE
        ASTIA_AIO_TEST_REAL_UNIX_SOCKETS=1)
astia_add_host_test(astia_unix_pathname_test
        unix_pathname_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/node.cpp)
astia_add_arena_test(astia_unix_stat_binding_test
        unix_stat_binding_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/cwd_context.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/fd_table.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/io/aio/dispatch.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
        support/device_ready_host.cpp
        support/resume_queue_host.cpp
        support/timer_host.cpp
        support/interrupts_host.cpp)
target_link_libraries(astia_unix_stat_binding_test PRIVATE fs Threads::Threads)
target_compile_options(astia_unix_stat_binding_test PRIVATE
        -ffunction-sections -fdata-sections -fno-rtti)
target_link_options(astia_unix_stat_binding_test PRIVATE -Wl,--gc-sections)
astia_add_test_label(astia_unix_stat_binding_test "deterministic;fs;unix")
astia_add_host_test(astia_unix_control_test
        unix_control_test.cpp
        ${ASTIA_AIO_REGISTRY_TEST_SOURCES})
foreach(_astia_aio_test IN ITEMS astia_aio_static_handlers_test astia_aio_filesystem_test
        astia_aio_device_file_cancel_test astia_aio_readiness_test
        astia_aio_completion_idempotence_test astia_aio_socket_test
        astia_aio_pending_reclaim_test
        astia_unix_socket_accept_test)
    target_compile_options(${_astia_aio_test} PRIVATE -fno-pie)
    target_link_options(${_astia_aio_test} PRIVATE
            "-Wl,-no-pie"
            "-Wl,--defsym=__kernel_start=0x08000000"
            "-Wl,--defsym=__kernel_end=0x08002000")
endforeach()
add_test(NAME astia_aio_handler_ownership
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/aio_handler_ownership_test.cmake)
set_tests_properties(astia_aio_handler_ownership
        PROPERTIES LABELS "kernel;deterministic")
astia_add_host_test(astia_socket_abi_test socket_abi_test.cpp)
astia_add_host_test(astia_fd_table_test
        fd_table_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/fd_table.cpp)
target_link_libraries(astia_fd_table_test PRIVATE Threads::Threads)
astia_add_test_label(astia_fd_table_test "deterministic;proc")
astia_add_host_test(astia_process_group_test process_group_test.cpp)
astia_add_host_test(astia_rlimit_policy_test rlimit_policy_test.cpp)
astia_add_test_label(astia_rlimit_policy_test "deterministic;proc")
astia_add_host_test(astia_process_path_staging_test process_path_staging_test.cpp)
astia_add_test_label(astia_process_path_staging_test "deterministic;proc")
astia_add_host_test(astia_fchdir_access_test fchdir_access_test.cpp)
astia_add_test_label(astia_fchdir_access_test "deterministic;proc;fs")
astia_add_host_test(astia_rcu_tree_test rcu_tree_test.cpp)
target_link_libraries(astia_rcu_tree_test PRIVATE Threads::Threads)
astia_add_test_label(astia_rcu_tree_test "deterministic;core")
astia_add_host_test(astia_sysvars_test
        sysvars_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/registry.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/string.cpp)
astia_add_test_label(astia_sysvars_test "deterministic;core")
# cwd_context reaches the arena through path_service's heap-backed scratch, so
# it uses the same fixed-window registration as the other arena tests.
astia_add_arena_test(astia_cwd_context_test
        cwd_context_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/cwd_context.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/path_service.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        support/arena.cpp
        support/resume_queue_host.cpp)
target_compile_options(astia_cwd_context_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(astia_cwd_context_test PRIVATE -Wl,--gc-sections)
astia_add_host_test(astia_tty_test
        tty_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
)
target_compile_definitions(astia_tty_test PRIVATE ASTIA_TTY_HOST_TEST=1)
target_include_directories(astia_tty_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_add_host_test(astia_uart_hw_test uart_hw_test.cpp)
astia_add_host_test(astia_uart16550_test
        uart16550_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/uart16550_tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
)
target_compile_options(astia_uart16550_test PRIVATE -ffunction-sections -fdata-sections)
target_compile_definitions(astia_uart16550_test PRIVATE ASTIA_UART16550_HOST_TEST=1)
target_link_options(astia_uart16550_test PRIVATE -Wl,--gc-sections)
target_include_directories(astia_uart16550_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_add_host_test(astia_pty_test
        pty_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/pty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        )
target_include_directories(astia_pty_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_add_host_test(astia_virtual_tty_test
        virtual_tty_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/console.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/virtual_tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp)
target_include_directories(astia_virtual_tty_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_add_host_test(astia_framebuffer_test
        framebuffer_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/psf_font.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/framebuffer_renderer.cpp)
astia_add_host_test(astia_acpi_hpet_test
        acpi_hpet_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi/hpet.cpp)
target_include_directories(astia_acpi_hpet_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/acpi)
astia_add_host_test(astia_gfx_blit_test
        gfx_blit_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx/device.cpp)
astia_add_host_test(astia_gfx_i915_cmd_test
        gfx_i915_cmd_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx/i915/i915_cmd.cpp)
target_include_directories(astia_gfx_i915_cmd_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx/i915)
astia_add_arena_test(astia_gfx_file_test
        gfx_file_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx/gfx_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/arena.cpp
        support/interrupts_host.cpp
        support/resume_queue_host.cpp)
target_link_libraries(astia_gfx_file_test PRIVATE fs)
target_include_directories(astia_gfx_file_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx)

astia_add_host_test(astia_vblank_timer_test
        vblank_timer_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx/vblank_timer.cpp)
target_include_directories(astia_vblank_timer_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/gfx)
astia_add_test_label(astia_vblank_timer_test "deterministic;gfx;host")
target_include_directories(astia_framebuffer_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty)
astia_add_host_test(astia_pseudo_test
        pseudo_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/pseudo.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/csprng.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/entropy_pool.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/crypto/random.cpp
        support/entropy_host.cpp
)
target_include_directories(astia_pseudo_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)

astia_add_host_test(astia_blkdev_test
        blkdev_test.cpp
        support/interrupts_host.cpp
        support/resume_queue_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp)
target_include_directories(astia_blkdev_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
target_compile_definitions(astia_blkdev_test PRIVATE ASTIA_BLK_CACHE_TEST=1)
target_compile_options(astia_blkdev_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(astia_blkdev_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_blkdev_test PRIVATE Threads::Threads)

astia_add_host_test(astia_device_class_names_test
        device_class_names_test.cpp)

astia_add_host_test(astia_device_test
        device_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/resume_queue_host.cpp)
target_sources(astia_device_test PRIVATE
        $<TARGET_OBJECTS:astia_host_file_runtime>)
target_compile_definitions(astia_device_test PRIVATE ASTIA_HOST_TEST=1)
target_compile_options(astia_device_test PRIVATE
        -fno-pie -fno-rtti -ffunction-sections -fdata-sections)
target_link_options(astia_device_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")
target_link_libraries(astia_device_test PRIVATE Threads::Threads)
astia_remove_test_label(astia_device_test "sanitizer-host")
astia_add_test_label(astia_device_test "sanitizer-host-partial")

astia_add_host_test(astia_pci_mmio_region_test pci_mmio_region_test.cpp)

astia_add_host_test(astia_pci_core_test
        pci_core_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/pci.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/pci_ecam.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
target_include_directories(astia_pci_core_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)

astia_add_host_test(astia_pci_test
        pci_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/pci.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/pci_ecam.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/mmio.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/mmio_host.cpp)
target_compile_definitions(astia_pci_test PRIVATE ASTIA_HOST_TEST=1)
target_include_directories(astia_pci_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)

add_executable(astia_pci_irq_test
        pci_irq_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/pci_irq.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        support/main.cpp
        support/di_host.cpp
        support/cpu_relax_host.cpp
        support/freestanding_new.cpp)
set_target_properties(astia_pci_irq_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_pci_irq_test PRIVATE c)
target_include_directories(astia_pci_irq_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/support ${_astia_test_includes})
target_compile_options(astia_pci_irq_test PRIVATE
        -fno-threadsafe-statics -ffunction-sections -fdata-sections)
target_link_options(astia_pci_irq_test PRIVATE -Wl,--gc-sections)
astia_apply_host_sanitizers(astia_pci_irq_test)
if (ASTIA_HOST_TEST_LAUNCHER)
    add_test(NAME astia_pci_irq_test
            COMMAND ${ASTIA_HOST_TEST_LAUNCHER} $<TARGET_FILE:astia_pci_irq_test>)
else ()
    add_test(NAME astia_pci_irq_test COMMAND astia_pci_irq_test)
endif ()
astia_add_test_label(astia_pci_irq_test "host;deterministic")

astia_add_host_test(astia_panic_report_test
        panic_report_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dbg/panic_report.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/debug/panic_format.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64/panic_format.cpp)
target_include_directories(astia_panic_report_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/debug
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/aarch64
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/x86_64
        ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/aarch64)

astia_add_host_test(astia_driver_manager_test
        driver_manager_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
target_include_directories(astia_driver_manager_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)

astia_add_host_test(astia_di_test di_test.cpp)

astia_add_host_test(astia_evt_mediator_test evt_mediator_test.cpp)

astia_add_host_test(astia_hw_node_test
        hw_node_test.cpp)

astia_add_host_test(astia_platform_bus_test
        platform_bus_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/platform.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp)
astia_add_test_label(astia_platform_bus_test "hw;platform;fdt;host;deterministic")

astia_add_host_test(astia_net_test
        net_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/events.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/neighbour.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/route.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/control.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/address_helper.cpp
        support/timer_host.cpp)
target_compile_definitions(astia_net_test PRIVATE ASTIA_HOST_TEST=1)
set_tests_properties(astia_net_test PROPERTIES TIMEOUT 30)

astia_add_host_test(astia_packet_view_test
        net_packet_view_test.cpp)
set_tests_properties(astia_packet_view_test PROPERTIES TIMEOUT 30)
astia_add_test_label(astia_packet_view_test "net;host;deterministic")

astia_add_host_test(astia_route_test
        route_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/route.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/address_helper.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/control.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp)
target_link_libraries(astia_route_test PRIVATE Threads::Threads)
set_tests_properties(astia_route_test PROPERTIES TIMEOUT 30)
astia_add_test_label(astia_route_test "net;host;deterministic")

astia_add_host_test(astia_netlink_handler_test
        netlink_handler_test.cpp)
set_tests_properties(astia_netlink_handler_test PROPERTIES TIMEOUT 30)
astia_add_test_label(astia_netlink_handler_test "net;host;deterministic")

astia_add_host_test(astia_netlink_wake_test
        netlink_wake_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/control.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/route.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/address_helper.cpp)
target_compile_definitions(astia_netlink_wake_test PRIVATE ASTIA_HOST_TEST=1)
set_tests_properties(astia_netlink_wake_test PROPERTIES TIMEOUT 30)
astia_add_test_label(astia_netlink_wake_test "net;host;deterministic")

astia_add_host_test(astia_net_control_test
        net_control_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/control.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/net.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/route.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/net/address_helper.cpp)
target_compile_definitions(astia_net_control_test PRIVATE ASTIA_HOST_TEST=1)
set_tests_properties(astia_net_control_test PROPERTIES TIMEOUT 30)
astia_add_test_label(astia_net_control_test "net;host;deterministic")

astia_add_host_test(astia_mpmc_queue_test mpmc_queue_test.cpp)
target_link_libraries(astia_mpmc_queue_test PRIVATE Threads::Threads)
astia_add_host_test(astia_rcu_domain_test rcu_domain_test.cpp)

add_test(NAME astia_target_configuration
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -DCMAKE_CURRENT_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/target_config_test.cmake)

add_test(NAME astia_selftest_arch_boundary
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/selftest_arch_boundary_test.cmake)

add_test(NAME astia_platform_api_regression
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -DASTIA_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DASTIA_PLATFORM_API_TEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/platform_api_regression_test.cmake)
add_test(NAME astia_public_header_alone
        COMMAND ${CMAKE_COMMAND}
        -DARCH=${ARCH}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -DASTIA_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DASTIA_PUBLIC_HEADER_TEST_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/public-header-alone
        -DASTIA_PUBLIC_HEADER_TEST_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/public_header_alone.cpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/public_header_alone_test.cmake)
set_tests_properties(astia_public_header_alone
        PROPERTIES LABELS "kernel;headers;deterministic")

add_test(NAME astia_architecture_boundaries
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -DASTIA_ARCHITECTURE_BOUNDARIES_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/architecture_boundaries.py
        -DASTIA_PYTHON=${Python3_EXECUTABLE}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/architecture_boundaries_test.cmake)
set_tests_properties(astia_architecture_boundaries
        PROPERTIES LABELS "kernel;architecture;deterministic")

if (DEFINED ASTIA_AARCH64_VIRT_CXX_COMPILER AND
        ASTIA_AARCH64_VIRT_CXX_COMPILER)
    set(ASTIA_ARCH_MATRIX_AARCH64_CXX
            "${ASTIA_AARCH64_VIRT_CXX_COMPILER}")
else ()
    find_program(ASTIA_ARCH_MATRIX_AARCH64_CXX
            NAMES aarch64-linux-gnu-g++ aarch64-none-elf-g++)
endif ()
if (NOT ASTIA_ARCH_MATRIX_AARCH64_CXX)
    set(ASTIA_ARCH_MATRIX_AARCH64_CXX "")
endif ()
add_test(NAME astia_arch_include_boundaries
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_KERNEL_SOURCE_DIR=${ASTIA_KERNEL_SOURCE_DIR}
        -DASTIA_ARCH_INCLUDE_BOUNDARIES_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/arch_include_boundaries.py
        -DASTIA_PYTHON=${Python3_EXECUTABLE}
        -DASTIA_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DASTIA_AARCH64_CXX_COMPILER=${ASTIA_ARCH_MATRIX_AARCH64_CXX}
        -DASTIA_ARCH_INCLUDE_BOUNDARIES_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/arch-include-boundaries
        -P ${CMAKE_CURRENT_SOURCE_DIR}/arch_include_boundaries_test.cmake)
set_tests_properties(astia_arch_include_boundaries
        PROPERTIES LABELS "kernel;architecture;headers;deterministic"
        TIMEOUT 120)

add_test(NAME astia_atomic_builtin_boundary
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/atomic_builtin_boundary.py
                --root ${ASTIA_SOURCE_TREE_ROOT}
                --self-test)
set_tests_properties(astia_atomic_builtin_boundary
        PROPERTIES LABELS "kernel;atomic;deterministic;core")

add_test(NAME astia_experimental_core_removal
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_REPO_ROOT=${ASTIA_SOURCE_TREE_ROOT}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/experimental_core_removal_test.cmake)
set_tests_properties(astia_experimental_core_removal
        PROPERTIES LABELS "kernel;deterministic")

add_test(NAME astia_kernel_warning_flags
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_MODE=kernel
        -DASTIA_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/warning-regression/kernel
        -DASTIA_COMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json
        -P ${CMAKE_CURRENT_SOURCE_DIR}/production_warning_flags_test.cmake)
add_test(NAME astia_virtio_blk_warning_flags
        COMMAND ${CMAKE_COMMAND}
        -DASTIA_MODE=module_cxx
        -DASTIA_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/warning-regression/virtio_blk.o
        -DASTIA_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        -DASTIA_KERNEL_INCLUDE=${ASTIA_KERNEL_SOURCE_DIR}/include
        -DASTIA_ARCH=${ARCH}
        -DASTIA_SOURCE=${ASTIA_KERNEL_SOURCE_DIR}/modules/virtio-blk/virtio_blk.cpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/production_warning_flags_test.cmake)

# --- ELF fixtures: compile real images with the host toolchain and byte-embed
# them, so the loader sees genuine gcc output rather than hand-written ELF.
set(_fix_dir ${ASTIA_TEST_FIXTURES_DIR})
file(MAKE_DIRECTORY ${_fix_dir})
set(ASTIA_MODULES_SOURCE_DIR ${ASTIA_KERNEL_SOURCE_DIR}/modules)

# Embed an object as a C++ TU exposing `unsigned char <blob_name>[]` + `_len`.
function(astia_embed_blob out_cpp obj_path blob_name)
    set(_cpp ${obj_path}.cpp)
    astia_fixture_dep(_obj_dep ${obj_path})
    add_custom_command(
            OUTPUT ${_cpp}
            COMMAND ${CMAKE_COMMAND} -E env
                    XXD=${ASTIA_XXD}
                    sh ${CMAKE_CURRENT_SOURCE_DIR}/embed_blob.sh
                    ${obj_path} ${blob_name} ${_cpp}
            DEPENDS ${_obj_dep} ${obj_path} ${CMAKE_CURRENT_SOURCE_DIR}/embed_blob.sh
            COMMENT "Embedding ${blob_name}"
            VERBATIM
    )
    add_custom_target(astia_embed_${blob_name} DEPENDS ${_cpp})
    set_property(GLOBAL PROPERTY "ASTIA_EMBED_PRODUCER_${_cpp}"
            astia_embed_${blob_name})
    set(${out_cpp} ${_cpp} PARENT_SCOPE)
endfunction()

# ET_REL module fixtures: real compiler output with a task-shaped
# module_main ABI. All fixtures share the same freestanding flags and include
# path so a fixture never drifts from the module ABI it exercises.
set(ASTIA_ET_REL_FIXTURE_FLAGS
        -std=c++20 -c -ffreestanding -fno-pic -fno-pie -mcmodel=large
        -fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-stack-protector
        -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1
        -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH})

function(astia_add_et_rel_fixture name source)
    set(_obj ${_fix_dir}/${name}.o)
    astia_add_compile_command(${_obj}
            COMMAND ${CMAKE_CXX_COMPILER} ${ASTIA_ET_REL_FIXTURE_FLAGS}
                    -o ${_obj} ${source}
            DEPENDS ${source}
            COMMENT "Compiling ET_REL fixture ${name}")
    astia_embed_blob(_${name}_cpp ${_obj} ${name}_blob)
    set(_${name}_cpp ${_${name}_cpp} PARENT_SCOPE)
endfunction()

astia_add_et_rel_fixture(hello_mod
        ${ASTIA_MODULES_SOURCE_DIR}/tests/hello_mod.cpp)
astia_add_et_rel_fixture(module_symbols
        ${CMAKE_CURRENT_SOURCE_DIR}/module_symbols.cpp)
astia_add_et_rel_fixture(module_priority_malformed
        ${CMAKE_CURRENT_SOURCE_DIR}/module_priority_malformed_fixture.cpp)
astia_add_et_rel_fixture(module_priority_overflow
        ${CMAKE_CURRENT_SOURCE_DIR}/module_priority_overflow_fixture.cpp)
foreach(_astia_priority_trailing_dot_fixture init fini)
    astia_add_et_rel_fixture(
            module_priority_${_astia_priority_trailing_dot_fixture}_trailing_dot
            ${CMAKE_CURRENT_SOURCE_DIR}/module_priority_${_astia_priority_trailing_dot_fixture}_trailing_dot_fixture.cpp)
endforeach()
astia_add_et_rel_fixture(module_lifecycle
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_fixture.cpp)
astia_add_et_rel_fixture(module_lifecycle_atexit
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_atexit_fixture.cpp)
astia_add_et_rel_fixture(module_lifecycle_async
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_async_fixture.cpp)
astia_add_et_rel_fixture(module_device_file
        ${CMAKE_CURRENT_SOURCE_DIR}/module_device_file_fixture.cpp)
astia_add_et_rel_fixture(module_sync_entry
        ${CMAKE_CURRENT_SOURCE_DIR}/module_sync_entry_fixture.cpp)
foreach(_lifecycle_extra_fixture limit dso)
    astia_add_et_rel_fixture(module_lifecycle_${_lifecycle_extra_fixture}
            ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_${_lifecycle_extra_fixture}_fixture.cpp)
endforeach()

astia_add_compile_command(${_fix_dir}/module_lifecycle_no_fini.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_lifecycle_no_fini.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_no_fini_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_no_fini_fixture.cpp
        COMMENT "Compiling ET_REL no-fini lifecycle fixture")
astia_embed_blob(_lifecycle_no_fini_fixture_cpp
        ${_fix_dir}/module_lifecycle_no_fini.km module_lifecycle_no_fini_blob)

astia_add_compile_command(${_fix_dir}/module_lifecycle_reloc32.o
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=small -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_lifecycle_reloc32.o
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_reloc32_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_reloc32_fixture.cpp
        COMMENT "Compiling ET_REL 32-bit-absolute relocation fixture")
astia_embed_blob(_lifecycle_reloc32_fixture_cpp
        ${_fix_dir}/module_lifecycle_reloc32.o module_lifecycle_reloc32_blob)

astia_add_compile_command(${_fix_dir}/module_lifecycle_module_api.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_lifecycle_module_api.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_module_api_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_module_api_fixture.cpp
        COMMENT "Compiling ET_REL module API lifecycle fixture")
astia_embed_blob(_lifecycle_module_api_fixture_cpp
        ${_fix_dir}/module_lifecycle_module_api.km module_lifecycle_module_api_blob)
astia_add_compile_command(${_fix_dir}/module_intermodule_provider.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_intermodule_provider.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_intermodule_provider_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_intermodule_provider_fixture.cpp
        COMMENT "Compiling ET_REL inter-module provider fixture")
astia_embed_blob(_intermodule_provider_fixture_cpp
        ${_fix_dir}/module_intermodule_provider.km module_intermodule_provider_blob)

astia_add_compile_command(${_fix_dir}/module_intermodule_consumer.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_intermodule_consumer.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_intermodule_consumer_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_intermodule_consumer_fixture.cpp
        COMMENT "Compiling ET_REL inter-module consumer fixture")
astia_embed_blob(_intermodule_consumer_fixture_cpp
        ${_fix_dir}/module_intermodule_consumer.km module_intermodule_consumer_blob)


astia_add_compile_command(${_fix_dir}/module_lifecycle_priority.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_lifecycle_priority.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_priority_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_priority_fixture.cpp
        COMMENT "Compiling ET_REL lifecycle priority fixture")
astia_embed_blob(_lifecycle_priority_fixture_cpp
        ${_fix_dir}/module_lifecycle_priority.km module_lifecycle_priority_blob)

astia_add_compile_command(${_fix_dir}/module_lifecycle_wait.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_lifecycle_wait.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_wait_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_wait_fixture.cpp
        COMMENT "Compiling ET_REL lifecycle wait fixture")
astia_embed_blob(_lifecycle_wait_fixture_cpp
        ${_fix_dir}/module_lifecycle_wait.km module_lifecycle_wait_blob)

astia_add_compile_command(${_fix_dir}/module_lifecycle_reentrant.km
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
        -mcmodel=large -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables
        -DASTIA_MODULE_ET_REL=1 -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
        -o ${_fix_dir}/module_lifecycle_reentrant.km
        ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_reentrant_fixture.cpp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/module_lifecycle_reentrant_fixture.cpp
        COMMENT "Compiling ET_REL lifecycle reentrant fixture")
astia_embed_blob(_lifecycle_reentrant_fixture_cpp
        ${_fix_dir}/module_lifecycle_reentrant.km module_lifecycle_reentrant_blob)

# Compile-only target: these fixtures are normally built by the custom
# ET_REL commands above, which do not appear in compile_commands.json.  The
# object library supplies valid compilation-database entries for clang-tidy
# without linking the fixture symbols into any test binary.
add_library(astia_module_lifecycle_fixture_compile_db OBJECT
        module_lifecycle_async_fixture.cpp
        module_lifecycle_reentrant_fixture.cpp
        module_lifecycle_wait_fixture.cpp
        module_lifecycle_module_api_fixture.cpp
        module_lifecycle_reloc32_fixture.cpp
        module_device_file_fixture.cpp
        module_sync_entry_fixture.cpp)
target_compile_options(astia_module_lifecycle_fixture_compile_db PRIVATE
        -ffreestanding -fno-pic -fno-pie -mcmodel=large
        -fno-exceptions -fno-rtti -fno-use-cxa-atexit
        -DASTIA_MODULE_ET_REL=1
        -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH})

# Compile-only target: the dl boot fixtures are built by custom commands in
# the QEMU initrd rule, which do not appear in compile_commands.json.  Keep
# this at directory scope so the entries exist even when QEMU is not found;
# nothing links these objects.
if(EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/../dl")
add_library(astia_dl_boot_fixture_compile_db OBJECT
        fixture_gnu.c
        fixture_semihash.c
        fixture_ifunc.c
        fixture_dynamic_tls.c
        interp_gnu.c
        interp_relative_ro.c
        interp_relro.c
        interp_tpoff32.c
        interp_ifunc.c
        dl_fixture.c
        dl_fixture_dep.c
        dl_fixture_global.c
        dl_fixture_nd.c
        dl_fixture_user.c
        dl_fixture_ctor.c
        dl_ctor_dep.c
        dl_ctor_fini.c
        dl_dep_base.c
        dl_dep_b.c
        dl_dep_c.c
        dl_dep_a.c
        interp_dlopen.c
        interp_dyntls.c
        interp_copy.c
        interp_copy_lib.c
        fixture_versions.c
        interp_ver.c
        fixture_badver.c
        interp_badver.c)
target_include_directories(astia_dl_boot_fixture_compile_db PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include)
target_compile_options(astia_dl_boot_fixture_compile_db PRIVATE
        -ffreestanding -fno-builtin -fno-stack-protector
        -fno-asynchronous-unwind-tables -mno-red-zone)
endif()

# ET_DYN (PIE) executable: self-contained, entry at fixture_entry, with a data
# pointer that forces an R_X86_64_RELATIVE dynamic relocation.
astia_add_compile_command(${_fix_dir}/fixture_dyn.so
        COMMAND ${CMAKE_C_COMPILER} -shared -fPIC -nostdlib -O0
        -Wl,-e,fixture_entry
        -o ${_fix_dir}/fixture_dyn.so ${CMAKE_CURRENT_SOURCE_DIR}/fixture_exec.c
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fixture_exec.c
        COMMENT "Compiling ET_DYN fixture fixture_dyn.so")
astia_add_fixture_producer(astia_fixture_dyn ${_fix_dir}/fixture_dyn.so)
astia_embed_blob(_fixture_dyn_cpp ${_fix_dir}/fixture_dyn.so fixture_dyn_blob)

# PIE executable without dynamic relocations: the host exec transaction test
# loads it without an active user page table.
astia_add_compile_command(${_fix_dir}/fixture_plain.so
        COMMAND ${CMAKE_C_COMPILER} -shared -fPIC -nostdlib -O0
        -Wl,-e,plain_entry
        -o ${_fix_dir}/fixture_plain.so ${CMAKE_CURRENT_SOURCE_DIR}/fixture_plain.c
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fixture_plain.c
        COMMENT "Compiling ET_DYN fixture fixture_plain.so")
astia_add_fixture_producer(astia_fixture_plain ${_fix_dir}/fixture_plain.so)
astia_embed_blob(_fixture_plain_cpp ${_fix_dir}/fixture_plain.so fixture_plain_blob)

# ET_EXEC (fixed-address) executable, linked at 0x10000000.
astia_add_compile_command(${_fix_dir}/fixture_exec.elf
        COMMAND ${CMAKE_C_COMPILER} -nostdlib -O0 -Wl,-no-pie
        -Wl,-Ttext-segment=0x10000000 -Wl,-e,fixture_entry
        -o ${_fix_dir}/fixture_exec.elf ${CMAKE_CURRENT_SOURCE_DIR}/fixture_exec.c
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/fixture_exec.c
        COMMENT "Compiling ET_EXEC fixture fixture_exec.elf")
astia_add_fixture_producer(astia_fixture_exec ${_fix_dir}/fixture_exec.elf)
astia_embed_blob(_fixture_exec_cpp ${_fix_dir}/fixture_exec.elf fixture_exec_blob)

# elf: the generic loader, exercised end-to-end against all three fixtures.
astia_add_host_test(astia_elf_test
        elf_test.cpp
        ${_hello_mod_cpp}
        ${_module_symbols_cpp}
        ${_module_priority_malformed_cpp}
        ${_module_priority_overflow_cpp}
        ${_module_priority_init_trailing_dot_cpp}
        ${_module_priority_fini_trailing_dot_cpp}
        ${_module_sync_entry_cpp}
        ${_fixture_dyn_cpp}
        ${_fixture_exec_cpp}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
        ${_lifecycle_reloc32_fixture_cpp}
)

# riscv: the R_RISCV relocation cases are selected by the port macro, which an
# x86_64 host build leaves unset.  This target rebuilds the shipping loader
# sources for the RISC-V32 port and drives synthetic ET_REL objects through
# them, so the shared RISC-V relocation code runs on the host.
astia_add_host_test(astia_elf_riscv_reloc_test
        elf_riscv_reloc_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_compile_definitions(astia_elf_riscv_reloc_test PRIVATE ASTIA_ELF_TEST_RISCV32=1)
astia_add_test_label(astia_elf_riscv_reloc_test "elf;riscv;host;deterministic")

# mips: the R_MIPS relocation cases are selected by the port macro, which an
# x86_64 host build leaves unset.  This target rebuilds the shipping loader
# sources for the MIPS O32 port and drives synthetic ET_REL objects through
# them, so the shared MIPS relocation code runs on the host.
astia_add_host_test(astia_elf_mips_reloc_test
        elf_mips_reloc_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_compile_definitions(astia_elf_mips_reloc_test PRIVATE ASTIA_ELF_TEST_MIPS32=1)
astia_add_test_label(astia_elf_mips_reloc_test "elf;mips;host;deterministic")

# mips64: the same shared MIPS relocation code rebuilt for the N64 port, which
# selects Elf64_Rel for SHT_REL instead of the RELA-only default.  The test
# drives synthetic big-endian ELF64 ET_REL objects through load_relocatable.
astia_add_host_test(astia_elf_mips64_reloc_test
        elf_mips64_reloc_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_compile_definitions(astia_elf_mips64_reloc_test PRIVATE ASTIA_ELF_TEST_MIPS64=1)
astia_add_test_label(astia_elf_mips64_reloc_test "elf;mips;host;deterministic")

# ppc32: the REL24 stub reservation is compiled only for the PowerPC port, so
# this target rebuilds the shipping loader for PPC32 on the host and checks
# both the no-addend and the addend branch forms.
astia_add_host_test(astia_elf_ppc_reloc_test
        elf_ppc_reloc_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_compile_definitions(astia_elf_ppc_reloc_test PRIVATE ASTIA_ELF_TEST_PPC32=1)
astia_add_test_label(astia_elf_ppc_reloc_test "elf;ppc;host;deterministic")

# ppc64: the REL24 byte-displacement encoding and the cross-TOC stub
# reservation live in the PowerPC port code, which an x86_64 host build
# compiles out.  This target rebuilds the shipping loader for PPC64 on the
# host and drives big-endian ELF64 ET_REL objects through it.
astia_add_host_test(astia_elf_ppc64_reloc_test
        elf_ppc64_reloc_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_compile_definitions(astia_elf_ppc64_reloc_test PRIVATE ASTIA_ELF_TEST_PPC64=1)
astia_add_test_label(astia_elf_ppc64_reloc_test "elf;ppc;host;deterministic")
astia_add_arena_test(astia_tlb_pair_test
        tlb_pair_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips/tlb_pair.cpp
)
target_include_directories(astia_tlb_pair_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips)
astia_add_test_label(astia_tlb_pair_test "deterministic;mips")

astia_add_arena_test(astia_mips_page_table_test
        mips_page_table_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips/page_table.cpp
)
target_include_directories(astia_mips_page_table_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/common/mips)
astia_add_test_label(astia_mips_page_table_test "deterministic;mips")

# sparc: the R_SPARC relocation cases are selected by the port macro, which an
# x86_64 host build leaves unset.  This target rebuilds the shipping loader
# sources for the SPARC V8 port and drives synthetic big-endian ELF32 ET_REL
# objects through them, so the shared SPARC relocation code runs on the host.
astia_add_host_test(astia_elf_sparc_reloc_test
        elf_sparc_reloc_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_compile_definitions(astia_elf_sparc_reloc_test PRIVATE ASTIA_ELF_TEST_SPARC32=1)
astia_add_test_label(astia_elf_sparc_reloc_test "elf;sparc;host;deterministic")

add_subdirectory(initrd)
astia_embed_blob(_initrd_newc_cpp ${_fix_dir}/initrd_newc.cpio initrd_newc_blob)

add_custom_command(
        OUTPUT ${_fix_dir}/initrd_crc.cpio
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}
        COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_initrd.sh crc
                ${_fix_dir}/initrd_crc.cpio
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_initrd.sh
        COMMENT "Building crc initrd fixture"
)
astia_add_fixture_producer(astia_fixture_initrd_crc ${_fix_dir}/initrd_crc.cpio)
astia_embed_blob(_initrd_crc_cpp ${_fix_dir}/initrd_crc.cpio initrd_crc_blob)

add_custom_command(
        OUTPUT ${_fix_dir}/initrd_newc.cpio.gz
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh gzip
                ${ASTIA_GZIP} ${_fix_dir}/initrd_newc.cpio
                ${_fix_dir}/initrd_newc.cpio.gz
        DEPENDS ${_fix_dir}/initrd_newc.cpio
                astia_fixture_initrd_newc
                ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh
        COMMENT "Building gzip initrd fixture"
)
astia_add_fixture_producer(astia_fixture_initrd_gzip ${_fix_dir}/initrd_newc.cpio.gz)
astia_embed_blob(_initrd_gzip_cpp ${_fix_dir}/initrd_newc.cpio.gz initrd_gzip_blob)

add_custom_command(
        OUTPUT ${_fix_dir}/initrd_newc.cpio.zst
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh zstd
                ${ASTIA_ZSTD} ${_fix_dir}/initrd_newc.cpio
                ${_fix_dir}/initrd_newc.cpio.zst
        DEPENDS ${_fix_dir}/initrd_newc.cpio
                astia_fixture_initrd_newc
                ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh
        COMMENT "Building zstd initrd fixture"
)
astia_add_fixture_producer(astia_fixture_initrd_zstd ${_fix_dir}/initrd_newc.cpio.zst)
astia_embed_blob(_initrd_zstd_cpp ${_fix_dir}/initrd_newc.cpio.zst initrd_zstd_blob)

add_custom_command(
        OUTPUT ${_fix_dir}/initrd_newc_nosize.cpio.zst
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh zstd-nosize
                ${ASTIA_ZSTD} ${_fix_dir}/initrd_newc.cpio
                ${_fix_dir}/initrd_newc_nosize.cpio.zst
        DEPENDS ${_fix_dir}/initrd_newc.cpio
                astia_fixture_initrd_newc
                ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh
        COMMENT "Building zstd initrd fixture without a content size"
)
astia_add_fixture_producer(astia_fixture_initrd_zstd_nosize
        ${_fix_dir}/initrd_newc_nosize.cpio.zst)
astia_embed_blob(_initrd_zstd_nosize_cpp
        ${_fix_dir}/initrd_newc_nosize.cpio.zst initrd_zstd_nosize_blob)

astia_add_host_test(astia_initrd_test
        initrd_test.cpp
        ${_initrd_newc_cpp}
        ${_initrd_crc_cpp}
        ${_initrd_gzip_cpp}
        ${_initrd_zstd_cpp}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/initrd/initrd.cpp
)

set(_initrd_decoder_third_party ${ASTIA_VENDOR_DIR})
set(_initrd_decoder_sources
        ${ASTIA_KERNEL_SOURCE_DIR}/src/initrd/initrd.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/initrd/decompress.cpp
        ${_initrd_decoder_third_party}/zstd/zstddeclib.c
        ${_initrd_decoder_third_party}/miniz/miniz_tinfl.c
)
astia_add_host_test(astia_initrd_decompress_test
        initrd_decompress_test.cpp
        ${_initrd_decoder_sources}
        ${_initrd_newc_cpp}
        ${_initrd_gzip_cpp}
        ${_initrd_zstd_cpp}
        ${_initrd_zstd_nosize_cpp}
)
target_include_directories(astia_initrd_decompress_test PRIVATE
        ${_initrd_decoder_third_party}/zstd
        ${_initrd_decoder_third_party}/miniz
)
target_compile_definitions(astia_initrd_decompress_test PRIVATE
        MINIZ_NO_MALLOC
        MINIZ_NO_STDIO
        MINIZ_NO_TIME
        MINIZ_NO_ARCHIVE_APIS
        XXH_NO_STDLIB
)
set_source_files_properties(${_initrd_decoder_third_party}/zstd/zstddeclib.c
        ${_initrd_decoder_third_party}/miniz/miniz_tinfl.c
        PROPERTIES
        INCLUDE_DIRECTORIES ${_initrd_decoder_third_party}/compat
        COMPILE_OPTIONS "-fno-sanitize=all"
)

# The initrd VFS allocation-failure path needs the kernel allocator itself, so
# this target deliberately omits the host new shim: `new` returns null exactly
# as it does in the kernel when the heap is exhausted.
add_executable(astia_initrd_fs_test
        initrd_fs_test.cpp
        support/arena.cpp
        support/interrupts_host.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
)
set_target_properties(astia_initrd_fs_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_initrd_fs_test PRIVATE c astia_test_support fs)
target_include_directories(astia_initrd_fs_test PRIVATE ${_astia_test_includes}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
target_compile_options(astia_initrd_fs_test PRIVATE
        -fno-rtti -fno-threadsafe-statics -fno-pie)
target_link_options(astia_initrd_fs_test PRIVATE
        "-Wl,-no-pie"
        "-Wl,--defsym=__kernel_start=0x08000000"
        "-Wl,--defsym=__kernel_end=0x08002000")
astia_apply_host_sanitizers(astia_initrd_fs_test)
add_test(NAME astia_initrd_fs_test
        COMMAND ${ASTIA_ARENA_TEST_LAUNCHER} $<TARGET_FILE:astia_initrd_fs_test>)
astia_add_test_label(astia_initrd_fs_test "sanitizer-host-partial;filesystem")

# mod: the linked kernel symbol resolver (the ELF loader itself is covered by astia_elf_test).
astia_add_host_test(astia_mod_test
        mod_test.cpp
        kernel_symbol_table_fixture.S
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/exports.cpp
)

astia_add_host_test(astia_module_msix_test
        module_msix_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/pci_msix.cpp
)
target_compile_options(astia_module_msix_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_module_msix_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")

astia_add_host_test(astia_module_msi_test
        module_msi_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/pci_msi.cpp
)
target_compile_options(astia_module_msi_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_module_msi_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")

astia_add_host_test(astia_module_lifecycle_test
         module_lifecycle_test.cpp
         support/module_frames_host.cpp
         ${_module_lifecycle_cpp}
         ${_module_lifecycle_atexit_cpp}
         ${_module_lifecycle_limit_cpp}
         ${_module_lifecycle_dso_cpp}
         ${_module_lifecycle_async_cpp}
        ${_lifecycle_no_fini_fixture_cpp}
         ${_lifecycle_priority_fixture_cpp}
         ${_lifecycle_wait_fixture_cpp}
         ${_lifecycle_reentrant_fixture_cpp}
         ${_lifecycle_module_api_fixture_cpp}
         ${_lifecycle_reloc32_fixture_cpp}
         ${_intermodule_provider_fixture_cpp}
         ${_intermodule_consumer_fixture_cpp}
         ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/module.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/module_symbols.cpp
         ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/irq_route.cpp
         ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
         module_cxxabi_host_test.cpp
         ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
         support/resume_queue_host.cpp
         ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_link_libraries(astia_module_lifecycle_test PRIVATE Threads::Threads)
target_compile_options(astia_module_lifecycle_test PRIVATE
        -ffunction-sections -fdata-sections)
target_compile_definitions(astia_module_lifecycle_test PRIVATE
        ASTIA_MODULE_HOST_TEST=1)
target_link_options(astia_module_lifecycle_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")

astia_add_arena_test(astia_module_device_file_test
        module_device_file_test.cpp
        ${_module_device_file_cpp}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/module.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/module_symbols.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/irq_route.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/exports.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
        support/interrupts_host.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp)
target_link_libraries(astia_module_device_file_test PRIVATE fs Threads::Threads)
target_compile_options(astia_module_device_file_test PRIVATE
        -ffunction-sections -fdata-sections)
target_compile_definitions(astia_module_device_file_test PRIVATE
        ASTIA_MODULE_HOST_TEST=1)
target_link_options(astia_module_device_file_test PRIVATE "-Wl,--gc-sections")

astia_add_host_test(astia_module_syscall_test
        module_syscall_test.cpp
        module_syscall_host.cpp
        support/module_frames_host.cpp
        ${_lifecycle_no_fini_fixture_cpp}
        ${_fixture_dyn_cpp}
        ${_fixture_exec_cpp}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/module.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/module_symbols.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw/driver.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/syscalls/modopen.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/syscalls/modls.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/syscalls/modstat.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mod/syscalls/modclose.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/dispatch.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/sys/syscall.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
)
target_link_libraries(astia_module_syscall_test PRIVATE Threads::Threads)
target_compile_options(astia_module_syscall_test PRIVATE
        -ffunction-sections -fdata-sections)
target_compile_definitions(astia_module_syscall_test PRIVATE
        ASTIA_MODULE_HOST_TEST=1)
# Discovery walks the astia_syscall_handlers section, which --gc-sections
# drops for executable targets.  Keep the section only for this test target.
target_link_options(astia_module_syscall_test PRIVATE
        "-Wl,-no-pie" "-Wl,--gc-sections")
add_test(NAME astia_kernel_symbol_visibility
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/symbol_table_visibility_test.py
                ${CMAKE_CXX_COMPILER}
                ${ASTIA_KERNEL_SOURCE_DIR}/scripts/generate_module_symbols.py)

astia_add_host_test(astia_ext4_test
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/reader.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/disk.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/extent.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/indirect.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/hash.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/journal.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
)
target_include_directories(astia_ext4_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4)
find_program(ASTIA_MKFS_EXT4 mkfs.ext4)
find_program(ASTIA_E2FSCK e2fsck)
if (ASTIA_MKFS_EXT4 AND ASTIA_E2FSCK)
    set(_ext4_real_fixture ${CMAKE_CURRENT_BINARY_DIR}/fixtures/ext4-metadata-csum.img)
    add_custom_command(
            OUTPUT ${_ext4_real_fixture}
            COMMAND ${CMAKE_COMMAND} -E make_directory
                    ${CMAKE_CURRENT_BINARY_DIR}/fixtures
            COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/make_ext4_fixture.sh
                    ${_ext4_real_fixture}
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/make_ext4_fixture.sh
            COMMENT "Building metadata-checksummed ext4 fixture"
            VERBATIM
    )
    add_custom_target(astia_ext4_real_fixture DEPENDS ${_ext4_real_fixture})
    add_executable(astia_ext4_real_test
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/real_test.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/reader.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/disk.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/extent.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/indirect.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/space.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/hash.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/journal.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
            support/cpu_relax_host.cpp
            support/interrupts_host.cpp
            support/platform_host.cpp
    )
    set_target_properties(astia_ext4_real_test PROPERTIES LINK_OPTIONS "")
    astia_apply_host_sanitizers(astia_ext4_real_test)
    target_include_directories(astia_ext4_real_test PRIVATE
            ${_astia_test_includes}
            ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4)
    add_dependencies(astia_ext4_real_test astia_ext4_real_fixture)
    add_test(NAME astia_ext4_real_test
            COMMAND astia_ext4_real_test ${_ext4_real_fixture})
    astia_add_test_label(astia_ext4_real_test "sanitizer-host")
endif ()

# memory.cpp is the code under test here, so it overrides the host libc's
# symbols; -fno-builtin stops the compiler rewriting our loops back into calls.
astia_add_arena_test(astia_terminal_name_test
        terminal_name_test.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/open_file.cpp
        support/interrupts_host.cpp
)

astia_add_host_test(astia_memory_test memory_test.cpp ${ASTIA_KERNEL_SOURCE_DIR}/src/lib/memory.cpp)
set_source_files_properties(${ASTIA_KERNEL_SOURCE_DIR}/src/lib/memory.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-builtin")

# Substrate-bound logic: allocator and page_map treat physical addresses
# as pointers. Back a fixed mmap'd window with real memory (support/arena.cpp)
# and inject symbols the allocator reserves. The addresses must match
# astia_test::arena_base / kernel_image_size in support/arena.hpp.

astia_add_arena_test(astia_exec_rollback_test
        exec_rollback_test.cpp
        exec_transaction_stubs.cpp
        ${_fixture_plain_cpp}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/mmap.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/hooks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/tls_arena.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/fd_table.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/elf.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/exec.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/exec/elf/loader/reloc.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
)
target_compile_options(astia_exec_rollback_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_exec_rollback_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_exec_rollback_test PRIVATE Threads::Threads)

astia_add_arena_test(astia_rcu_hashmap_test
        rcu_hashmap_test.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp)
target_link_libraries(astia_rcu_hashmap_test PRIVATE Threads::Threads)

astia_add_arena_test(astia_allocator_test
        allocator_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
target_link_libraries(astia_allocator_test PRIVATE Threads::Threads)
astia_add_test_label(astia_allocator_test "deterministic;mm")
astia_add_arena_test(astia_allocator_contiguous_sweep_test
        allocator_contiguous_sweep_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
astia_add_test_label(astia_allocator_contiguous_sweep_test "deterministic;mm")
astia_add_arena_test(astia_mm_init_test
        mm_init_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/init.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
astia_add_arena_test(astia_aarch64_boot_memory_test
        aarch64_boot_memory_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
astia_add_test_label(astia_aarch64_boot_memory_test "aarch64;host;deterministic")
astia_add_arena_test(astia_page_map_test
        page_map_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
# The 32-bit x86 page_map, compiled for the host with ASTIA_HOST_TEST.
astia_add_arena_test(astia_i686_page_map_test
        page_map_i686_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/i686/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/i686/mm/layout.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
# The fork-based death tests must fail, not hang, if a child deadlocks.
set_tests_properties(astia_i686_page_map_test PROPERTIES TIMEOUT 120)
target_link_libraries(astia_page_map_test PRIVATE Threads::Threads)
# Manual page-map benchmark; disabled in CTest, run directly with setarch -R.
astia_add_arena_test(astia_page_map_bench
        page_map_bench.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
target_link_libraries(astia_page_map_bench PRIVATE Threads::Threads)
set_tests_properties(astia_page_map_bench PROPERTIES
        DISABLED TRUE
        LABELS "bench;manual"
)
astia_add_arena_test(astia_image_map_test
        image_map_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/boot/image_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)
astia_add_arena_test(astia_address_space_test
        address_space_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
)

# The real mmap.cpp/process.cpp drive a process VMA list against the arena page
# map. Function sections drop the file, scheduler, and thread paths this test
# never reaches, so stubs only cover the handful of symbols that survive.
astia_add_arena_test(astia_process_mmap_test
        process_mmap_test.cpp
        readiness_waiter_test.cpp
        pipe_fork_test.cpp
        process_mmap_stubs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/mmap.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/fd_table.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/readiness_waiter.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/pipe.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/ipc/pipe_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/fs_io.cpp
        support/device_ready_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/resume_queue_host.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
)
target_compile_options(astia_process_mmap_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_process_mmap_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_process_mmap_test PRIVATE Threads::Threads)
astia_add_test_label(astia_process_mmap_test "deterministic;proc")

astia_add_host_test(astia_process_thread_at_test
        process_thread_at_test.cpp
        process_thread_at_fs_stub.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/limits.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/registry.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/sysvars/string.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/thread.cpp
)
target_compile_options(astia_process_thread_at_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_process_thread_at_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_process_thread_at_test PRIVATE Threads::Threads)
astia_add_test_label(astia_process_thread_at_test "deterministic;proc")

astia_add_arena_test(astia_process_credentials_test
        process_credentials_test.cpp
        process_mmap_stubs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
)
target_compile_options(astia_process_credentials_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_process_credentials_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_process_credentials_test PRIVATE Threads::Threads)
astia_add_test_label(astia_process_credentials_test "deterministic;proc")

astia_add_arena_test(astia_process_rlimit_test
        process_rlimit_test.cpp
        process_mmap_stubs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/process.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/locks.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/address_space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/page_map.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/x86_64/mm/layout.cpp
)
target_compile_options(astia_process_rlimit_test PRIVATE
        -ffunction-sections -fdata-sections)
target_link_options(astia_process_rlimit_test PRIVATE -Wl,--gc-sections)
target_link_libraries(astia_process_rlimit_test PRIVATE Threads::Threads)
astia_add_test_label(astia_process_rlimit_test "deterministic;proc")

# mm::heap: the free-list allocator over a window backed by arena frames.
astia_add_arena_test(astia_heap_test
        heap_test.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)

# The slab allocator needs a region large enough for a 64 KiB slab arena.
astia_add_arena_test(astia_heap_slab_test
        heap_slab_test.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)
astia_add_test_label(astia_heap_slab_test "deterministic;mm")

astia_add_host_test(astia_bit_test bit_test.cpp)
astia_add_test_label(astia_bit_test "deterministic;core")

astia_add_host_test(astia_input_keymap_test
        input_keymap_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/input/keymap.cpp)
target_include_directories(astia_input_keymap_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/input)
astia_add_test_label(astia_input_keymap_test "deterministic;input;host")

astia_add_host_test(astia_input_device_test
        input_device_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/input/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/input/keymap.cpp
        support/timer_host.cpp)
target_include_directories(astia_input_device_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/input)
astia_add_test_label(astia_input_device_test "deterministic;input;host")

astia_add_host_test(astia_input_event_queue_test input_event_queue_test.cpp)
target_include_directories(astia_input_event_queue_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/input)
astia_add_test_label(astia_input_event_queue_test "deterministic;input;host")

# Manual allocation benchmark; disabled in CTest, run directly with setarch -R.
astia_add_arena_test(astia_heap_bench
        heap_bench.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_heap_bench PRIVATE Threads::Threads)
set_tests_properties(astia_heap_bench PROPERTIES
        DISABLED TRUE
        LABELS "bench;manual"
)

# Manual physical frame benchmark; disabled in CTest, run directly with setarch -R.
# The low window keeps the allocator's first-fit scan realistic: the default
# 128 MiB arena would make every scan cross 32K reserved frames.
set(ASTIA_FRAME_BENCH_ARENA_BASE 0x00800000)
astia_add_arena_test(astia_allocator_bench
        allocator_bench.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ARENA_BASE ${ASTIA_FRAME_BENCH_ARENA_BASE})
target_compile_definitions(astia_allocator_bench PRIVATE
        ASTIA_BENCH_ARENA_BASE=${ASTIA_FRAME_BENCH_ARENA_BASE})
target_link_libraries(astia_allocator_bench PRIVATE Threads::Threads)
set_tests_properties(astia_allocator_bench PROPERTIES
        DISABLED TRUE
        LABELS "bench;manual"
)

# astia::strings::string allocates from mm::heap, so it runs with the heap fixture.
astia_add_arena_test(astia_string_test
        string_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/lib/string.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)

# path_index scopes names by parent id: equal names under different
# prefixes are different keys and must never match each other.
astia_add_arena_test(astia_path_index_test
        path_index_test.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        support/arena.cpp
        support/interrupts_host.cpp
)

# Path resolution uses heap-backed scratch so its frame fits the kernel's
# 16 KiB boot/thread stacks even at PATH_MAX=4096.
astia_add_arena_test(astia_path_service_test
        path_service_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/fs/path_service.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        support/arena.cpp
        support/interrupts_host.cpp
)

# mm::phys_region: region-local reference counting and the CoW
# parent/child links — no kernel-wide per-frame table anywhere.
astia_add_arena_test(astia_phys_region_test
        phys_region_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/iovec.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)

# mm::pinned_buffer: the pin contract — bounds, refusals that leave no
# trace, idempotent release, ownership transfer on move, and a pin's
# snapshot lifetime across a page-table change.
astia_add_arena_test(astia_pinned_buffer_test
        pinned_buffer_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/pinned_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)
astia_add_test_label(astia_pinned_buffer_test "mm;host;deterministic")

# One value carries the kernel address and the device-visible physical address.
astia_add_arena_test(astia_mapped_range_test
        mapped_range_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/dma_buffer.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        ${ASTIA_HEAP_SOURCES}
)
astia_add_test_label(astia_mapped_range_test "mm;host;deterministic")

# proc TLS arena: the DSO reserve is address space until a probe touches it.
astia_add_arena_test(astia_tls_arena_test
        tls_arena_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/proc/tls_arena.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)

# proc TLS clone: VMA-relative pages are translated to backing pages through
# one named conversion, including for a VMA that covers a backing subrange.
astia_add_arena_test(astia_tls_clone_test
        tls_clone_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/phys_region.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/kernel_mapping.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/interrupts_host.cpp
)
astia_add_test_label(astia_tls_clone_test "proc;host;deterministic")

astia_add_arena_test(astia_ext4_vfs_test
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/vfs_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/mount.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/quota.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/reader.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/disk.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/extent.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/indirect.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/dir.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/hash.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/journal.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/module_main.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_ext4_vfs_test PRIVATE fs)
target_compile_options(astia_ext4_vfs_test PRIVATE -fno-rtti)
target_compile_definitions(astia_ext4_vfs_test PRIVATE ASTIA_DEVFS_HOST_TEST=1)
target_include_directories(astia_ext4_vfs_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4)
astia_remove_test_label(astia_ext4_vfs_test "sanitizer-host")
astia_add_test_label(astia_ext4_vfs_test "sanitizer-host-partial")

astia_add_arena_test(astia_fat_vfs_test
        ${ASTIA_MODULES_SOURCE_DIR}/fat32/tests/vfs_test.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/fat32/mount.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/fat32/volume.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/fat32/directory.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/fat32/file.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/fat32/module_main.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_fat_vfs_test PRIVATE fs)
target_compile_options(astia_fat_vfs_test PRIVATE -fno-rtti)
target_compile_definitions(astia_fat_vfs_test PRIVATE ASTIA_DEVFS_HOST_TEST=1)
target_include_directories(astia_fat_vfs_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs
        ${ASTIA_MODULES_SOURCE_DIR}/fat32)
astia_remove_test_label(astia_fat_vfs_test "sanitizer-host")
astia_add_test_label(astia_fat_vfs_test "sanitizer-host-partial")

find_program(ASTIA_FSCK_FAT fsck.fat)
if(ASTIA_FSCK_FAT)
    add_test(NAME fat_vfs_fsck
            COMMAND sh ${ASTIA_MODULES_SOURCE_DIR}/fat32/tests/run_fsck_test.sh
                    $<TARGET_FILE:astia_fat_vfs_test>
                    ${CMAKE_CURRENT_BINARY_DIR}/fat-vfs.img)
    astia_add_test_label(fat_vfs_fsck "fat;filesystem;host")
    add_test(NAME fat_vfs_fsck16
            COMMAND sh ${ASTIA_MODULES_SOURCE_DIR}/fat32/tests/run_fsck_test.sh
                    $<TARGET_FILE:astia_fat_vfs_test>
                    ${CMAKE_CURRENT_BINARY_DIR}/fat-vfs16.img
                    FAT_TEST_IMAGE16)
    astia_add_test_label(fat_vfs_fsck16 "fat;filesystem;host")
endif()

# The read-write VFS test is a tool: it needs an mke2fs image and writes one
# back, so its CTest entry runs the e2fsck/debugfs script rather than the
# binary directly.  Build configuration still matches an arena test.
add_executable(astia_ext4_rw_vfs_test
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/rw_vfs_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/mount.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/quota.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/module_main.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/disk.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/extent.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/indirect.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/dir.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/hash.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/journal.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/reader.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
        support/freestanding_new.cpp
)
set_target_properties(astia_ext4_rw_vfs_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_ext4_rw_vfs_test PRIVATE c astia_test_support fs)
target_include_directories(astia_ext4_rw_vfs_test PRIVATE
        ${_astia_test_includes}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4)
target_compile_options(astia_ext4_rw_vfs_test PRIVATE
        -fno-threadsafe-statics -fno-rtti -fno-pie)
target_compile_definitions(astia_ext4_rw_vfs_test PRIVATE ASTIA_HOST_TEST=1
        ASTIA_EXT4_TEST_HOOKS=1 ASTIA_DEVFS_HOST_TEST=1)
target_link_options(astia_ext4_rw_vfs_test PRIVATE
        "-Wl,-no-pie"
        "-Wl,--defsym=__kernel_start=0x08000000"
        "-Wl,--defsym=__kernel_end=0x08002000")
astia_apply_host_sanitizers(astia_ext4_rw_vfs_test)
add_test(NAME astia_ext4_rw_vfs_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_rw_vfs_test.sh
                "${ASTIA_SETARCH}"
                $<TARGET_FILE:astia_ext4_rw_vfs_test>)
set_tests_properties(astia_ext4_rw_vfs_test PROPERTIES
        ENVIRONMENT "EXT4_RW_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-rw-vfs")
astia_add_test_label(astia_ext4_rw_vfs_test "ext4;filesystem;sanitizer-host-partial")

# The sparse-image tool addresses blocks past 2^32 on a 17 TiB mke2fs image.
# Its CTest entry runs the script that builds and checks that image.
add_executable(astia_ext4_sparse_test
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/sparse_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/mount.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/quota.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/module_main.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/disk.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/extent.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/indirect.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/dir.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/hash.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/journal.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/reader.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
        support/freestanding_new.cpp
)
set_target_properties(astia_ext4_sparse_test PROPERTIES LINK_OPTIONS "")
target_link_libraries(astia_ext4_sparse_test PRIVATE c astia_test_support fs)
target_include_directories(astia_ext4_sparse_test PRIVATE
        ${_astia_test_includes}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4)
target_compile_options(astia_ext4_sparse_test PRIVATE
        -fno-threadsafe-statics -fno-rtti -fno-pie)
target_compile_definitions(astia_ext4_sparse_test PRIVATE ASTIA_HOST_TEST=1
        ASTIA_DEVFS_HOST_TEST=1)
target_link_options(astia_ext4_sparse_test PRIVATE
        "-Wl,-no-pie"
        "-Wl,--defsym=__kernel_start=0x08000000"
        "-Wl,--defsym=__kernel_end=0x08002000")
astia_apply_host_sanitizers(astia_ext4_sparse_test)

add_test(NAME ext4_journal_vfs_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_journal_vfs_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-journal-vfs)
set_tests_properties(ext4_journal_vfs_test PROPERTIES
        ENVIRONMENT "EXT4_JOURNAL_VFS_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-journal-vfs")
astia_add_test_label(ext4_journal_vfs_test "ext4;filesystem;sanitizer-host-partial")
add_custom_target(astia_ext4_journal_vfs_test DEPENDS astia_ext4_rw_vfs_test)

add_test(NAME ext4_stock_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_stock_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-stock)
set_tests_properties(ext4_stock_test PROPERTIES
        ENVIRONMENT "EXT4_STOCK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-stock")
astia_add_test_label(ext4_stock_test "ext4;filesystem;sanitizer-host-partial")

add_test(NAME ext4_mmp_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_mmp_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-mmp)
set_tests_properties(ext4_mmp_test PROPERTIES
        ENVIRONMENT "EXT4_MMP_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-mmp"
        TIMEOUT 1800)
astia_add_test_label(ext4_mmp_test "ext4;filesystem;mmp;sanitizer-host-partial")

add_test(NAME ext4_meta_bg_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_meta_bg_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                $<TARGET_FILE:astia_ext4_sparse_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-meta-bg)
set_tests_properties(ext4_meta_bg_test PROPERTIES
        ENVIRONMENT "EXT4_META_BG_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-meta-bg"
        TIMEOUT 1800)
astia_add_test_label(ext4_meta_bg_test "ext4;filesystem;meta-bg;sanitizer-host-partial")

add_test(NAME ext4_big_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_big_test.sh
                $<TARGET_FILE:astia_ext4_sparse_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-big)
set_tests_properties(ext4_big_test PROPERTIES
        ENVIRONMENT "EXT4_BIG_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-big"
        TIMEOUT 1800)
astia_add_test_label(ext4_big_test "ext4;filesystem;big;sanitizer-host-partial")

add_test(NAME ext4_legacy_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_legacy_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-legacy)
set_tests_properties(ext4_legacy_test PROPERTIES
        ENVIRONMENT "EXT4_LEGACY_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-legacy")
astia_add_test_label(ext4_legacy_test "ext4;filesystem;sanitizer-host-partial")

add_test(NAME ext4_ext3_rw_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_ext3_rw_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext3-rw)
set_tests_properties(ext4_ext3_rw_test PROPERTIES
        ENVIRONMENT "EXT3_RW_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext3-rw")
astia_add_test_label(ext4_ext3_rw_test "ext4;filesystem;sanitizer-host-partial")

add_test(NAME ext4_orphan_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_orphan_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-orphan)
set_tests_properties(ext4_orphan_test PROPERTIES
        ENVIRONMENT "EXT4_ORPHAN_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-orphan")
astia_add_test_label(ext4_orphan_test "ext4;filesystem;sanitizer-host-partial")

add_test(NAME ext4_indexed_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_indexed_test.sh
                $<TARGET_FILE:astia_ext4_rw_vfs_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-indexed)
set_tests_properties(ext4_indexed_test PROPERTIES
        ENVIRONMENT "EXT4_INDEXED_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-indexed")
astia_add_test_label(ext4_indexed_test "ext4;filesystem;sanitizer-host-partial")

add_executable(ext4_quota_test
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/quota_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/quota.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/disk.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/reader.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/space.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/extent.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/indirect.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/journal.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/placement_new.cpp
        support/cpu_relax_host.cpp
        support/interrupts_host.cpp
        support/platform_host.cpp
)
set_target_properties(ext4_quota_test PROPERTIES LINK_OPTIONS "")
target_include_directories(ext4_quota_test PRIVATE
        ${_astia_test_includes}
        ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4)
target_compile_options(ext4_quota_test PRIVATE -fno-threadsafe-statics)
target_compile_definitions(ext4_quota_test PRIVATE ASTIA_HOST_TEST=1)
astia_apply_host_sanitizers(ext4_quota_test)
add_test(NAME ext4_quota_test
        COMMAND sh ${ASTIA_KERNEL_SOURCE_DIR}/modules/ext4/tests/run_quota_test.sh
                $<TARGET_FILE:ext4_quota_test>
                ${CMAKE_CURRENT_BINARY_DIR}/ext4-quota)
set_tests_properties(ext4_quota_test PROPERTIES
        ENVIRONMENT "EXT4_QUOTA_DIR=${CMAKE_CURRENT_BINARY_DIR}/ext4-quota")
astia_add_test_label(ext4_quota_test "ext4;filesystem;sanitizer-host-partial")

astia_add_arena_test(astia_devfs_tty_test
        devfs_tty_test.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_devfs_tty_test PRIVATE fs)
target_compile_options(astia_devfs_tty_test PRIVATE -fno-rtti)
target_compile_definitions(astia_devfs_tty_test PRIVATE ASTIA_DEVFS_HOST_TEST=1)
target_include_directories(astia_devfs_tty_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs)
astia_remove_test_label(astia_devfs_tty_test "sanitizer-host")
astia_add_test_label(astia_devfs_tty_test "sanitizer-host-partial")

astia_add_arena_test(astia_devfs_device_permissions_test
        devfs_device_permissions_test.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_devfs_device_permissions_test PRIVATE fs)
target_compile_options(astia_devfs_device_permissions_test PRIVATE -fno-rtti)
target_compile_definitions(astia_devfs_device_permissions_test PRIVATE ASTIA_DEVFS_HOST_TEST=1)
target_include_directories(astia_devfs_device_permissions_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs)
astia_remove_test_label(astia_devfs_device_permissions_test "sanitizer-host")
astia_add_test_label(astia_devfs_device_permissions_test "sanitizer-host-partial")

astia_add_arena_test(astia_device_registry_test
        device_registry_test.cpp
        ${ASTIA_MODULES_SOURCE_DIR}/devfs/devfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_device_registry_test PRIVATE fs)
target_compile_options(astia_device_registry_test PRIVATE -fno-rtti)
target_compile_definitions(astia_device_registry_test PRIVATE ASTIA_DEVFS_HOST_TEST=1)
target_include_directories(astia_device_registry_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_MODULES_SOURCE_DIR}/devfs)
astia_remove_test_label(astia_device_registry_test "sanitizer-host")
astia_add_test_label(astia_device_registry_test "sanitizer-host-partial")

astia_add_arena_test(astia_pty_vfs_test
        pty_vfs_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/pty_vfs.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty/pty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/chr/tty.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        ${ASTIA_HEAP_SOURCES}
        ${ASTIA_KERNEL_SOURCE_DIR}/src/mm/frame/allocator.cpp
        support/arena.cpp
        support/interrupts_host.cpp)
target_link_libraries(astia_pty_vfs_test PRIVATE fs)
target_compile_options(astia_pty_vfs_test PRIVATE -fno-rtti)
target_include_directories(astia_pty_vfs_test PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)


astia_add_arena_test(astia_tmpfs_readdir_test
        tmpfs_readdir_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_tmpfs_readdir_test PRIVATE fs)
target_compile_options(astia_tmpfs_readdir_test PRIVATE -fno-rtti)
target_include_directories(astia_tmpfs_readdir_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_tmpfs_readdir_test "sanitizer-host")
astia_add_test_label(astia_tmpfs_readdir_test "sanitizer-host-partial")

astia_add_arena_test(astia_fs_mount_rename_test
        fs_mount_rename_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_fs_mount_rename_test PRIVATE fs)

astia_add_arena_test(astia_fs_pivot_root_test
        fs_pivot_root_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_fs_pivot_root_test PRIVATE fs)
target_compile_options(astia_fs_mount_rename_test PRIVATE -fno-rtti)
target_include_directories(astia_fs_mount_rename_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_fs_mount_rename_test "sanitizer-host")
astia_add_test_label(astia_fs_mount_rename_test "sanitizer-host-partial")

astia_add_arena_test(astia_tmpfs_timestamps_test
        tmpfs_timestamps_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_tmpfs_timestamps_test PRIVATE fs)
target_compile_options(astia_tmpfs_timestamps_test PRIVATE -fno-rtti)
target_include_directories(astia_tmpfs_timestamps_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_tmpfs_timestamps_test "sanitizer-host")
astia_add_test_label(astia_tmpfs_timestamps_test "sanitizer-host-partial")

astia_add_arena_test(astia_tmpfs_ownership_test
        tmpfs_ownership_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_tmpfs_ownership_test PRIVATE fs)
target_compile_options(astia_tmpfs_ownership_test PRIVATE -fno-rtti)
target_include_directories(astia_tmpfs_ownership_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_tmpfs_ownership_test "sanitizer-host")
astia_add_test_label(astia_tmpfs_ownership_test "sanitizer-host-partial")

astia_add_arena_test(astia_overlay_fs_test
        overlay_fs_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_overlay_fs_test PRIVATE fs Threads::Threads)
target_compile_options(astia_overlay_fs_test PRIVATE -fno-rtti)
target_include_directories(astia_overlay_fs_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_overlay_fs_test "sanitizer-host")
astia_add_test_label(astia_overlay_fs_test "sanitizer-host-partial")

astia_add_arena_test(astia_tmpfs_create_test
        tmpfs_create_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_tmpfs_create_test PRIVATE fs Threads::Threads)
target_compile_options(astia_tmpfs_create_test PRIVATE -fno-rtti)
target_include_directories(astia_tmpfs_create_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_tmpfs_create_test "sanitizer-host")
astia_add_test_label(astia_tmpfs_create_test "sanitizer-host-partial")

astia_add_arena_test(astia_tmpfs_sparse_test
        tmpfs_sparse_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_tmpfs_sparse_test PRIVATE fs Threads::Threads)
target_compile_options(astia_tmpfs_sparse_test PRIVATE -fno-rtti)
target_include_directories(astia_tmpfs_sparse_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_tmpfs_sparse_test "sanitizer-host")
astia_add_test_label(astia_tmpfs_sparse_test "sanitizer-host-partial")

astia_add_arena_test(astia_tmpfs_shared_memory_test
        tmpfs_shared_memory_test.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/cache.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/blk/blkdev.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev/device_file.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/core/resume_queue.cpp
        support/device_ready_host.cpp
        support/pty_vfs_host.cpp
        support/interrupts_host.cpp
)
target_link_libraries(astia_tmpfs_shared_memory_test PRIVATE fs)
target_compile_options(astia_tmpfs_shared_memory_test PRIVATE -fno-rtti)
target_include_directories(astia_tmpfs_shared_memory_test PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev)
astia_remove_test_label(astia_tmpfs_shared_memory_test "sanitizer-host")
astia_add_test_label(astia_tmpfs_shared_memory_test "sanitizer-host-partial")

# On-target integration test: boot the real kernel under QEMU and let its
# isa-debug-exit status decide pass/fail. Covers what host tests cannot (CR3,
# TLB, real physical memory, the boot path itself).
# Custom-compiled userspace fixtures still need real compile targets so they
# appear in compile_commands.json even when QEMU is unavailable.
if (ARCH STREQUAL "x86_64")
    add_library(astia_module_syscall_init_object OBJECT
            ${CMAKE_CURRENT_SOURCE_DIR}/module_syscall_init.c)
    target_include_directories(astia_module_syscall_init_object PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/include)
    target_compile_options(astia_module_syscall_init_object PRIVATE
            -ffreestanding -fno-pic -fno-pie -fno-builtin
            -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone)
    set_target_properties(astia_module_syscall_init_object PROPERTIES
            C_STANDARD 11 C_STANDARD_REQUIRED ON)

    add_library(astia_module_missing_dependency_object OBJECT
            ${CMAKE_CURRENT_SOURCE_DIR}/module_missing_dependency.cpp)
    target_compile_options(astia_module_missing_dependency_object PRIVATE
            -ffreestanding -fno-pic -fno-pie -mcmodel=large
            -fno-stack-protector -fno-asynchronous-unwind-tables)
    set_target_properties(astia_module_missing_dependency_object PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endif ()

if (ARCH STREQUAL "x86_64")
    find_program(ASTIA_QEMU qemu-system-x86_64)
    find_program(GRUB_FILE grub-file)
    find_program(GRUB_MKRESCUE grub-mkrescue)
    find_program(XORRISO xorriso)
    add_library(astia_production_exit_init OBJECT
            ${CMAKE_CURRENT_SOURCE_DIR}/init_exit.c)
    target_include_directories(astia_production_exit_init PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/include)
    target_compile_options(astia_production_exit_init PRIVATE
            -ffreestanding -fno-pic -fno-pie -fno-builtin -fno-stack-protector
            -fno-asynchronous-unwind-tables -mno-red-zone)
    if (ASTIA_QEMU)
        astia_add_qemu_boot_test(astia_kernel_boot
                TIMEOUT 300
                ENVIRONMENT "ASTIA_EXPECT_ONCE_PATTERN=test::lifecycle: version=${ASTIA_VERSION_version}"
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ASTIA_NO_INITRD
                "test::lifecycle: version=${ASTIA_VERSION_version}"
                "devfs: mounted /dev"
                "mod: devfs resident rc=0"
                "pci: enumerated"
                "selftest: interrupts ok (lapic)"
                "selftest: clock ok"
                "selftest: wait park preemption ok"
                "selftest: uname ok"
                "selftest: statx ok"
        )

        astia_add_qemu_boot_test(astia_fs_registry_boot
                TIMEOUT 300
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ASTIA_NO_INITRD
                "filesystem registry ok"
        )

        # Repeat the process/thread/ring lifecycle with two virtual CPUs. The
        # kernel still has one scheduling domain; this deliberately changes
        # only QEMU's interrupt topology so teardown paths are exercised under
        # the multi-vCPU configuration without broad SMP policy changes.
        astia_add_qemu_boot_test(astia_kernel_lifecycle_smp2
                TIMEOUT 300
                ENVIRONMENT "ASTIA_QEMU_SMP=2"
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ASTIA_NO_INITRD
                "selftest: interrupts ok (lapic)"
                "selftest: clock ok"
                "selftest: uname ok"
                "selftest: statx ok"
                "smp: discovered=2 online=1"
                "smp: reschedule IPI armed"
        )

        # Keep a focused SMP boot assertion in addition to the lifecycle run.
        astia_add_qemu_boot_test(astia_kernel_smp_boot
                TIMEOUT 300
                ENVIRONMENT "ASTIA_QEMU_SMP=2"
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ASTIA_NO_INITRD
                "smp: discovered=2 online=1"
                "smp: reschedule IPI armed"
        )

        astia_add_qemu_boot_test(astia_kernel_scheduler_smp2
                TIMEOUT 300
                ENVIRONMENT "ASTIA_QEMU_SMP=2;ASTIA_QEMU_MACHINE=q35"
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ASTIA_NO_INITRD
                "selftest: scheduler ok"
                "smp: discovered=2")

        # End-to-end initrd: the same kernel, but the boot module is a cpio image
        # carrying a self-contained ET_REL module. QEMU's PVH path puts -initrd in
        # the modlist, so this covers modlist -> cpio walk -> ELF load -> run.
        astia_add_compile_command(${_fix_dir}/hello_initrd.km
                COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -c -ffreestanding -fno-pic -fno-pie
                -mcmodel=large -fno-stack-protector -fno-asynchronous-unwind-tables
                -fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-unwind-tables
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                -o ${_fix_dir}/hello_initrd.km ${ASTIA_MODULES_SOURCE_DIR}/tests/hello_initrd.cpp
                DEPENDS ${ASTIA_MODULES_SOURCE_DIR}/tests/hello_initrd.cpp
                COMMENT "Compiling ET_REL fixture hello_initrd.km")
        astia_add_fixture_producer(astia_fixture_hello_initrd
                ${_fix_dir}/hello_initrd.km)
        # The libc in ring 3: the same sources the host tests link, but
        # freestanding and non-PIE, with the AIO ports as Astia's side of the
        # seams.  Userspace images link this against tests/crt0.S.
        # Ring-3 fixtures need the sibling libc; the integration tree has it,
        # a bare kernel checkout only runs its own host tests.
        if(EXISTS "${ASTIA_KERNEL_SOURCE_DIR}/../libc/sources.cmake")
        include(${ASTIA_KERNEL_SOURCE_DIR}/../libc/sources.cmake)
        set(_astia_libc_abs_sources)
        foreach(_astia_libc_source IN LISTS ASTIA_LIBC_ALL_SOURCES)
            list(APPEND _astia_libc_abs_sources
                    ${ASTIA_KERNEL_SOURCE_DIR}/../libc/${_astia_libc_source})
        endforeach()
        # sources.cmake lists the machine-independent units only: the
        # architecture overlay is selected by the libc's own CMake, which a
        # bare include does not run.  Add its translation units and header
        # directory here so the ring-3 fixtures get e.g. signal_trampoline.
        if (CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
            set(_astia_libc_arch_dir aarch64)
        else ()
            set(_astia_libc_arch_dir x86_64)
        endif ()
        file(GLOB _astia_libc_arch_sources CONFIGURE_DEPENDS
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/src/arch/${_astia_libc_arch_dir}/*/*.c)
        list(APPEND _astia_libc_abs_sources ${_astia_libc_arch_sources})
        add_library(astia_userspace_libc STATIC ${_astia_libc_abs_sources})
        target_include_directories(astia_userspace_libc PRIVATE
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/src
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include/arch/${_astia_libc_arch_dir}
                ${ASTIA_KERNEL_SOURCE_DIR}/include
        )
        # The architecture's math unit is the math library itself: its calls
        # must stay calls instead of expanding back into the same function.
        set_source_files_properties(
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/src/arch/${_astia_libc_arch_dir}/math/math.c
                PROPERTIES COMPILE_OPTIONS -fno-builtin)
        target_compile_options(astia_userspace_libc PRIVATE
                -ffreestanding -fno-pic -fno-pie -fno-stack-protector
                -fno-asynchronous-unwind-tables -mno-red-zone -fno-builtin
        )

        # The command-line helpers live in libastiautils; ring-3 fixtures
        # that include coreutils' common.h need them too.
        file(GLOB _astia_utils_abs_sources CONFIGURE_DEPENDS
                ${ASTIA_KERNEL_SOURCE_DIR}/../utils/astiautils/src/*.c)
        add_library(astia_userspace_utils STATIC ${_astia_utils_abs_sources})
        target_include_directories(astia_userspace_utils PRIVATE
                ${ASTIA_KERNEL_SOURCE_DIR}/../utils/astiautils/include
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                ${ASTIA_KERNEL_SOURCE_DIR}/include
        )
        # The only consumers are the native fixtures, linked as -pie; under
        # TSan the non-PIE objects carry R_X86_64_32 relocations against
        # .rodata and the link fails.  Build the archive as PIE.
        target_compile_options(astia_userspace_utils PRIVATE
                -ffreestanding -fPIE -fno-stack-protector
                -fno-asynchronous-unwind-tables -mno-red-zone -fno-builtin
        )

        # The same sources as a shared library, for the dynamic-linking
        # images.  It cannot depend on a libc, so it is linked freestanding;
        # initial-exec TLS is what the interpreter's static-TLS layout
        # supports.
        get_target_property(_astia_libc_sources astia_userspace_libc SOURCES)
        add_library(astia_userspace_libc_shared SHARED ${_astia_libc_sources})
        target_include_directories(astia_userspace_libc_shared PRIVATE
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/src
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include/arch/${_astia_libc_arch_dir}
                ${ASTIA_KERNEL_SOURCE_DIR}/include
        )
        target_compile_options(astia_userspace_libc_shared PRIVATE
                -ffreestanding -fPIC -fno-stack-protector
                -fno-asynchronous-unwind-tables -mno-red-zone -fno-builtin
                -ftls-model=initial-exec
        )
        target_link_options(astia_userspace_libc_shared PRIVATE
                -nostdlib -shared -Wl,-soname,libc.so -Wl,-z,now
        )
        target_link_libraries(astia_userspace_libc_shared PRIVATE gcc)
        set_target_properties(astia_userspace_libc_shared PROPERTIES
                PREFIX "" OUTPUT_NAME libc SUFFIX ".so")
        set(_libc_shared_so $<TARGET_FILE:astia_userspace_libc_shared>)

        # A real userspace program: CRT0 unpacks the kernel's startup
        # frame into main(argc, argv, envp) and leaves via libc exit().
        # Prefer the standalone Clang sysroot so this image cannot silently
        # depend on the host compiler's headers or libgcc.
        find_program(ASTIA_CLANG clang)
        if (ASTIA_CROSS_USERSPACE AND ASTIA_CLANG)
            set(_cross_dir ${_fix_dir}/clang)
            set(_libc_shared_target astia_cross_libc_fixture)
            set(_init_libc_image ${_cross_dir}/image/init_libc)
            set(_init_libc_target astia_cross_libc_fixture)
            set(_libc_shared_so ${_cross_dir}/image/libc.so)
        else ()
            set(_libc_shared_target astia_userspace_libc_shared)
            set(_init_libc_image ${_fix_dir}/init_libc)
            set(_init_libc_target astia_init_libc)
        endif ()

        # The ring-3 fixture commands live in their own subdirectory.  A custom
        # command OUTPUT is copied into every consumer target in the SAME
        # directory, and the Unix Makefiles generator drives each target with
        # its own recursive make, so parallel builds linked init_libc
        # concurrently (astiakrn#397).  Consumers keep the file in DEPENDS for
        # timestamp tracking and add the producing target for ordering.
        add_subdirectory(crt)
        add_subdirectory(userspace)
        set(_init_libc_dep ${_init_libc_image} ${_init_libc_target})

    # The exec long-path test runs a fixture from an absolute path well past
    # the old 256-byte staging buffer.  Two 130-byte components keep the path
    # valid on every filesystem that carries it.
    string(REPEAT "a" 130 _exec_long_a)
    string(REPEAT "b" 130 _exec_long_b)
    set(_exec_long_rel "bin/exec-long-path/${_exec_long_a}/${_exec_long_b}")

        # Every fixture image below is compiled by its own command so the
        # depfile wrapper can record its include graph.  A single custom
        # command with several compiler invocations can carry only one
        # DEPFILE, and -MMD keeps only the last translation unit of a
        # multi-source invocation, so neither is enough here.
        function(astia_add_boot_fixture output source)
            cmake_parse_arguments(B "" "" "FLAGS;LIBS;DEPENDS;COMMENT" ${ARGN})
            astia_add_compile_command("${output}"
                    COMMAND ${CMAKE_C_COMPILER} ${ASTIA_API_WIDTH_FLAGS} ${B_FLAGS}
                            -o "${output}" "${source}" ${B_LIBS}
                    DEPENDS "${source}" ${B_LIBS} ${B_DEPENDS}
                    COMMENT "${B_COMMENT}")
        endfunction()

        function(astia_add_boot_link output)
            cmake_parse_arguments(B "" "" "OBJECTS;FLAGS;DEPENDS;COMMENT" ${ARGN})
            add_custom_command(
                    OUTPUT "${output}"
                    COMMAND ${CMAKE_C_COMPILER} ${B_OBJECTS} ${B_FLAGS}
                            -o "${output}"
                    DEPENDS ${B_OBJECTS} ${B_DEPENDS}
                    COMMENT "${B_COMMENT}"
                    VERBATIM)
        endfunction()

        astia_add_boot_fixture(${_fix_dir}/init_user.o
                ${CMAKE_CURRENT_SOURCE_DIR}/init_user.c
                FLAGS -c -ffreestanding -fno-pic -fno-pie -fno-builtin
                -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling init_user")
        astia_add_boot_link(${_fix_dir}/init_user
                OBJECTS ${_fix_dir}/init_user.o
                FLAGS -nostdlib -static -Wl,-no-pie
                -Wl,-e,_start -Wl,-Ttext-segment=0x40000000
                COMMENT "Linking init_user")
        astia_add_boot_fixture(${_fix_dir}/exec_argv_probe.o
                ${CMAKE_CURRENT_SOURCE_DIR}/exec_argv_probe.c
                FLAGS -c -ffreestanding -fno-pic -fno-pie -fno-builtin
                -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
                -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling exec_argv_probe")
        astia_add_boot_link(${_fix_dir}/exec_argv_probe
                OBJECTS ${_fix_dir}/exec_argv_probe.o
                FLAGS -nostdlib -static -Wl,-no-pie
                -Wl,-e,_start -Wl,-Ttext-segment=0x40000000
                COMMENT "Linking exec_argv_probe")
        astia_add_boot_fixture(${_fix_dir}/ld.stub.so
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_stub.S
                FLAGS -nostdlib -shared -fPIC -Wl,-e,_start
                COMMENT "Compiling dynamic linker stub")
        astia_add_boot_fixture(${_fix_dir}/interp_main
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_main.S
                FLAGS -nostdlib -pie -Wl,-e,_start
                -Wl,--dynamic-linker=/lib/ld.stub.so
                COMMENT "Compiling interpreter fixture")
        astia_add_boot_fixture(${_fix_dir}/interp_exec_perm
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_main.S
                FLAGS -nostdlib -pie -Wl,-e,_start
                -Wl,--dynamic-linker=/tmp/ld.stub.so
                COMMENT "Compiling non-executable interpreter fixture")
        astia_add_boot_fixture(${_fix_dir}/interp_exec_search
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_main.S
                FLAGS -nostdlib -pie -Wl,-e,_start
                -Wl,--dynamic-linker=/tmp/exec-search-interp/ld.stub.so
                COMMENT "Compiling PATH-searched interpreter fixture")

        set(_ld_astia_objects
                ${_fix_dir}/ld.astia-start.o
                ${_fix_dir}/ld.astia-resolve.o
                ${_fix_dir}/ld.astia-error.o
                ${_fix_dir}/ld.astia-ld.o
                ${_fix_dir}/ld.astia-aio_wait.o
                ${_fix_dir}/ld.astia-mode.o
                ${_fix_dir}/ld.astia-symcount.o)
        set(_ld_astia_compile_flags
                -c -fPIC -fno-stack-protector -fno-plt -ffreestanding
                -mno-red-zone -fno-builtin -fno-asynchronous-unwind-tables
                -Wall -Wextra
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                -I ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                -I ${ASTIA_KERNEL_SOURCE_DIR}/../dl/arch/x86_64)
        astia_add_boot_fixture(${_fix_dir}/ld.astia-start.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/arch/x86_64/start.S
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia start.S")
        astia_add_boot_fixture(${_fix_dir}/ld.astia-resolve.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/arch/x86_64/resolve.S
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia resolve.S")
        astia_add_boot_fixture(${_fix_dir}/ld.astia-error.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/error.c
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia error.c")
        astia_add_boot_fixture(${_fix_dir}/ld.astia-ld.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/ld.c
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia ld.c")
        astia_add_boot_fixture(${_fix_dir}/ld.astia-aio_wait.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/aio_wait.c
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia aio_wait.c")
        astia_add_boot_fixture(${_fix_dir}/ld.astia-mode.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/mode.c
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia mode.c")
        astia_add_boot_fixture(${_fix_dir}/ld.astia-symcount.o
                ${ASTIA_KERNEL_SOURCE_DIR}/../dl/symcount.c
                FLAGS ${_ld_astia_compile_flags}
                COMMENT "Compiling ld.astia symcount.c")
        astia_add_boot_link(${_fix_dir}/ld.astia.so
                OBJECTS ${_ld_astia_objects}
                FLAGS -nostdlib -shared -fPIC
                -Wl,-e,ld_start -Wl,--hash-style=sysv -Wl,-Bsymbolic -Wl,-z,now
                COMMENT "Linking ld.astia.so")

        astia_add_boot_fixture(${_fix_dir}/libfixture_base.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_base.c
                FLAGS -nostdlib -shared -fPIC -ftls-model=initial-exec
                -fno-stack-protector -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libfixture_base.so
                COMMENT "Compiling libfixture_base.so")
        astia_add_boot_fixture(${_fix_dir}/libcopyfixture.so
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_copy_lib.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libcopyfixture.so
                COMMENT "Compiling libcopyfixture.so")
        astia_add_boot_fixture(${_fix_dir}/interp_copy
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_copy.c
                FLAGS -nostdlib -no-pie -fno-pic -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-Ttext-segment=0x40000000
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libcopyfixture.so
                COMMENT "Compiling interp_copy")
        astia_add_boot_fixture(${_fix_dir}/libfixture.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_lib.c
                FLAGS -nostdlib -shared -fPIC -ftls-model=initial-exec
                -fno-stack-protector -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libfixture.so
                LIBS ${_fix_dir}/libfixture_base.so
                COMMENT "Compiling libfixture.so")
        astia_add_boot_fixture(${_fix_dir}/libfixture_ifunc.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_ifunc.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libfixture_ifunc.so
                LIBS ${_fix_dir}/libfixture_base.so
                COMMENT "Compiling libfixture_ifunc.so")
        astia_add_boot_fixture(${_fix_dir}/libfixture_versions.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_versions.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/fixture_versions.map
                -Wl,-soname,libfixture_versions.so
                COMMENT "Compiling libfixture_versions.so")
        astia_add_boot_fixture(${_fix_dir}/interp_ifunc
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_ifunc.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture_ifunc.so
                COMMENT "Compiling interp_ifunc")
        astia_add_boot_fixture(${_fix_dir}/interp_ver
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_ver.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture_versions.so
                COMMENT "Compiling interp_ver")
        astia_add_boot_fixture(${_fix_dir}/libverstub_v1.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_badver.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/fixture_badver.map
                -Wl,-soname,libverstub.so
                COMMENT "Compiling libverstub_v1.so")
        astia_add_boot_fixture(${_fix_dir}/libverstub.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_badver.c
                FLAGS -nostdlib -shared -fPIC -DONLY_V2 -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/fixture_badver_v2.map
                -Wl,-soname,libverstub.so
                COMMENT "Compiling libverstub.so")
        astia_add_boot_fixture(${_fix_dir}/interp_badver
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_badver.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libverstub_v1.so
                COMMENT "Compiling interp_badver")
        astia_add_boot_fixture(${_fix_dir}/interp_link
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_link.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,lazy
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture.so
                COMMENT "Compiling interp_link")
        astia_add_boot_fixture(${_fix_dir}/libdlfixture.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_fixture.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlfixture.so
                COMMENT "Compiling libdlfixture.so")
        astia_add_boot_fixture(${_fix_dir}/libdlglobal.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_fixture_global.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlglobal.so
                COMMENT "Compiling libdlglobal.so")
        astia_add_boot_fixture(${_fix_dir}/libdlnd.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_fixture_nd.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlnd.so
                COMMENT "Compiling libdlnd.so")
        astia_add_boot_fixture(${_fix_dir}/libdlfixture_dep.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_fixture_dep.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlfixture_dep.so
                COMMENT "Compiling libdlfixture_dep.so")
        astia_add_boot_fixture(${_fix_dir}/libdlfixture_user.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_fixture_user.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlfixture_user.so
                -Wl,-rpath-link,${_fix_dir}
                LIBS ${_fix_dir}/libdlfixture_dep.so
                COMMENT "Compiling libdlfixture_user.so")
        astia_add_boot_fixture(${_fix_dir}/libdlctor_dep.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_ctor_dep.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlctor_dep.so
                COMMENT "Compiling libdlctor_dep.so")
        astia_add_boot_fixture(${_fix_dir}/libdlctor_fini.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_ctor_fini.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlctor_fini.so
                COMMENT "Compiling libdlctor_fini.so")
        astia_add_boot_fixture(${_fix_dir}/libdlctor.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_fixture_ctor.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdlctor.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                -I ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                COMMENT "Compiling libdlctor.so")
        astia_add_boot_fixture(${_fix_dir}/libdl_dep_base.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_dep_base.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdl_dep_base.so
                COMMENT "Compiling libdl_dep_base.so")
        astia_add_boot_fixture(${_fix_dir}/libdl_dep_b.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_dep_b.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdl_dep_b.so
                -Wl,-rpath-link,${_fix_dir}
                LIBS ${_fix_dir}/libdl_dep_base.so
                COMMENT "Compiling libdl_dep_b.so")
        astia_add_boot_fixture(${_fix_dir}/libdl_dep_c.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_dep_c.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdl_dep_c.so
                -Wl,-rpath-link,${_fix_dir}
                LIBS ${_fix_dir}/libdl_dep_base.so
                COMMENT "Compiling libdl_dep_c.so")
        astia_add_boot_fixture(${_fix_dir}/libdl_dep_a.so
                ${CMAKE_CURRENT_SOURCE_DIR}/dl_dep_a.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libdl_dep_a.so
                -Wl,-rpath-link,${_fix_dir}
                LIBS ${_fix_dir}/libdl_dep_b.so ${_fix_dir}/libdl_dep_c.so
                COMMENT "Compiling libdl_dep_a.so")
        astia_add_boot_fixture(${_fix_dir}/interp_dlopen
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_dlopen.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                -I ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                COMMENT "Compiling interp_dlopen")
        astia_add_boot_fixture(${_fix_dir}/interp_now
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_link.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now -DEXPECT_EAGER
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture.so
                COMMENT "Compiling interp_now")

        add_custom_command(
                OUTPUT ${_fix_dir}/interp_nophdr
                COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/strip_pt_phdr.py
                ${_fix_dir}/interp_link ${_fix_dir}/interp_nophdr
                DEPENDS ${_fix_dir}/interp_link
                ${CMAKE_CURRENT_SOURCE_DIR}/strip_pt_phdr.py
                COMMENT "Stripping the PT_PHDR program header")
        astia_add_boot_fixture(${_fix_dir}/libfixture_gnu.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_gnu.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=gnu -Wl,-soname,libfixture_gnu.so
                COMMENT "Compiling libfixture_gnu.so")
        astia_add_boot_fixture(${_fix_dir}/libfixture_semihash.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_semihash.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=both -Wl,-soname,libfixture_semihash.so
                COMMENT "Compiling libfixture_semihash.so")
        astia_add_boot_fixture(${_fix_dir}/interp_gnu
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_gnu.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=gnu
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture_gnu.so
                ${_fix_dir}/libfixture_semihash.so
                COMMENT "Compiling interp_gnu")
        astia_add_boot_fixture(${_fix_dir}/libfixture_tpoff32.link.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_tpoff32.S
                FLAGS -nostdlib -shared -fPIC -Wl,--hash-style=sysv
                -Wl,-soname,libfixture_tpoff32.so
                LIBS ${_fix_dir}/libfixture_base.so
                COMMENT "Compiling libfixture_tpoff32.link.so")
        add_custom_command(
                OUTPUT ${_fix_dir}/libfixture_tpoff32.so
                COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/reloc_type_rewrite.py 18 23
                ${_fix_dir}/libfixture_tpoff32.link.so
                ${_fix_dir}/libfixture_tpoff32.so
                DEPENDS ${_fix_dir}/libfixture_tpoff32.link.so
                ${CMAKE_CURRENT_SOURCE_DIR}/reloc_type_rewrite.py
                COMMENT "Rewriting fixture relocation types")
        astia_add_boot_fixture(${_fix_dir}/interp_tpoff32
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_tpoff32.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv
                -Wl,-rpath-link,${_fix_dir}
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture_tpoff32.so
                COMMENT "Compiling interp_tpoff32")
        astia_add_boot_fixture(${_fix_dir}/interp_relative_ro-c.o
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_relative_ro.c
                FLAGS -c -fPIC -fno-stack-protector
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling interp_relative_ro.c")
        astia_add_boot_fixture(${_fix_dir}/interp_relative_ro-S.o
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_relative_ro.S
                FLAGS -c -fPIC -fno-stack-protector
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling interp_relative_ro.S")
        astia_add_boot_link(${_fix_dir}/interp_relative_ro
                OBJECTS ${_fix_dir}/interp_relative_ro-c.o
                ${_fix_dir}/interp_relative_ro-S.o
                FLAGS -nostdlib -pie
                -Wl,--hash-style=sysv
                -Wl,--dynamic-linker=/lib/ld.astia.so
                COMMENT "Linking interp_relative_ro")
        astia_add_boot_fixture(${_fix_dir}/interp_relro
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_relro.c
                FLAGS -nostdlib -pie -fPIC
                -Wl,-z,relro -Wl,-z,now -Wl,--hash-style=sysv
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling interp_relro")
        astia_add_boot_fixture(${_fix_dir}/interp_relro_ok
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_relro.c
                FLAGS -nostdlib -pie -fPIC -DRELRO_CONTROL
                -Wl,-z,relro -Wl,-z,now -Wl,--hash-style=sysv
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling interp_relro_ok")
        astia_add_boot_fixture(${_fix_dir}/libfixture_dynamic_tls.so
                ${CMAKE_CURRENT_SOURCE_DIR}/fixture_dynamic_tls.c
                FLAGS -nostdlib -shared -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-soname,libfixture_dynamic_tls.so
                COMMENT "Compiling libfixture_dynamic_tls.so")
        astia_add_boot_fixture(${_fix_dir}/interp_dyntls
                ${CMAKE_CURRENT_SOURCE_DIR}/interp_dyntls.c
                FLAGS -nostdlib -pie -fPIC -fno-stack-protector
                -Wl,--hash-style=sysv -Wl,-z,now
                -Wl,-rpath-link,${_fix_dir} -Wl,--allow-shlib-undefined
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                LIBS ${_fix_dir}/libfixture_dynamic_tls.so
                COMMENT "Compiling interp_dyntls")
        astia_add_boot_fixture(${_fix_dir}/dyn_libc_main.o
                ${CMAKE_CURRENT_SOURCE_DIR}/dyn_libc.c
                FLAGS -c -fPIE -ffreestanding -fno-stack-protector
                -mno-red-zone
                -I ${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                -I ${ASTIA_KERNEL_SOURCE_DIR}/include -I ${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                COMMENT "Compiling dyn_libc")
        astia_add_boot_link(${_fix_dir}/dyn_libc
                OBJECTS ${_fix_dir}/crt0.o ${_fix_dir}/dyn_libc_main.o
                ${_libc_shared_so}
                FLAGS -nostdlib -pie -Wl,-e,_start
                -Wl,--dynamic-linker=/lib/ld.astia.so
                -Wl,-rpath-link,${_fix_dir} -lgcc
                DEPENDS ${_init_libc_dep} ${_libc_shared_target} astia_userspace_crt0
                COMMENT "Linking dyn_libc")

        set(_boot_fixture_artifacts
                ${_fix_dir}/hello_initrd.km
                ${_fix_dir}/init_user
                ${_fix_dir}/exec_argv_probe
                ${_fix_dir}/ld.stub.so
                ${_fix_dir}/interp_main
                ${_fix_dir}/interp_exec_perm
                ${_fix_dir}/interp_exec_search
                ${_fix_dir}/ld.astia.so
                ${_fix_dir}/interp_copy
                ${_fix_dir}/libcopyfixture.so
                ${_fix_dir}/libfixture.so
                ${_fix_dir}/libfixture_base.so
                ${_fix_dir}/libfixture_ifunc.so
                ${_fix_dir}/libfixture_versions.so
                ${_fix_dir}/interp_ifunc
                ${_fix_dir}/interp_ver
                ${_fix_dir}/libverstub_v1.so
                ${_fix_dir}/libverstub.so
                ${_fix_dir}/interp_badver
                ${_fix_dir}/interp_link
                ${_fix_dir}/interp_nophdr
                ${_fix_dir}/libdlfixture.so
                ${_fix_dir}/libdlglobal.so
                ${_fix_dir}/libdlnd.so
                ${_fix_dir}/libdlfixture_dep.so
                ${_fix_dir}/libdlfixture_user.so
                ${_fix_dir}/libdlctor.so
                ${_fix_dir}/libdlctor_dep.so
                ${_fix_dir}/libdlctor_fini.so
                ${_fix_dir}/libdl_dep_base.so
                ${_fix_dir}/libdl_dep_b.so
                ${_fix_dir}/libdl_dep_c.so
                ${_fix_dir}/libdl_dep_a.so
                ${_fix_dir}/interp_dlopen
                ${_fix_dir}/interp_now
                ${_fix_dir}/libfixture_gnu.so
                ${_fix_dir}/libfixture_semihash.so
                ${_fix_dir}/interp_gnu
                ${_fix_dir}/libfixture_tpoff32.so
                ${_fix_dir}/interp_tpoff32
                ${_fix_dir}/interp_relative_ro
                ${_fix_dir}/interp_relro
                ${_fix_dir}/interp_relro_ok
                ${_fix_dir}/libfixture_dynamic_tls.so
                ${_fix_dir}/interp_dyntls
                ${_fix_dir}/dyn_libc
                ${_fix_dir}/fixture_exec.elf)

        add_custom_command(
                OUTPUT ${_fix_dir}/boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/mod
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/tmp
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/dev
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/hello_initrd.km ${_fix_dir}/boot_stage/mod/
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/etc
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/passwd ${_fix_dir}/boot_stage/etc/passwd
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/group ${_fix_dir}/boot_stage/etc/group
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/make_truncated_elf.sh
                ${_fix_dir}/fixture_exec.elf ${_fix_dir}/boot_stage/sbin/truncated-elf
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/init_user ${_fix_dir}/boot_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/bin
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_init_libc_image} ${_fix_dir}/boot_stage/bin/init_libc
                COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/make_malformed_elf.py
                ${_fix_dir}/boot_stage/bin/init_libc ${_fix_dir}/boot_stage/sbin/mal-bad-phoff
                bad-phoff
                COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/make_malformed_elf.py
                ${_fix_dir}/boot_stage/bin/init_libc ${_fix_dir}/boot_stage/sbin/mal-bad-phnum
                bad-phnum
                COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/make_malformed_elf.py
                ${_fix_dir}/boot_stage/bin/init_libc
                ${_fix_dir}/boot_stage/sbin/mal-filesz-gt-memsz filesz-gt-memsz
                COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/make_malformed_elf.py
                ${_fix_dir}/boot_stage/bin/init_libc
                ${_fix_dir}/boot_stage/sbin/mal-segment-beyond segment-beyond
                COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/make_malformed_elf.py
                ${_fix_dir}/boot_stage/bin/init_libc ${_fix_dir}/boot_stage/sbin/mal-bad-interp
                bad-interp
                COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/make_malformed_elf.py
                ${_fix_dir}/boot_stage/bin/init_libc
                ${_fix_dir}/boot_stage/sbin/mal-entry-outside entry-outside
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/exec_argv_probe ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/boot_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/ld.stub.so ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_main ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E make_directory
                ${_fix_dir}/boot_stage/${_exec_long_rel}
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_main
                ${_fix_dir}/boot_stage/${_exec_long_rel}/interp_main
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_exec_perm ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_exec_search ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/ld.astia.so ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/libfixture.so ${_fix_dir}/libfixture_base.so
                ${_fix_dir}/libfixture_ifunc.so ${_fix_dir}/libcopyfixture.so
                ${_fix_dir}/libdlfixture.so ${_fix_dir}/libdlglobal.so
                ${_fix_dir}/libdlnd.so ${_fix_dir}/libdlfixture_dep.so
                ${_fix_dir}/libdlfixture_user.so
                ${_fix_dir}/libdlctor.so ${_fix_dir}/libdlctor_dep.so
                ${_fix_dir}/libdlctor_fini.so
                ${_fix_dir}/libdl_dep_base.so ${_fix_dir}/libdl_dep_b.so
                ${_fix_dir}/libdl_dep_c.so ${_fix_dir}/libdl_dep_a.so
                ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_link ${_fix_dir}/interp_ifunc
                ${_fix_dir}/interp_copy ${_fix_dir}/interp_dlopen ${_fix_dir}/interp_now
                ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/libfixture_versions.so ${_fix_dir}/libverstub.so
                ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_ver ${_fix_dir}/interp_badver
                ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_nophdr ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/libfixture_gnu.so ${_fix_dir}/libfixture_semihash.so
                ${_fix_dir}/libfixture_tpoff32.so ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_gnu ${_fix_dir}/interp_tpoff32
                ${_fix_dir}/interp_relative_ro ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_relro ${_fix_dir}/interp_relro_ok
                ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/libfixture_dynamic_tls.so ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/interp_dyntls ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_libc_shared_so} ${_fix_dir}/boot_stage/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/dyn_libc ${_fix_dir}/boot_stage/bin/
                COMMAND ${CMAKE_COMMAND} -E make_directory
                ${_fix_dir}/boot_stage/jail/lib
                COMMAND ${CMAKE_COMMAND} -E make_directory
                ${_fix_dir}/boot_stage/jail/etc
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_libc_shared_so} ${_fix_dir}/boot_stage/jail/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/ld.astia.so ${_fix_dir}/boot_stage/jail/lib/
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_init_libc_image} ${_fix_dir}/boot_stage/jail/init_libc
                COMMAND ${CMAKE_COMMAND} -E copy
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/passwd ${_fix_dir}/boot_stage/jail/etc/passwd
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/boot_stage ${_fix_dir}/boot_initrd.cpio
                mod sbin/init sbin/truncated-elf bin/init_libc
                bin/exec_argv_probe
                bin/interp_main lib/ld.stub.so lib/ld.astia.so lib/libfixture.so
                ${_exec_long_rel}/interp_main
                bin/interp_exec_perm bin/interp_exec_search
                lib/libfixture_base.so lib/libfixture_ifunc.so
                bin/interp_link bin/interp_now bin/interp_nophdr bin/interp_ifunc
                bin/interp_copy lib/libcopyfixture.so
                bin/interp_relro bin/interp_relro_ok
                lib/libdlfixture.so lib/libdlglobal.so lib/libdlnd.so
                lib/libdlfixture_dep.so lib/libdlfixture_user.so
                lib/libdlctor.so lib/libdlctor_dep.so lib/libdlctor_fini.so
                lib/libdl_dep_base.so lib/libdl_dep_b.so lib/libdl_dep_c.so
                lib/libdl_dep_a.so
                bin/interp_dlopen
                lib/libfixture_dynamic_tls.so bin/interp_dyntls
                lib/libfixture_versions.so lib/libverstub.so bin/interp_ver
                bin/interp_badver
                lib/libc.so bin/dyn_libc etc/passwd etc/group
                lib/libfixture_gnu.so lib/libfixture_semihash.so
                lib/libfixture_tpoff32.so bin/interp_gnu bin/interp_tpoff32
                bin/interp_relative_ro
                jail/init_libc jail/lib/libc.so jail/lib/ld.astia.so jail/etc/passwd
                tmp dev
                DEPENDS ${_boot_fixture_artifacts}
                ${_init_libc_dep}
                ${CMAKE_CURRENT_SOURCE_DIR}/make_truncated_elf.sh
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/passwd
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/group
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_libc_shared_target}
                COMMENT "Packing boot initrd boot_initrd.cpio"
        )
        # Cpio images are test inputs, not sources of any target, so build them as
        # part of the default build to guarantee they exist before ctest runs.
        # One target owns all three archives: a custom command OUTPUT listed in
        # several independent targets gets its rule copied into each
        # build.make, and parallel recursive makes then pack or compress the
        # same file concurrently (astiakrn#409).  The gzip/zstd names stay as
        # aliases because the initrd rebuild guard builds them.
        add_custom_target(astia_boot_initrd ALL
                DEPENDS ${_fix_dir}/boot_initrd.cpio
                ${_fix_dir}/boot_initrd.cpio.gz
                ${_fix_dir}/boot_initrd.cpio.zst)

        add_custom_command(
                OUTPUT ${_fix_dir}/boot_initrd.cpio.gz
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh gzip
                ${ASTIA_GZIP} ${_fix_dir}/boot_initrd.cpio
                ${_fix_dir}/boot_initrd.cpio.gz
                DEPENDS ${_fix_dir}/boot_initrd.cpio
                ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh
                COMMENT "Compressing boot initrd with gzip")
        add_custom_target(astia_boot_initrd_gzip DEPENDS astia_boot_initrd)

        add_custom_command(
                OUTPUT ${_fix_dir}/boot_initrd.cpio.zst
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh zstd
                ${ASTIA_ZSTD} ${_fix_dir}/boot_initrd.cpio
                ${_fix_dir}/boot_initrd.cpio.zst
                DEPENDS ${_fix_dir}/boot_initrd.cpio
                ${CMAKE_CURRENT_SOURCE_DIR}/compress_initrd.sh
                COMMENT "Compressing boot initrd with zstd")
        add_custom_target(astia_boot_initrd_zstd DEPENDS astia_boot_initrd)

        # Userspace drawing fixture: a statically linked libc program that
        # paints the scanout through /dev/gfx and parks.  The UKI drawing
        # test embeds the packed initrd as /sbin/init.
        astia_add_boot_fixture(${_fix_dir}/gfx_draw_init.o
                ${CMAKE_CURRENT_SOURCE_DIR}/gfx_draw_init.c
                FLAGS -c -fPIE -ffreestanding -fno-stack-protector
                -fno-asynchronous-unwind-tables -mno-red-zone -fno-builtin
                -I${ASTIA_KERNEL_SOURCE_DIR}/include
                -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                -I${ASTIA_KERNEL_SOURCE_DIR}/../libc/include
                COMMENT "Compiling gfx draw fixture")
        astia_add_boot_link(${_fix_dir}/gfx_draw_init
                OBJECTS ${_fix_dir}/crt0.o ${_fix_dir}/gfx_draw_init.o
                FLAGS -nostdlib -static -Wl,-no-pie -Wl,-e,_start
                -Wl,-Ttext-segment=0x40000000
                $<TARGET_FILE:astia_userspace_libc> -lgcc
                DEPENDS astia_userspace_crt0 astia_userspace_libc
                COMMENT "Linking gfx draw fixture")
        add_custom_command(
                OUTPUT ${_fix_dir}/gfx_draw_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory
                ${_fix_dir}/gfx_draw_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/gfx_draw_init
                ${_fix_dir}/gfx_draw_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/gfx_draw_stage ${_fix_dir}/gfx_draw_initrd.cpio sbin/init
                DEPENDS ${_fix_dir}/gfx_draw_init
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing gfx draw initrd")
        add_custom_target(astia_gfx_draw_initrd ALL
                DEPENDS ${_fix_dir}/gfx_draw_initrd.cpio)

        add_custom_command(
                OUTPUT ${_fix_dir}/module_missing_dependency.km
                COMMAND ${CMAKE_COMMAND} -E copy
                $<TARGET_OBJECTS:astia_module_missing_dependency_object>
                ${_fix_dir}/module_missing_dependency.km
                DEPENDS $<TARGET_OBJECTS:astia_module_missing_dependency_object>
                COMMENT "Copying invalid-dependency ET_REL fixture")
        astia_add_fixture_producer(astia_fixture_module_missing_dependency
                ${_fix_dir}/module_missing_dependency.km)

        add_custom_command(
                OUTPUT ${_fix_dir}/module_syscall_init
                COMMAND ${CMAKE_C_COMPILER} -nostdlib -static -Wl,-no-pie
                -Wl,-e,_start -Wl,-Ttext-segment=0x40000000
                -o ${_fix_dir}/module_syscall_init
                $<TARGET_OBJECTS:astia_module_syscall_init_object>
                DEPENDS $<TARGET_OBJECTS:astia_module_syscall_init_object>
                ${ASTIA_KERNEL_SOURCE_DIR}/include/astia/api/syscalls.h
                COMMENT "Linking module syscall userspace fixture")

        add_custom_command(
                OUTPUT ${_fix_dir}/module_syscall_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory
                ${_fix_dir}/module_syscall_stage/sbin
                ${_fix_dir}/module_syscall_stage/bin
                ${_fix_dir}/module_syscall_stage/mod
                ${_fix_dir}/module_syscall_stage/etc
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/module_syscall_init
                ${_fix_dir}/module_syscall_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/module_syscall_init
                ${_fix_dir}/module_syscall_stage/bin/init_libc
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/hello_initrd.km
                ${_fix_dir}/module_syscall_stage/mod/hello.km
                COMMAND ${CMAKE_COMMAND} -E copy
                ${_fix_dir}/module_missing_dependency.km
                ${_fix_dir}/module_syscall_stage/mod/bad-dependency.km
                COMMAND dd if=${_fix_dir}/hello_initrd.km
                of=${_fix_dir}/module_syscall_stage/mod/truncated.elf
                bs=64 count=1 status=none
                COMMAND dd if=/dev/zero
                of=${_fix_dir}/module_syscall_stage/mod/huge.bin
                bs=1024 count=1025 status=none
                COMMAND ${CMAKE_COMMAND} -E copy
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/passwd
                ${_fix_dir}/module_syscall_stage/etc/passwd
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/module_syscall_stage
                ${_fix_dir}/module_syscall_initrd.cpio
                mod sbin/init bin/init_libc etc/passwd
                DEPENDS ${_fix_dir}/module_syscall_init
                ${_fix_dir}/hello_initrd.km ${_fix_dir}/module_missing_dependency.km
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/passwd
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing module syscall initrd")
        add_custom_target(astia_module_syscall_initrd ALL
                DEPENDS ${_fix_dir}/module_syscall_initrd.cpio)

        astia_add_qemu_boot_test(astia_module_syscall_boot
                TIMEOUT 300
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/module_syscall_initrd.cpio
                "hello.km rc=0"
                "spawn reaped pid=1 status=0 path=/sbin/init"
                "path=/bin/init_libc"
                "core: selftest ok"
        )

        add_custom_command(
                OUTPUT ${_fix_dir}/production_exit_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory
                ${_fix_dir}/production_exit_stage/sbin
                COMMAND ${CMAKE_C_COMPILER} -nostdlib -static -Wl,-no-pie
                -Wl,-e,_start -Wl,-Ttext-segment=0x40000000
                -o ${_fix_dir}/init_exit
                $<TARGET_OBJECTS:astia_production_exit_init>
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/init_exit
                ${_fix_dir}/production_exit_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/production_exit_stage
                ${_fix_dir}/production_exit_initrd.cpio
                sbin/init
                DEPENDS $<TARGET_OBJECTS:astia_production_exit_init>
                ${CMAKE_CURRENT_SOURCE_DIR}/init_exit.c
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing production init exit initrd")
        add_custom_target(astia_production_exit_initrd ALL
                DEPENDS ${_fix_dir}/production_exit_initrd.cpio)

        port_qemu_load(x86_64-pc)
        set(_port_qemu_timeout ${PORT_QEMU_TIMEOUT})

        astia_add_qemu_boot_test(astia_initrd_boot
                TIMEOUT ${_port_qemu_timeout}
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/boot_initrd.cpio
                "devfs: mounted /dev"
                "mod: devfs resident rc=0"
                "mod: mod/hello_initrd.km rc=0"
                "selftest: statx ok"
                "user thread exit pid="
                "spawn reaped pid=1 status=0 path=/sbin/init"
                "astia: aio deferred ok"
                "astia: aio deferred backpressure ok"
                "astia: tty aio owner ok"
                "astia: credentials ok"
                "astia: effective credentials ok"
                "astia: waitpid signal ok"
                "astia: sigign pending ok"
                "astia: sigchld autoreap ok"
                "astia: sigsuspend mask ok"
                "astia: libc ok"
                "astia: mkdir symlink ok"
                "astia: open excl symlink ok"
                "astia: mkfifo ok"
                "astia: exit parked waiters start"
                "astia: exec permission ok"
                "astia: execvp search ok"
                "astia: exec long path ok"
                "astia: exec path limit ok"
                "astia: random ok"
                "astia: interp ok"
                "astia: interp exec permission ok"
                "astia: exec search permission ok"
                "astia: exec rollback ok"
                "astia: exec argv limits ok"
                "astia: w^x ok"
                "astia: copy reloc ok"
                "astia: relro ok"
                "astia: ver ok"
                "astia: ver reject ok"
                "astia: ld ok"
                "astia: dyntls ok"
                "astia: ld eager ok"
                "astia: ld nophdr ok"
                "astia: gnu-hash ok"
                "astia: tpoff32 ok"
                "astia: relative ro ok"
                "astia: exec repeat ok"
                "astia: dyn tls clone ok"
                "astia: dl binding growth ok"
                "astia: ifunc ok"
                "astia: sigpipe ok"
                "astia: setpgid exec ok"
                "astia: libc.so ok"
                "astia: dlopen ok"
                LABELS "component;boot;qemu;kernel;deterministic"
        )

        astia_add_qemu_boot_test(astia_chroot
                TIMEOUT 300
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/boot_initrd.cpio
                "astia: chroot ok"
                "astia: chroot exec ok"
                "astia: libc ok"
        )

        # This test boots the whole userspace suite twice (once per boot) to
        # compare the /dev/urandom prefix, so it needs twice the budget of a
        # single-boot image test.
        astia_add_qemu_boot_test(astia_urandom_fresh_boot
                TIMEOUT 720
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_urandom_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/boot_initrd.cpio)

        astia_add_qemu_boot_test(astia_initrd_boot_gzip
                TIMEOUT ${_port_qemu_timeout}
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/boot_initrd.cpio.gz
                "fs::initrd: gzip container"
                "mod: mod/hello_initrd.km rc=0"
                "selftest: statx ok"
                "astia: libc ok"
                "astia: ld ok"
                "astia: gnu-hash ok"
                "astia: tpoff32 ok"
                "astia: relative ro ok"
                "astia: exec repeat ok"
                "astia: exec argv limits ok"
                "astia: dyn tls clone ok"
                "astia: dl binding growth ok"
        )

        astia_add_qemu_boot_test(astia_initrd_boot_zstd
                TIMEOUT ${_port_qemu_timeout}
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/boot_initrd.cpio.zst
                "fs::initrd: zstd container"
                "mod: mod/hello_initrd.km rc=0"
                "selftest: statx ok"
                "astia: libc ok"
                "astia: ld ok"
                "astia: gnu-hash ok"
                "astia: tpoff32 ok"
                "astia: relative ro ok"
                "astia: exec repeat ok"
                "astia: exec argv limits ok"
                "astia: dyn tls clone ok"
                "astia: dl binding growth ok"
        )

        astia_add_qemu_boot_test(astia_production_init_exit
                TIMEOUT 30
                FIXTURES_REQUIRED astia-qemu-artifacts
                COMMAND ${CMAKE_COMMAND} -E env
                QEMU=${ASTIA_QEMU}
                ASTIA_KERNEL=$<TARGET_FILE:astiakrn>
                ASTIA_INITRD=${_fix_dir}/production_exit_initrd.cpio
                PYTHON=${Python3_EXECUTABLE}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_init_exit.sh)

        add_subdirectory(native)
        add_custom_command(
                OUTPUT ${_fix_dir}/native_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_stage/bin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_stage/etc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemond ${_fix_dir}/native_stage/sbin/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemondctl ${_fix_dir}/native_stage/bin/daemonctl
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_ps ${_fix_dir}/native_stage/bin/ps
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_stage/etc/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_init_libc_image} ${_fix_dir}/native_stage/bin/init_libc
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_stage ${_fix_dir}/native_boot_initrd.cpio
                sbin/init sbin/daemond bin/daemonctl bin/ps bin/init_libc etc/daemond
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init ${_fix_dir}/native_daemond
                ${_fix_dir}/native_daemondctl ${_fix_dir}/native_ps
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${_libc_shared_target} astia_userspace_libc_shared
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing native init/daemond initrd")
        add_custom_target(astia_native_boot_initrd
                DEPENDS ${_fix_dir}/native_boot_initrd.cpio)
        # An empty unit directory has no services.  daemond must stay resident
        # instead of exiting and taking PID 1 down, so the kernel never
        # finishes its lifecycle; the bounded timeout is the expected
        # outcome and the patterns pin the reason.
        astia_add_qemu_boot_test(astia_native_daemond_idle
                TIMEOUT 60
                COMMAND env
                ASTIA_EXPECT_TIMEOUT=1
                ASTIA_REQUIRE_SELFTEST=0
                ASTIA_BOOT_QEMU_TIMEOUT=6
                "ASTIA_FORBID_PATTERN=daemond: clean shutdown"
                sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_boot_initrd.cpio
                "init: daemond started"
                "daemond: started"
                "daemond: no services configured$<SEMICOLON> idling")

        add_custom_command(
                OUTPUT ${_fix_dir}/native_service_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_service_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_service_stage/bin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_service_stage/etc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_service_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_service_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_service_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_service_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemond ${_fix_dir}/native_service_stage/sbin/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_true ${_fix_dir}/native_service_stage/bin/true
                COMMAND ${CMAKE_COMMAND} -E copy ${_init_libc_image} ${_fix_dir}/native_service_stage/bin/init_libc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_service_stage/etc/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/service/true.yaml ${_fix_dir}/native_service_stage/etc/daemond/true.yaml
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_service_stage ${_fix_dir}/native_service_boot_initrd.cpio
                sbin/init sbin/daemond bin/true bin/init_libc etc/daemond
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init ${_fix_dir}/native_daemond
                ${_fix_dir}/native_true
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${_libc_shared_target} astia_userspace_libc_shared
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/service/true.yaml
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing native service supervision initrd")
        astia_add_qemu_boot_test(astia_native_daemond_service
                TIMEOUT 300
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_service_boot_initrd.cpio
                "init: daemond started"
                "daemond: reaped service pid="
                "daemond: restarting service: true attempt=1"
                "daemond: clean shutdown"
                "init: clean shutdown")
        add_custom_target(astia_native_service_boot_initrd ALL
                DEPENDS ${_fix_dir}/native_service_boot_initrd.cpio)

        # SIGTERM escalation: the supervised service ignores SIGTERM, while a
        # child outside its process group asks daemonctl to stop.  The
        # supervisor must SIGKILL the service before it reports success, then
        # shut down cleanly (a failed stop keeps it resident and times out).
        add_custom_command(
                OUTPUT ${_fix_dir}/native_escalation_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_escalation_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_escalation_stage/bin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_escalation_stage/etc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_escalation_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_escalation_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_escalation_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_escalation_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemond ${_fix_dir}/native_escalation_stage/sbin/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemondctl ${_fix_dir}/native_escalation_stage/bin/daemonctl
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_stop_client ${_fix_dir}/native_escalation_stage/bin/stop-client
                COMMAND ${CMAKE_COMMAND} -E copy ${_init_libc_image} ${_fix_dir}/native_escalation_stage/bin/init_libc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_escalation_stage/etc/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/escalation/stop-client.yaml ${_fix_dir}/native_escalation_stage/etc/daemond/stop-client.yaml
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_escalation_stage ${_fix_dir}/native_escalation_boot_initrd.cpio
                sbin/init sbin/daemond bin/daemonctl bin/stop-client bin/init_libc etc/daemond
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init ${_fix_dir}/native_daemond
                ${_fix_dir}/native_daemondctl ${_fix_dir}/native_stop_client
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/escalation/stop-client.yaml
                ${_libc_shared_target} astia_userspace_libc_shared
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing native daemond SIGKILL escalation initrd")
        astia_add_qemu_boot_test(astia_native_daemond_escalation
                TIMEOUT 300
                COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_escalation_boot_initrd.cpio
                "init: daemond started"
                "daemond: reaped service pid="
                "ignored SIGTERM$<SEMICOLON> sent SIGKILL"
                "daemond: clean shutdown"
                "init: clean shutdown")
        add_custom_target(astia_native_escalation_boot_initrd ALL
                DEPENDS ${_fix_dir}/native_escalation_boot_initrd.cpio)

        add_custom_command(
                OUTPUT ${_fix_dir}/native_failure_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_failure_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_failure_stage/bin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_failure_stage/etc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_failure_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_failure_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_failure_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_failure_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemond ${_fix_dir}/native_failure_stage/sbin/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemondctl ${_fix_dir}/native_failure_stage/bin/daemonctl
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_ps ${_fix_dir}/native_failure_stage/bin/ps
                COMMAND ${CMAKE_COMMAND} -E copy ${_init_libc_image} ${_fix_dir}/native_failure_stage/bin/init_libc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_failure_stage/etc/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/failure/malformed.yaml ${_fix_dir}/native_failure_stage/etc/daemond/malformed.yaml
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_failure_stage ${_fix_dir}/native_failure_boot_initrd.cpio
                sbin/init sbin/daemond bin/daemonctl bin/ps bin/init_libc etc/daemond
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init ${_fix_dir}/native_daemond
                ${_fix_dir}/native_daemondctl ${_fix_dir}/native_ps
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/failure/malformed.yaml
                ${_libc_shared_target} astia_userspace_libc_shared
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing failing native daemond initrd")
        astia_add_qemu_boot_test(astia_native_daemond_failure
                TIMEOUT 300
                COMMAND env
                ASTIA_EXPECT_QEMU_STATUS=3
                ASTIA_REQUIRE_SELFTEST=0
                "ASTIA_FORBID_PATTERN=core: selftest ok"
                sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_failure_boot_initrd.cpio
                "daemond: unit malformed:"
                "init: daemond exited status="
                "init: daemond failed")
        add_custom_target(astia_native_failure_boot_initrd ALL
                DEPENDS ${_fix_dir}/native_failure_boot_initrd.cpio)

        # Visibility: configured services run ps and daemonctl, so the boot
        # log proves the supervisor is one visible process with PPID 1 and
        # that the control socket reaches it.
        add_custom_command(
                OUTPUT ${_fix_dir}/native_visibility_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_visibility_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_visibility_stage/bin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_visibility_stage/etc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_visibility_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_visibility_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_visibility_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_visibility_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemond ${_fix_dir}/native_visibility_stage/sbin/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemondctl ${_fix_dir}/native_visibility_stage/bin/daemonctl
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_ps ${_fix_dir}/native_visibility_stage/bin/ps
                COMMAND ${CMAKE_COMMAND} -E copy ${_init_libc_image} ${_fix_dir}/native_visibility_stage/bin/init_libc
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_visibility_stage/etc/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/visibility/ps.yaml ${_fix_dir}/native_visibility_stage/etc/daemond/ps.yaml
                COMMAND ${CMAKE_COMMAND} -E copy ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/visibility/daemonctl.yaml ${_fix_dir}/native_visibility_stage/etc/daemond/daemonctl.yaml
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_visibility_stage ${_fix_dir}/native_visibility_boot_initrd.cpio
                sbin/init sbin/daemond bin/daemonctl bin/ps bin/init_libc etc/daemond
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init ${_fix_dir}/native_daemond
                ${_fix_dir}/native_daemondctl ${_fix_dir}/native_ps
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/visibility/ps.yaml
                ${ASTIA_KERNEL_SOURCE_DIR}/../daemond/tests/units/visibility/daemonctl.yaml
                ${_libc_shared_target} astia_userspace_libc_shared
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing native daemond visibility initrd")
        add_custom_target(astia_native_visibility_boot_initrd
                DEPENDS ${_fix_dir}/native_visibility_boot_initrd.cpio)
        astia_add_qemu_boot_test(astia_native_daemond_visibility
                TIMEOUT 300
                COMMAND env
                "ASTIA_EXPECT_ONCE_PATTERN=daemond: started"
                "ASTIA_EXPECT_ONCE_REGEX=^[0-9]+[[:space:]]+1[[:space:]]+.*[[:space:]]/sbin/daemond[[:space:]]*$"
                sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_visibility_boot_initrd.cpio
                "PID    PPID   PGID   UID    GID    STAT CTTY       COMMAND"
                "services=2"
                "service=daemonctl state=running"
                "daemond: reaped service pid="
                "daemond: clean shutdown"
                "init: clean shutdown")

        # A missing unit directory must be reported and must not terminate
        # the supervisor: PID 1 still has a live child.
        add_custom_command(
                OUTPUT ${_fix_dir}/native_missing_rc_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_missing_rc_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_missing_rc_stage/bin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_missing_rc_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_missing_rc_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_missing_rc_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_missing_rc_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemond ${_fix_dir}/native_missing_rc_stage/sbin/daemond
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_daemondctl ${_fix_dir}/native_missing_rc_stage/bin/daemonctl
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_missing_rc_stage ${_fix_dir}/native_missing_rc_boot_initrd.cpio
                sbin/init sbin/daemond bin/daemonctl
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init ${_fix_dir}/native_daemond
                ${_fix_dir}/native_daemondctl
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${_libc_shared_target} astia_userspace_libc_shared
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing native daemond missing-rc initrd")
        add_custom_target(astia_native_missing_rc_boot_initrd
                DEPENDS ${_fix_dir}/native_missing_rc_boot_initrd.cpio)
        astia_add_qemu_boot_test(astia_native_daemond_missing_rc
                TIMEOUT 60
                COMMAND env
                ASTIA_EXPECT_TIMEOUT=1
                ASTIA_REQUIRE_SELFTEST=0
                ASTIA_BOOT_QEMU_TIMEOUT=6
                sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_missing_rc_boot_initrd.cpio
                "init: daemond started"
                "daemond: no unit directory /etc/daemond$<SEMICOLON> starting with no services"
                "daemond: no services configured$<SEMICOLON> idling")

        # Launch failure is diagnosed by init itself, before the kernel panics.
        add_custom_command(
                OUTPUT ${_fix_dir}/native_launch_failure_boot_initrd.cpio
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_launch_failure_stage/sbin
                COMMAND ${CMAKE_COMMAND} -E make_directory ${_fix_dir}/native_launch_failure_stage/lib
                COMMAND ${CMAKE_COMMAND} -E copy ${_libc_shared_so}
                ${_fix_dir}/native_launch_failure_stage/lib/libc.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/ld.astia.so
                ${_fix_dir}/native_launch_failure_stage/lib/ld.astia.so
                COMMAND ${CMAKE_COMMAND} -E copy ${_fix_dir}/native_init ${_fix_dir}/native_launch_failure_stage/sbin/init
                COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                ${_fix_dir}/native_launch_failure_stage ${_fix_dir}/native_launch_failure_boot_initrd.cpio
                sbin/init
                lib/libc.so lib/ld.astia.so
                DEPENDS ${_fix_dir}/native_init
                astia_native_programs
                ${_init_libc_dep} astia_boot_initrd
                ${_libc_shared_target} astia_userspace_libc_shared
                ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                COMMENT "Packing native init launch-failure initrd")
        add_custom_target(astia_native_launch_failure_boot_initrd
                DEPENDS ${_fix_dir}/native_launch_failure_boot_initrd.cpio)
        astia_add_qemu_boot_test(astia_native_daemond_launch_failure
                TIMEOUT 300
                COMMAND env
                ASTIA_EXPECT_QEMU_STATUS=3
                ASTIA_REQUIRE_SELFTEST=0
                "ASTIA_FORBID_PATTERN=init: daemond started"
                sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_boot_test.sh
                ${ASTIA_QEMU} $<TARGET_FILE:astiakrn_test>
                ${_fix_dir}/native_launch_failure_boot_initrd.cpio
                "init: cannot start /sbin/daemond: errno=2")

        add_custom_target(astia_native_initrd_fixtures ALL
                DEPENDS astia_native_boot_initrd
                astia_native_service_boot_initrd
                astia_native_failure_boot_initrd
                astia_native_visibility_boot_initrd
                astia_native_missing_rc_boot_initrd
                astia_native_launch_failure_boot_initrd)

        # Touch one packaged binary and assert the archive content moves.  The
        # extra targets repack every archive that consumed the touched file so
        # the build tree is left consistent.
        function(astia_add_initrd_rebuild_guard name archive input)
            add_test(NAME ${name}
                    COMMAND ${CMAKE_COMMAND}
                    "-DASTIA_BUILD_DIR=${CMAKE_BINARY_DIR}"
                    "-DASTIA_ARCHIVE=${archive}"
                    "-DASTIA_TOUCH_INPUT=${input}"
                    "-DASTIA_BUILD_TARGETS=${ARGN}"
                    -P ${ASTIA_CMAKE_DIR}/initrd_rebuild_guard.cmake)
            set_tests_properties(${name} PROPERTIES
                    LABELS "build;initrd;deterministic"
                    FIXTURES_REQUIRED astia-qemu-artifacts
                    RUN_SERIAL TRUE
                    TIMEOUT 300)
        endfunction()
        astia_add_initrd_rebuild_guard(astia_initrd_rebuild_native_daemond
                ${_fix_dir}/native_boot_initrd.cpio ${_fix_dir}/native_daemond
                astia_native_initrd_fixtures astia_native_escalation_boot_initrd)
        astia_add_initrd_rebuild_guard(astia_initrd_rebuild_boot_initrd
                ${_fix_dir}/boot_initrd.cpio ${_init_libc_image}
                astia_boot_initrd astia_boot_initrd_gzip astia_boot_initrd_zstd
                astia_native_initrd_fixtures
                astia_native_escalation_boot_initrd)

        function(astia_add_power_syscall_fixture name operation)
            astia_add_compile_command(${_fix_dir}/${name}.o
                    COMMAND ${CMAKE_C_COMPILER} -c -ffreestanding -fno-pic -fno-pie
                    -fno-builtin -fno-stack-protector -fno-asynchronous-unwind-tables
                    -mno-red-zone -I${ASTIA_KERNEL_SOURCE_DIR}/include -I${ASTIA_KERNEL_SOURCE_DIR}/include/arch/${ARCH}
                    -DASTIA_POWER_FIXTURE_OPERATION=${operation}
                    -o ${_fix_dir}/${name}.o
                    ${CMAKE_CURRENT_SOURCE_DIR}/power_syscall_qemu_fixture.c
                    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/power_syscall_qemu_fixture.c
                    COMMENT "Compiling ${name} userspace power fixture")
            add_custom_command(
                    OUTPUT ${_fix_dir}/${name}_initrd.cpio
                    COMMAND ${CMAKE_COMMAND} -E make_directory
                    ${_fix_dir}/${name}_stage/sbin
                    COMMAND ${CMAKE_C_COMPILER} -nostdlib -static -Wl,-no-pie
                    -Wl,-e,_start -Wl,-Ttext-segment=0x40000000
                    -o ${_fix_dir}/${name}_stage/sbin/init ${_fix_dir}/${name}.o
                    COMMAND ${CMAKE_COMMAND} -E env ASTIA_CPIO=${ASTIA_CPIO}
                    sh ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                    ${_fix_dir}/${name}_stage ${_fix_dir}/${name}_initrd.cpio sbin/init
                    DEPENDS ${_fix_dir}/${name}.o
                    ${CMAKE_CURRENT_SOURCE_DIR}/make_cpio_archive.sh
                    COMMENT "Building ${name} userspace power fixture")
        endfunction()
        astia_add_power_syscall_fixture(power_reboot ASTIA_POWER_REBOOT)
        astia_add_power_syscall_fixture(power_shutdown ASTIA_POWER_SHUTDOWN)

        add_custom_target(astia_power_syscall_fixtures ALL
                DEPENDS ${_fix_dir}/power_reboot_initrd.cpio
                ${_fix_dir}/power_shutdown_initrd.cpio)

        if (GRUB_FILE AND GRUB_MKRESCUE AND XORRISO)
            add_custom_target(astia_grub_iso ALL
                    COMMAND BUILD=${CMAKE_BINARY_DIR}/grub ISO=${CMAKE_BINARY_DIR}/astia-grub.iso
                            KERNEL_TARGET=astiakrn_test
                            ${ASTIA_KERNEL_SOURCE_DIR}/scripts/make-grub-iso.sh
                    BYPRODUCTS ${CMAKE_BINARY_DIR}/astia-grub.iso
                    DEPENDS astiakrn_test
                    WORKING_DIRECTORY ${ASTIA_KERNEL_SOURCE_DIR}
                    COMMENT "Building GRUB Multiboot2 ISO")
            astia_add_qemu_boot_test(astia_grub_smp_boot
                    TIMEOUT 30
                    LABELS grub
                    COMMAND env ASTIA_GRUB_EXPECT_AP_WORK=1 ASTIA_GRUB_EXPECT_APIC_TOPOLOGY=1
                            sh ${ASTIA_KERNEL_SOURCE_DIR}/scripts/test-grub-smp.sh
                    ${CMAKE_BINARY_DIR}/astia-grub.iso)
            astia_add_qemu_boot_test(astia_grub_framebuffer_boot
                    TIMEOUT 30
                    LABELS grub
                    COMMAND env ASTIA_GRUB_EXPECT_FRAMEBUFFER=ready sh ${ASTIA_KERNEL_SOURCE_DIR}/scripts/test-grub-smp.sh
                    ${CMAKE_BINARY_DIR}/astia-grub.iso)
            astia_add_qemu_boot_test(astia_grub_smp4_boot
                    TIMEOUT 30
                    LABELS grub
                    COMMAND env ASTIA_SMP=4 ASTIA_GRUB_EXPECT_AP_WORK=1
                            ASTIA_GRUB_EXPECT_APIC_TOPOLOGY=1
                            sh ${ASTIA_KERNEL_SOURCE_DIR}/scripts/test-grub-smp.sh
                            ${CMAKE_BINARY_DIR}/astia-grub.iso)
        endif ()

        if (GRUB_FILE AND GRUB_MKRESCUE AND XORRISO)
            add_custom_target(astia_acpi_grub_iso
                    COMMAND ${CMAKE_COMMAND} -E make_directory
                            ${CMAKE_BINARY_DIR}/acpi-grub/boot/grub
                    COMMAND ${CMAKE_COMMAND} -E copy
                            $<TARGET_FILE:astiakrn_acpi>
                            ${CMAKE_BINARY_DIR}/acpi-grub/boot/astiakrn
                    COMMAND ${CMAKE_COMMAND} -E copy
                            ${ASTIA_KERNEL_SOURCE_DIR}/grub.cfg
                            ${CMAKE_BINARY_DIR}/acpi-grub/boot/grub/grub.cfg
                    COMMAND ${GRUB_FILE} --is-x86-multiboot2
                            $<TARGET_FILE:astiakrn_acpi>
                    COMMAND ${GRUB_MKRESCUE} -o ${CMAKE_BINARY_DIR}/astia-acpi.iso
                            ${CMAKE_BINARY_DIR}/acpi-grub
                    BYPRODUCTS ${CMAKE_BINARY_DIR}/astia-acpi.iso
                    DEPENDS astiakrn_acpi
                    COMMENT "Building ACPI GRUB Multiboot2 ISO")

            astia_add_qemu_boot_test(acpi_q35_shutdown
                    TIMEOUT 300
                    LABELS "acpi;deterministic"
                    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_acpi_q35.sh
                    shutdown ${ASTIA_QEMU} ${CMAKE_BINARY_DIR}/astia-acpi.iso)

            astia_add_qemu_boot_test(acpi_q35_malformed_rsdp
                    TIMEOUT 40
                    LABELS "acpi;deterministic"
                    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_acpi_q35.sh
                    reject-rsdp ${ASTIA_QEMU}
                    $<TARGET_FILE:astiakrn_acpi_reject>)

            astia_add_qemu_boot_test(acpi_q35_malformed_aml
                    TIMEOUT 40
                    LABELS "acpi;deterministic"
                    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_acpi_q35.sh
                    reject-aml ${ASTIA_QEMU}
                    $<TARGET_FILE:astiakrn_acpi_reject>)

            function(astia_add_power_syscall_iso target fixture iso_name)
                add_custom_target(${target}
                        COMMAND ${CMAKE_COMMAND} -E make_directory
                                ${CMAKE_BINARY_DIR}/${fixture}-iso/boot/grub
                        COMMAND ${CMAKE_COMMAND} -E copy
                                $<TARGET_FILE:astiakrn_test>
                                ${CMAKE_BINARY_DIR}/${fixture}-iso/boot/astiakrn
                        COMMAND ${CMAKE_COMMAND} -E copy
                                ${_fix_dir}/${fixture}_initrd.cpio
                                ${CMAKE_BINARY_DIR}/${fixture}-iso/boot/initrd.cpio
                        COMMAND ${CMAKE_COMMAND} -E copy
                                ${CMAKE_CURRENT_SOURCE_DIR}/integration/power-grub.cfg
                                ${CMAKE_BINARY_DIR}/${fixture}-iso/boot/grub/grub.cfg
                        COMMAND ${GRUB_FILE} --is-x86-multiboot2
                                $<TARGET_FILE:astiakrn_test>
                        COMMAND ${GRUB_MKRESCUE} -o ${CMAKE_BINARY_DIR}/${iso_name}
                                ${CMAKE_BINARY_DIR}/${fixture}-iso
                        BYPRODUCTS ${CMAKE_BINARY_DIR}/${iso_name}
                        DEPENDS astiakrn_test ${_fix_dir}/${fixture}_initrd.cpio
                                ${CMAKE_CURRENT_SOURCE_DIR}/integration/power-grub.cfg
                        COMMENT "Building ${fixture} power-syscall GRUB ISO")
            endfunction()
            astia_add_power_syscall_iso(astia_power_reboot_iso power_reboot
                    astia-power-reboot.iso)
            astia_add_power_syscall_iso(astia_power_shutdown_iso power_shutdown
                    astia-power-shutdown.iso)

            astia_add_qemu_boot_test(acpi_q35_power_reboot
                    TIMEOUT 300
                    LABELS "acpi;deterministic"
                    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_acpi_q35.sh
                    syscall-reboot ${ASTIA_QEMU}
                    ${CMAKE_BINARY_DIR}/astia-power-reboot.iso)

            astia_add_qemu_boot_test(acpi_q35_power_shutdown
                    TIMEOUT 300
                    LABELS "acpi;deterministic"
                    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/integration/run_acpi_q35.sh
                    syscall-shutdown ${ASTIA_QEMU}
                    ${CMAKE_BINARY_DIR}/astia-power-shutdown.iso)
        endif ()
    else ()
        message(STATUS "astia: qemu-system-x86_64 not found; skipping astia_kernel_boot")
    endif ()
        endif()
endif ()

astia_append_test_label("kernel;deterministic")
foreach (_astia_vga_test IN ITEMS astia_pvh_test astia_framebuffer_test astia_virtual_tty_test)
    if(TEST ${_astia_vga_test})
        astia_add_test_label(${_astia_vga_test} "vga;pvh;ttv0")
    endif()
endforeach()
foreach (_astia_ext4_test IN ITEMS astia_ext4_test astia_ext4_real_test astia_ext4_vfs_test astia_ext4_rw_vfs_test astia_ext4_sparse_test ext4_journal_vfs_test ext4_stock_test ext4_mmp_test ext4_meta_bg_test ext4_big_test ext4_legacy_test ext4_orphan_test ext4_indexed_test)
    if(TEST ${_astia_ext4_test})
        astia_add_test_label(${_astia_ext4_test} "ext4;filesystem")
    endif()
endforeach()
