/* i686 PC bring-up image.
 *
 * QEMU's Multiboot1 loader reads the ELF32 segments at their physical
 * addresses and enters _start in 32-bit protected mode.  The image loads at
 * the conventional 1 MiB mark; the Multiboot header sits first in
 * .text.boot, so it stays within the first 8192 bytes of the file.
 *
 * port-common.ld is INCLUDE()d from the linker search path: the boot target
 * adds -L <kernel>/cmake/linker. */
OUTPUT_FORMAT(elf32-i386)
OUTPUT_ARCH(i386)
ENTRY(_start)

KERNEL_BASE = 0x00100000;
STACK_SIZE = 0x10000;

/* The i686 entry runs no C++ static constructors, and the image has no
   dynamic initializers left: fail the link if one reappears (astiakrn#419). */
ASTIA_ASSERT_NO_INIT_ARRAY = 1;

/* x86 keeps no vector table in the image (the IDT lives in .bss and is
   loaded with lidt), so this only groups the text layout. */
VECTOR_ALIGN = 16;

INCLUDE port-common.ld
