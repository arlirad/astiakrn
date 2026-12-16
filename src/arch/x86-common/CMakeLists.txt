# Code shared by the x86 ports (x86_64 and i686).
#
# Everything here is CPU-architecture-level: interrupt-controller protocols,
# descriptor/entry encodings, MSR/CPUID helpers.  Bus and device abstractions
# stay in src/hw.  Each x86 arch library links this one, so an implementation
# exists exactly once.
add_library(arch_x86_common STATIC
        ioapic.cpp
        pic.cpp
        pit.cpp
)

target_include_directories(arch_x86_common PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

# The 256 per-vector ISR stubs are mechanical and identical for both x86
# ports apart from the push mnemonic and table word width; the arch custom
# commands call this script with their bitness.
set(ASTIA_X86_ISR_GENERATOR "${CMAKE_CURRENT_SOURCE_DIR}/gen_isrs.sh"
        CACHE INTERNAL "x86 ISR stub generator")
