/*
 * QEMU pseries (PAPR) ppc64 bring-up image.
 *
 * The shared port layout owns the section structure; this script only sets
 * the big-endian PowerPC ELF format and the pseries load window.
 *
 * The image is linked at 0x400000.  QEMU's pseries loader translates ELF
 * virtual addresses as (addr & 0x0fffffff) + kernel-addr, where kernel-addr
 * defaults to 0x400000, so the default machine relocates this image to
 * 0x800000.  The smoke runner passes -machine pseries,kernel-addr=0 so the
 * linked and runtime addresses agree; start.S is position-independent up to
 * the first stack/TOC setup but the C++ stage uses absolute data addresses.
 */
OUTPUT_FORMAT(elf64-powerpc)
OUTPUT_ARCH(powerpc:common64)
ENTRY(_start)

KERNEL_BASE = 0x400000;
STACK_SIZE  = 0x20000;
VECTOR_ALIGN = 4;

INCLUDE port-common.ld
