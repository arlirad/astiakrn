/*
 * Sony PSP, little-endian MIPS (Allegrex).
 *
 * RAM is physical 0x08000000 (32 MiB on the PSP-1000), seen through KSEG0 at
 * 0x88000000. The IPL loader copies the image there and enters at _start.
 *
 * jpcsp lets only code running in 0x88000000-0x887FFFFF (or in the range the
 * IPL loader registered) touch MMIO, so the kernel must stay inside the first
 * 8 MiB of RAM.
 *
 * Allegrex has one exception vector, at EBase (CP0 register 25), with no
 * +0x180 offset for the general vector.
 */
OUTPUT_ARCH(mips)
ENTRY(_start)

KERNEL_BASE = 0x88000000;
STACK_SIZE = 0x10000;
VECTOR_ALIGN = 0x1000;

__global_pointer = 0;

ASTIA_ASSERT_NO_INIT_ARRAY = 1;

INCLUDE port-common.ld

/* The frame allocator works in physical addresses. */
__kernel_start = 0x08000000;
__kernel_end = __image_end - 0x80000000;

ASSERT(__image_end <= 0x88800000,
       "PSP kernel image must end below 0x88800000 (jpcsp MMIO window)")
/* The bring-up image has its own vector; the generic kernel uses the
   refill slot of src/arch/mips/exception.S, which Allegrex enters for every
   exception. */
ASSERT(DEFINED(__psp_exception_vector) ? (__psp_exception_vector & 0xFFF) == 0
                                       : (__mips_tlb_refill_vector & 0xFFF) == 0,
       "PSP exception vector must be page aligned (it is EBase)")
