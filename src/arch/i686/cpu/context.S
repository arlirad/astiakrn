.text

/* 32-bit cooperative context switch.
 *
 * struct context layout (context.cpp): ebx 0, ebp 4, esi 8, edi 12,
 * esp 16, eip 20.  cdecl arguments: old at 4(%esp), next at 8(%esp).
 */
.global astia_context_switch_raw
.type astia_context_switch_raw, @function
astia_context_switch_raw:
    movl 4(%esp), %eax
    movl 8(%esp), %edx

    /* Save the callee-saved registers and a resume point. */
    movl %ebx, 0(%eax)
    movl %ebp, 4(%eax)
    movl %esi, 8(%eax)
    movl %edi, 12(%eax)
    movl %esp, 16(%eax)
    movl $.Lresume, 20(%eax)

    /* Restore the next context and enter it. */
    movl 0(%edx), %ebx
    movl 4(%edx), %ebp
    movl 8(%edx), %esi
    movl 12(%edx), %edi
    movl 16(%edx), %esp
    jmp *20(%edx)

.Lresume:
    ret
.size astia_context_switch_raw, .-astia_context_switch_raw

/* Ring-3 trampoline: %esp points at the synthetic iret frame
 * (eip, cs, eflags, esp, ss) built by context_prepare_user. */
.global context_user_iret
.type context_user_iret, @function
context_user_iret:
    iret
.size context_user_iret, .-context_user_iret

/* Fork trampoline: %esp points at [popal image][vector/error? no]
 * The frame is the iret frame preceded by the saved general registers,
 * restored with popal before iret. */
.global context_fork_iret
.type context_fork_iret, @function
context_fork_iret:
    popal
    iret
.size context_fork_iret, .-context_fork_iret
