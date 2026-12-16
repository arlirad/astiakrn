# Freestanding RISC-V 32-bit cross toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-riscv32-virt.cmake

set(ASTIA_PORT_ARCH riscv32)
set(ASTIA_PORT_TRIPLE riscv32-unknown-elf)
# The shared port linker layout has no __global_pointer$ anchor, so disable
# the RISC-V small-data optimization: nothing lands in .sdata/.sbss and the
# kernel never needs a gp-relative base.
set(ASTIA_PORT_MACHINE_FLAGS
        "-march=rv32imac_zicsr_zifencei_zicntr -mabi=ilp32 -mcmodel=medany -msmall-data-limit=0")

# 32-bit RISC-V needs the 64-bit integer helpers (__udivdi3 and friends) from
# a compiler runtime; the installed Clang ships builtins for riscv32.
find_program(_astia_riscv32_clang NAMES clang)
if (_astia_riscv32_clang)
    execute_process(
            COMMAND ${_astia_riscv32_clang} --target=riscv32-unknown-elf
                    -march=rv32imac_zicsr_zifencei_zicntr -mabi=ilp32
                    -print-libgcc-file-name
            OUTPUT_VARIABLE _astia_riscv32_runtime
            OUTPUT_STRIP_TRAILING_WHITESPACE)
    if (_astia_riscv32_runtime)
        get_filename_component(ASTIA_PORT_RUNTIME_LIBRARY_DIR
                "${_astia_riscv32_runtime}" DIRECTORY)
    endif ()
endif ()

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
