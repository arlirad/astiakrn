OUTPUT_FORMAT(elf64-littleaarch64)
OUTPUT_ARCH(aarch64)
ENTRY(_start)

/* The shared section layout lives in port-common.ld; the kernel link adds
   -L<kernel>/cmake/linker so INCLUDE resolves. */
KERNEL_BASE = 0x40400000;
STACK_SIZE = 0x20000;
VECTOR_ALIGN = 2048;

/* The entry runs no C++ static constructors and the image has no dynamic
   initializers (init_array census, astiakrn#419/#1255): fail the link if one
   reappears. */
ASTIA_ASSERT_NO_INIT_ARRAY = 1;

INCLUDE port-common.ld
