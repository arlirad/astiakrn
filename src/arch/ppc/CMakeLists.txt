add_library(arch_ppc STATIC
        start.S
        vectors.S
        rfmci_probe.S
        wait_probe.S
        cpu.cpp
        exception.cpp
        runtime.cpp
        tlb.cpp
        timer.cpp
)

target_include_directories(arch_ppc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

# The generic kernel graph needs the full arch contract (context switch,
# page_map over TLB1, decrementer timer, console platform, IRQ routing).
# The bring-up image stays self-contained and never pulls these objects in.
if (ASTIA_PPC_GENERIC)
    target_sources(arch_ppc PRIVATE
            context.S
            mpic.cpp
            pci.cpp
            port.cpp
            generic_support.cpp
            page_map.cpp
    )
    target_compile_definitions(arch_ppc PRIVATE ASTIA_PPC_GENERIC=1)
endif ()
