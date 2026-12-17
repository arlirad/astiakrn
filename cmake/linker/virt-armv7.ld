OUTPUT_FORMAT(elf32-littlearm)
OUTPUT_ARCH(arm)
ENTRY(_start)

/* 2 MiB into RAM: QEMU places the generated DTB at the RAM base and may
   place an initrd after the kernel, so the image never claims the first
   megabyte. */
KERNEL_BASE = 0x40200000;
STACK_SIZE = 0x10000;

/* ARMv7-A vectors are 32-byte aligned in the image. */
VECTOR_ALIGN = 32;

/* C++ exception tables are discarded; the ARM EH ABI still references
   their section bounds. */
PROVIDE(__exidx_start = 0);
PROVIDE(__exidx_end = 0);

INCLUDE port-common.ld
