/*
 * efi.S - 64-bit kernel entry for an image loaded by the UKI stub.
 *
 * The stub enters _start_efi in long mode with firmware page tables active
 * and %rcx = physical address of the efi_handoff (Microsoft x64 ABI).  We install the same boot
 * page tables the PVH path builds in 32-bit mode (identity 1 GiB, plus the
 * kernel_base and image_base windows over it), then call kmain_entry in the
 * higher half.
 *
 * The .boot.* sections are identity-linked, so every label below resolves to
 * the physical address the stub copied the image to.
 */

.section .boot.text, "ax"
.code64
.global _start_efi
_start_efi:
    cli

    /* The stub calls this as a Microsoft x64 function pointer, so the
     * handoff arrives in %rcx.  Keep it across the page-table setup. */
    movq %rcx, %rbx

    movq $boot_stack_top, %rsp
    movq %rsp, %rbp

    /* Identity map the first 1 GiB using 2 MiB pages. */
    xorl %eax, %eax
    leaq boot_pd(%rip), %rdi
    movl $512, %ecx
1:
    movl %eax, %edx
    orl  $0x83, %edx                /* PRESENT | RW | PS(2MiB) */
    movl %edx, (%rdi)
    movl $0, 4(%rdi)
    addl $0x200000, %eax
    addq $8, %rdi
    decl %ecx
    jnz  1b

    /* PDPTs share the identity PD; the kernel_base window sits at PDPT
     * index 0 and the image_base window at index 510 (top 2 GiB of the
     * slot), exactly as in boot.S. */
    leaq boot_pd(%rip), %rax
    orl  $0x03, %eax

    leaq boot_pdpt(%rip), %rdi
    movq %rax, (%rdi)
    leaq boot_pdpt_hi(%rip), %rdi
    movq %rax, (%rdi)
    leaq boot_pdpt_img(%rip), %rdi
    movq %rax, 4080(%rdi)

    leaq boot_pdpt(%rip), %rax
    orl  $0x03, %eax
    leaq boot_pml4(%rip), %rdi
    movq %rax, (%rdi)

    leaq boot_pdpt_hi(%rip), %rax
    orl  $0x03, %eax
    movq %rax, 2048(%rdi)           /* 256 * 8: kernel_base */

    leaq boot_pdpt_img(%rip), %rax
    orl  $0x03, %eax
    movq %rax, 4088(%rdi)           /* 511 * 8: image_base */

    leaq boot_pml4(%rip), %rax
    movq %rax, %cr3

    /* UEFI keeps its thread pointer in GS (and sometimes FS).  The kernel
     * expects both bases to be zero until it installs its own per-CPU
     * state, so clear them before the first C++ instruction runs. */
    xorl %eax, %eax
    xorl %edx, %edx
    movl $0xc0000100, %ecx          /* IA32_FS_BASE */
    wrmsr
    movl $0xc0000101, %ecx          /* IA32_GS_BASE */
    wrmsr

    /* kmain_entry links into the higher half, so load it absolutely. */
    movq %rbx, %rdi
    cld
    movabs $kmain_entry, %rax
    call *%rax

1:
    hlt
    jmp 1b
