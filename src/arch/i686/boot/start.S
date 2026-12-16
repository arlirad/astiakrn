/*
 * Multiboot1 entry for the i686 PC early-boot stage.
 *
 * QEMU's -kernel loader recognises the Multiboot1 header in a 32-bit ELF and
 * enters _start in protected mode (the boot path decision is documented in
 * docs/i686-pc-boot.md).  The loader leaves the boot magic in %eax and the
 * Multiboot information pointer in %ebx; both are preserved across the .bss
 * clear and handed to the C++ stage as its arguments.
 *
 * The stage is a single flat 32-bit image: no stack is supplied by the
 * loader, so the entry sets one up from the linker script and calls the C++
 * entry.
 */

.set MULTIBOOT_HEADER_MAGIC, 0x1BADB002
/* Bit 0: page-align boot modules.  Bit 1: provide the memory map. */
.set MULTIBOOT_HEADER_FLAGS, 0x00000003
.set MULTIBOOT_HEADER_CHECKSUM, -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_HEADER_FLAGS)

/* The header must sit in the first 8192 bytes of the file and be 4-byte
 * aligned; the shared linker layout places .boot.header (which keeps
 * .multiboot) at the image start. */
.section .multiboot, "a"
.align 4
.global multiboot_header
multiboot_header:
    .long MULTIBOOT_HEADER_MAGIC
    .long MULTIBOOT_HEADER_FLAGS
    .long MULTIBOOT_HEADER_CHECKSUM

.section .text.boot, "ax"
.code32
.global _start
.type _start, @function
_start:
    cli
    cld

    /* Keep the Multiboot handoff registers out of the .bss clear: the
       clear uses %eax/%ecx/%edi. */
    movl %eax, %esi
    movl %ebx, %edx

    /* Clear .bss before any C code runs; the stage stack lives at the end
       of it, so set up %esp afterwards. */
    movl $__bss_start, %edi
    movl $__bss_end, %ecx
    subl %edi, %ecx
    xorl %eax, %eax
    rep stosb

    movl $__stack_top, %esp
    xorl %ebp, %ebp

    /* cdecl arguments (magic, info), with %esp 16-byte aligned at the
       call so the C++ ABI holds even before the first frame. */
    subl $8, %esp
    pushl %edx
    pushl %esi
    call astia_i686_early_main

.Lhalt:
    cli
    hlt
    jmp .Lhalt
.size _start, . - _start
