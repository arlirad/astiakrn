/*
 * QEMU `malta`, big-endian MIPS32.
 *
 * The CPU starts in the KSEG0 window at 0x80100000, and QEMU's malta ELF
 * loader translates KSEG0 segment addresses to physical memory, so the image
 * is both linked and loaded at 0x80100000.  CP0 EBase points at the dedicated
 * vector page (KERNEL_BASE + 0x1000): refill at EBase + 0x000, general
 * exception at EBase + 0x180.
 */
OUTPUT_ARCH(mips)
ENTRY(_start)

KERNEL_BASE = 0x80100000;
STACK_SIZE = 0x10000;
VECTOR_ALIGN = 0x1000;

__global_pointer = 0;

/* The entry runs no C++ static constructors and the image has no dynamic
   initializers (init_array census, astiakrn#419/#1255): fail the link if one
   reappears. */
ASTIA_ASSERT_NO_INIT_ARRAY = 1;

INCLUDE port-common.ld

/* The frame allocator works in physical addresses and reserves
   [__kernel_start, __kernel_end).  port-common.ld defines the pair at their
   link (virtual, KSEG0) addresses, so rebase them here: Malta RAM starts at
   physical 0 and KSEG0 maps it at 0x80000000. */
__kernel_start = 0x00100000;
__kernel_end = __image_end - 0x80000000;

/* The fixed MIPS vector slots at EBase+0x200 (cache error) and EBase+0x280
   (IV) are stubbed in exception.S and must stay clear of the frame handler
   in .text.handler. */
ASSERT(__mips_exception_handler >= 0x80101300,
       "MIPS exception handler overlaps the fixed vector slots")
ASSERT(__mips_cache_error_vector == 0x80101200,
       "MIPS cache error vector is not at EBase + 0x200")
ASSERT(__mips_special_interrupt_vector == 0x80101280,
       "MIPS special interrupt vector is not at EBase + 0x280")
