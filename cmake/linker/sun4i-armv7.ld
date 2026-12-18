OUTPUT_FORMAT(elf32-littlearm)
OUTPUT_ARCH(arm)
ENTRY(_start)

/* sunxi u-boot loads the kernel at RAM + 32 KiB, and QEMU's cubieboard
   machine maps SDRAM at 0x40000000.  Keeping the image at 0x40008000 leaves
   the ATAGS (0x40000100) and a u-boot DTB (RAM base) below it untouched. */
KERNEL_BASE = 0x40008000;
STACK_SIZE = 0x10000;

/* ARMv7-A vectors are 32-byte aligned in the image. */
VECTOR_ALIGN = 32;

/* C++ exception tables are discarded; the ARM EH ABI still references
   their section bounds. */
PROVIDE(__exidx_start = 0);
PROVIDE(__exidx_end = 0);

INCLUDE port-common.ld
