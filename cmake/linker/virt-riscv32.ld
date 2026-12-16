OUTPUT_FORMAT(elf32-littleriscv)
OUTPUT_ARCH(riscv)
ENTRY(_start)

/* 2 MiB into RAM: QEMU/OpenSBI run from the RAM base and QEMU places the
   generated DTB low in RAM, so the image never claims the first megabyte. */
KERNEL_BASE = 0x80200000;
STACK_SIZE = 0x10000;

/* RISC-V direct trap vectors only need 4-byte alignment. */
VECTOR_ALIGN = 4;

INCLUDE port-common.ld

/* The shared layout keeps the target-specific attribute section out of the
   image; RISC-V spells it .riscv.attributes. */
SECTIONS
{
    /DISCARD/ :
    {
        *(.riscv.attributes)
    }
}
