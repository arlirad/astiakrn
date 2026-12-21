# Freestanding RISC-V 64-bit port toolchain for the QEMU virt kernel target.
#
# Select it explicitly on the kernel configure line:
#   -DCMAKE_TOOLCHAIN_FILE=kernel/cmake/toolchain-riscv64-virt.cmake
# The x86 target keeps using the host/default toolchain.

set(ASTIA_PORT_ARCH riscv64)
set(ASTIA_TRIPLE riscv64-unknown-elf)
# The toolchain's C library is the lp64d one; the kernel itself stays
# integer-only.
set(ASTIA_CPU_FLAGS
        "-march=rv64imac_zicsr_zifencei_zicntr -mabi=lp64d -mcmodel=medany -msmall-data-limit=0")
set(ASTIA_ENDIAN little)

include(${CMAKE_CURRENT_LIST_DIR}/toolchain-port-common.cmake)

# clang's bare-metal driver does not know where the GNU RISC-V sysroot lives.
# Point it at the installed GCC so the target C and C++ headers resolve; the
# kernel still links freestanding (no libc/libstdc++).
file(GLOB _astia_riscv_gcc_dirs "/usr/lib/gcc/riscv64-linux-gnu/*")
list(FILTER _astia_riscv_gcc_dirs INCLUDE REGEX "/[0-9]+(\\.[0-9]+)*$")
if (_astia_riscv_gcc_dirs)
    list(SORT _astia_riscv_gcc_dirs COMPARE NATURAL ORDER DESCENDING)
    list(GET _astia_riscv_gcc_dirs 0 _astia_riscv_gcc_dir)

    # The distro keeps the target C library headers inside the cross
    # sysroot, which clang's GCC probe does not add on its own.
    get_filename_component(_astia_riscv_gcc_prefix
            "${_astia_riscv_gcc_dir}/../../../.." ABSOLUTE)
    set(_astia_riscv_sysroot_include
            "${_astia_riscv_gcc_prefix}/riscv64-linux-gnu/usr/include")
    set(_astia_riscv_libc_flag "")
    if (EXISTS "${_astia_riscv_sysroot_include}")
        set(_astia_riscv_libc_flag "-isystem ${_astia_riscv_sysroot_include}")
    endif ()

    set(CMAKE_C_FLAGS_INIT
            "${CMAKE_C_FLAGS_INIT} --gcc-install-dir=${_astia_riscv_gcc_dir} ${_astia_riscv_libc_flag}")
    set(CMAKE_CXX_FLAGS_INIT
            "${CMAKE_CXX_FLAGS_INIT} -stdlib=libstdc++ --gcc-install-dir=${_astia_riscv_gcc_dir} ${_astia_riscv_libc_flag} -Wno-unused-command-line-argument")

    # Flags for the module custom commands, which invoke the compiler driver
    # directly instead of going through CMake's flag variables.
    set(ASTIA_PORT_MODULE_FLAGS
            "--target=${ASTIA_TRIPLE} ${ASTIA_CPU_FLAGS} -stdlib=libstdc++ --gcc-install-dir=${_astia_riscv_gcc_dir} ${_astia_riscv_libc_flag}")

    # -stdlib only affects compilation; silence the driver warning on the link
    # line, where it follows every other flag (including -Werror).
    set(CMAKE_EXE_LINKER_FLAGS_INIT
            "${CMAKE_EXE_LINKER_FLAGS_INIT} -Wno-unused-command-line-argument")
else ()
    # No cross GCC: clang falls back to the host libstdc++ headers, whose
    # target config includes glibc's <features.h>.  The shim stands in for it
    # (there is no target C library at all here).
    set(CMAKE_CXX_FLAGS_INIT
            "${CMAKE_CXX_FLAGS_INIT} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")
astia_port_expose_host_c_includes()

    set(ASTIA_PORT_MODULE_FLAGS
            "--target=${ASTIA_TRIPLE} ${ASTIA_CPU_FLAGS} -isystem ${CMAKE_CURRENT_LIST_DIR}/freestanding-libc-shim")

    # The bare-metal driver does not consume every link flag; -Werror turns
    # that warning into a failure.
    string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -Wno-unused-command-line-argument")
endif ()
