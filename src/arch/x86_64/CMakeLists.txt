add_library(arch_x86_64 STATIC
        boot/init.cpp
        boot/image_map.cpp
        boot/ap_trampoline.S

        cpu/cpu.cpp
        cpu/tsc.cpp
        cpu/context.cpp
        cpu/context.S
        cpu/gdt.cpp
        cpu/gdt.S
        cpu/smp.cpp
        cpu/syscall.S
        cpu/user.S

        irq/interrupts.cpp
        irq/isrs.S
        irq/pic.cpp
        irq/pit.cpp
        irq/lapic.cpp
        irq/hpet.cpp
        ${CMAKE_CURRENT_BINARY_DIR}/isrs_gen.S

        mm/address_space.cpp
        mm/page_map.cpp
        mm/layout.cpp

        pci/pci_config.cpp
        pci/pci_mmio_owner.cpp

        platform/platform.cpp
        platform/entropy.cpp
        platform/rtc.cpp
        platform/identity.cpp

        debug/panic.cpp
        debug/panic_format.cpp
)

# The 256 per-vector entry stubs (and their address table) are mechanical;
# gen_isrs.sh emits them so the error-code/vector bookkeeping lives in one
# place instead of 256 hand-written blocks.
add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/isrs_gen.S
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/irq/gen_isrs.sh ${CMAKE_CURRENT_BINARY_DIR}/isrs_gen.S
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/irq/gen_isrs.sh
        COMMENT "Generating ISR stubs isrs_gen.S"
        VERBATIM
)

target_include_directories(arch_x86_64 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/boot
        ${CMAKE_CURRENT_SOURCE_DIR}/cpu
        ${CMAKE_CURRENT_SOURCE_DIR}/irq
        ${CMAKE_CURRENT_SOURCE_DIR}/mm
        ${CMAKE_CURRENT_SOURCE_DIR}/pci
        ${CMAKE_CURRENT_SOURCE_DIR}/platform
        ${CMAKE_CURRENT_SOURCE_DIR}/debug
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${ASTIA_KERNEL_SOURCE_DIR}/src/log
)

target_link_libraries(arch_x86_64 PUBLIC
        libcore
        mm
        dev
        log
        acpi_madt
)
