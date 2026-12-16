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
