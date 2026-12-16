OUTPUT_FORMAT(elf64-littleaarch64)
OUTPUT_ARCH(aarch64)
ENTRY(_start)

/* The shared section layout lives in port-common.ld; the kernel link adds
   -L<kernel>/cmake/linker so INCLUDE resolves. */
KERNEL_BASE = 0x40400000;
STACK_SIZE = 0x20000;
VECTOR_ALIGN = 2048;

INCLUDE port-common.ld
