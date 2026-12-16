# Freestanding ARMv7-A cross toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-armv7-virt.cmake
# The x86 target keeps using the host/default toolchain.

set(ASTIA_PORT_ARCH armv7)
set(ASTIA_PORT_TRIPLE armv7a-none-eabi)
set(ASTIA_PORT_MACHINE_FLAGS "-march=armv7-a -marm -mfloat-abi=soft")

# 32-bit ARM needs the 64-bit integer helpers (__aeabi_uldivmod and friends)
# from a compiler runtime; the installed one is arm-none-eabi's libgcc.
find_program(_astia_armv7_gcc NAMES arm-none-eabi-gcc)
if (_astia_armv7_gcc)
    execute_process(
            COMMAND ${_astia_armv7_gcc} -print-libgcc-file-name
            OUTPUT_VARIABLE _astia_armv7_libgcc
            OUTPUT_STRIP_TRAILING_WHITESPACE)
    get_filename_component(ASTIA_PORT_RUNTIME_LIBRARY_DIR
            "${_astia_armv7_libgcc}" DIRECTORY)
endif ()

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)
