# The userspace CRT0 object shared by the ring-3 fixture images.
#
# This lives in its own directory on purpose: the Unix Makefiles generator
# copies a custom command's rule into every target in the SAME directory that
# depends on its output, and each target is driven by its own recursive make -
# parallel builds then compile crt0.o concurrently (the follow-up to
# astiakrn#397, astiakrn#404).  Consumers in other directories keep the file
# in DEPENDS (timestamp tracking) and add astia_userspace_crt0 for ordering.

astia_add_compile_command(${_fix_dir}/crt0.o
        COMMAND ${CMAKE_C_COMPILER} ${ASTIA_API_WIDTH_FLAGS} -c -ffreestanding -fPIE -fno-builtin
        -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone
        -o ${_fix_dir}/crt0.o ${ASTIA_KERNEL_SOURCE_DIR}/tests/crt0.S
        DEPENDS ${ASTIA_KERNEL_SOURCE_DIR}/tests/crt0.S
        COMMENT "Compiling userspace CRT0 fixture")
add_custom_target(astia_userspace_crt0
        DEPENDS ${_fix_dir}/crt0.o)
