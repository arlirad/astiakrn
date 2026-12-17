/*
 * QEMU ppce500: 32-bit big-endian e500v2, RAM at physical address 0.
 * QEMU places the device tree at runtime and passes it in r3, so the image
 * stays in the low part of RAM and never assumes where the DTB lives.
 */
OUTPUT_FORMAT(elf32-powerpc)
OUTPUT_ARCH(powerpc)
ENTRY(_start)

KERNEL_BASE  = 0x01000000;
STACK_SIZE   = 0x10000;
VECTOR_ALIGN = 16;

INCLUDE port-common.ld
