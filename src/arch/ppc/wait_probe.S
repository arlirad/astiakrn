/* The e500v2 QEMU model does not implement `wait`, while e500 hardware does.
 * Keep the instruction in its own symbol so the program-exception dispatcher
 * can identify exactly this illegal instruction and resume after it. */
.section .bss
.p2align 2
.globl ppc_wait_available
ppc_wait_available:
    .space 4

.text

.globl ppc_wait_site
.type ppc_wait_site, @function
ppc_wait_site:
    wait
.globl ppc_wait_site_after
ppc_wait_site_after:
    blr
.size ppc_wait_site, . - ppc_wait_site
