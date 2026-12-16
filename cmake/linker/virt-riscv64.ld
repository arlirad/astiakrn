OUTPUT_FORMAT(elf64-littleriscv)
OUTPUT_ARCH(riscv)
ENTRY(_start)

/* 2 MiB into RAM: OpenSBI runs from the RAM base and QEMU places the
   generated DTB low in RAM, so the image never claims the first megabyte. */
KERNEL_BASE  = 0x80200000;
STACK_SIZE   = 0x10000;
VECTOR_ALIGN = 64;

INCLUDE port-common.ld

/* The shared layout has no architecture-specific data symbols; RISC-V code
   built with linker relaxation needs the small-data anchor. */
__global_pointer$ = __data_start + 0x800;
