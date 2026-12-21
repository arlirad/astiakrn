/*
 * PSCI CPU_ON entry point for a secondary CPU.
 *
 * The firmware starts the CPU at EL1 with the MMU and caches disabled and x0
 * holding the context pointer passed to CPU_ON.  The translation regime and
 * GIC are installed by the C++ continuation once a stack exists; this stub
 * only selects SP_EL1 and switches to the per-CPU stack.
 */

.section .text, "ax"
.balign 4
.global astia_aarch64_secondary_entry
.type astia_aarch64_secondary_entry, %function
astia_aarch64_secondary_entry:
    msr spsel, #1
    ldr x1, [x0]
    mov sp, x1
    bl astia_aarch64_secondary_main
0:
    wfe
    b 0b
.size astia_aarch64_secondary_entry, . - astia_aarch64_secondary_entry
