# Compiler-specific freestanding/kernel settings
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # Freestanding: no host libc, no builtins, and critically no position
    # independent code / stack protector (there is no dynamic loader and
    # QEMU's -kernel loader expects a static ET_EXEC image).
    set(_astia_freestanding "-ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector")

    # Interrupt handlers run on the interrupted thread's stack and overwrite
    # the 128-byte red zone below RSP, so no function may keep data there.
    if (ARCH STREQUAL "x86_64")
        set(_astia_freestanding "${_astia_freestanding} -mno-red-zone")
    endif ()

    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${_astia_freestanding} -fno-omit-frame-pointer -Wall -Wextra -Werror")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${_astia_freestanding} -fno-omit-frame-pointer -Wall -Wextra -Werror")
    set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -fno-pie -fno-pic")

    if (ARCH STREQUAL "x86_64")
        # The kernel image links in the top 2 GiB of the higher half. The
        # default -mcmodel=small assumes zero-extendable low addresses, which
        # truncates up there; -mcmodel=kernel uses sign-extended addressing.
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -mcmodel=kernel")
        set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -mcmodel=kernel")
    endif ()

    if (ARCH STREQUAL "ppc")
        # 32-bit PowerPC has no 64-bit atomic instructions: Clang lowers
        # 8-byte atomics to compiler-runtime calls (provided by arch/ppc's
        # runtime.cpp).  That is a deliberate, documented cost, not a bug.
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-atomic-alignment")
    endif ()

    # GCC 16 reports its runtime through pass-through options such as
    # "-pass-through=-lgcc_s_asneeded".  CMake's compiler ABI probe turns
    # those into implicit "-lgcc_s_asneeded"/"-latomic_asneeded" libraries,
    # but freestanding link flags suppress the driver's own -L path.  Add the
    # compiler's runtime directory explicitly so those scripts resolve.
    if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
        execute_process(
                COMMAND ${CMAKE_C_COMPILER} -print-file-name=libgcc_s.so
                OUTPUT_VARIABLE _astia_libgcc
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
        get_filename_component(_astia_libgcc_dir "${_astia_libgcc}" DIRECTORY)

        if (_astia_libgcc_dir)
            add_link_options("-L${_astia_libgcc_dir}")
        endif ()
    endif ()

    # Produce a static, non-PIE ELF that fits QEMU's -kernel loader.  A port
    # that links with GNU ld directly (SPARC) gets the equivalent flags from
    # its own toolchain file instead of the Clang driver.
    if (NOT ARCH STREQUAL "sparc")
        add_link_options(-nostdlib -nostartfiles -nodefaultlibs -static -Wl,-no-pie -Wl,--build-id=none)
    endif ()
endif ()
