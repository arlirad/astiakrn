/* Interrupt entry common path (i686).
 *
 * Every stub in isrs_gen.S has pushed a uniform frame - [dummy] error code,
 * then vector number - on top of the CPU-pushed frame (EIP, CS, EFLAGS; a
 * ring transition would add ESP/SS, which we do not have yet, so the struct
 * in interrupts.hpp ends at eflags).  isr_common saves the GPRs with
 * `pushal`, 16-byte aligns the stack (interrupts may land in a function
 * that was relying on an arbitrary alignment, and the i386 SysV ABI wants
 * %esp 16-byte aligned at the call), and calls the boot-layer dispatcher
 * with the frame pointer.
 *
 * %esi carries the frame pointer across the call: it is callee-saved, and
 * the value the interrupted code observed is restored by `popal` anyway.
 *
 * The register push order below defines the `interrupt_frame` field order
 * in interrupts.hpp (lowest address = last pushed = first field).
 */

.text
.global isr_common
.type isr_common, @function
isr_common:
    pushal
    cld

    movl %esp, %esi        /* frame pointer; callee-saved across the call */
    andl $-16, %esp        /* i386 SysV: 16-byte alignment at the call */
    subl $12, %esp
    pushl %esi             /* arg1: the register frame */
    call astia_i686_interrupt_dispatch

    /* Post-dispatch return hook, same contract as x86_64's
       astia_interrupt_user_return: the fault path only queues a termination
       (kill_pending), so without this iret retries the faulting instruction
       forever - no syscall exit hook runs on that path.  The hook is a no-op
       unless the frame came from ring 3 and a kill is pending. */
    subl $12, %esp
    pushl %esi
    call astia_i686_interrupt_user_return
    addl $16, %esp

    movl %esi, %esp
    popal
    addl $8, %esp          /* drop vector + error code */
    iret
.size isr_common, .-isr_common
