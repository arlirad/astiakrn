add_library(arch_mips64 STATIC
        start.S
        vectors.S
        context.S
        context.cpp
        cpu.cpp
        interrupts.cpp
        mmio.cpp
        pci_config.cpp
        port.cpp
        signal.cpp
        timer.cpp
        tlb.cpp
        layout.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common/page_table.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common/asid.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common/tlb_pair.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common/kernel_tlb.cpp
)

# The TLB-backed page_map belongs to the generic kernel only: the
# self-contained bring-up image links neither the frame allocator nor the log.
if (ASTIA_MIPS64_GENERIC)
    target_sources(arch_mips64 PRIVATE page_map.cpp)
endif ()
target_include_directories(arch_mips64 PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips-common)
