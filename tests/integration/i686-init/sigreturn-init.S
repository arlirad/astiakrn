/*
 * Minimal static i686 /sbin/init for the ring-3 signal-frame smoke:
 *
 *   Phase 1 - fault delivery:
 *   1. install a SIGSEGV handler (ASTIA_SA_SIGINFO) with a restorer;
 *   2. fault on an unmapped address;
 *   3. the handler checks its cdecl arguments (restorer, signo, info and
 *      context slots), writes a marker into the saved context (eax) and
 *      points the saved eip past the fault;
 *   4. the handler returns into the restorer, which issues
 *      SYS_SIGRETURN(context) with the context pointer it finds at [esp+8];
 *   5. the resumed code checks the marker, then
 *
 *   Phase 2 - syscall-exit delivery:
 *   6. install a SIGUSR1 handler and kill(self, SIGUSR1); the signal is
 *      delivered on the kill syscall's exit through the int 0x80 image;
 *   7. that handler rewrites the saved context with eax = 0x43 and resumes
 *      at after_usr1.
 *
 *   Phase 3 - plain handler (no ASTIA_SA_SIGINFO):
 *   8. install a SIGUSR2 handler without the flag and kill(self, SIGUSR2);
 *   9. the handler asserts the i386 SysV entry alignment (esp % 16 == 12),
 *      the signo slot, and that the context slot is populated anyway, then
 *      rewrites the saved context with eax = 0x44 and resumes at done;
 *      done exits with 0x44.
 *
 * The kernel's reap log line "init exited pid=1 status=17408" (0x44 << 8) is
 * the user-mode marker: the Astia ABI has no synchronous write syscall, so
 * the handlers' markers travel through the restored register image into the
 * exit status.
 *
 * Failure exits: 0x70 the fault returned, 0x71 signo, 0x72 info/siginfo,
 * 0x73 context/eip, 0x74 sigaction, 0x75 sigreturn returned, 0x76 the
 * restorer slot at [esp], 0x77 the phase-1 marker, 0x78 the phase-2 signal
 * was never entered, 0x79 phase-2 sigaction, 0x7a phase-2 signo, 0x7b
 * phase-2 info, 0x7c phase-2 context/eip, 0x7d phase-3 sigaction,
 * 0x7e phase-3 alignment, 0x7f phase-3 signo, 0x80 phase-3 context,
 * 0x81 phase-2 marker.
 */
    .text
    .globl _start
_start:
    /* astia_sigaction_t: handler, mask, flags, restorer. */
    movl $handler_segv, action
    movl $0, action + 4
    movl $4, action + 8         /* ASTIA_SA_SIGINFO */
    movl $restorer, action + 12

    movl $21, %eax             /* SYS_SIGACTION */
    movl $11, %ebx             /* SIGSEGV */
    movl $action, %ecx
    xorl %edx, %edx
    int $0x80

    testl %eax, %eax
    js action_failed

    /* Fault on an unmapped address: the kernel must enter the handler. */
    movl $0xdeadbe00, %eax
fault_insn:
    movl (%eax), %ebx

    /* The faulting load returned without a signal. */
    movl $0x70, %ebx
    jmp exit

after_segv:
    cmpl $0x42, %eax           /* the handler's saved-eax marker */
    jne marker_bad

    /* Phase 2: the same contract, but entered from the int 0x80 exit. */
    movl $handler_usr1, action2
    movl $0, action2 + 4
    movl $4, action2 + 8       /* ASTIA_SA_SIGINFO */
    movl $restorer, action2 + 12

    movl $21, %eax             /* SYS_SIGACTION */
    movl $10, %ebx             /* SIGUSR1 */
    movl $action2, %ecx
    xorl %edx, %edx
    int $0x80

    testl %eax, %eax
    js action2_failed

    movl $10, %eax             /* SYS_GETPID */
    int $0x80
    movl %eax, %ebx

    movl $20, %eax             /* SYS_KILL */
    movl $10, %ecx             /* SIGUSR1 */
    int $0x80
after_kill:
    /* Signal entry replaces this frame; reaching here means no delivery. */
    movl $0x78, %ebx
    jmp exit

handler_segv:
    /* cdecl entry: [esp] restorer, [esp+4] signo, [esp+8] info,
       [esp+12] context. */
    cmpl $restorer, (%esp)
    jne restorer_bad

    cmpl $11, 4(%esp)
    jne signo_bad

    movl 8(%esp), %eax
    testl %eax, %eax
    jz info_bad
    cmpl $11, (%eax)           /* astia_siginfo_t.signo */
    jne info_bad
    cmpl $0xdeadbe00, 24(%eax)  /* astia_siginfo_t.addr */
    jne info_bad

    movl 12(%esp), %eax
    testl %eax, %eax
    jz context_bad
    cmpl $fault_insn, 28(%eax)  /* saved eip is the faulting instruction */
    jne context_bad

    /* Marker: the restored eax, then resume past the fault. */
    movl $0x42, (%eax)          /* saved eax */
    movl $after_segv, 28(%eax)  /* saved eip */
    ret

handler_usr1:
    cmpl $restorer, (%esp)
    jne restorer_bad

    cmpl $10, 4(%esp)
    jne signo2_bad

    movl 8(%esp), %eax
    testl %eax, %eax
    jz info2_bad
    cmpl $10, (%eax)
    jne info2_bad

    movl 12(%esp), %eax
    testl %eax, %eax
    jz context2_bad
    cmpl $after_kill, 28(%eax)  /* saved eip is the int 0x80 return address */
    jne context2_bad

    movl $0x43, (%eax)
    movl $after_usr1, 28(%eax)
    ret

after_usr1:
    cmpl $0x43, %eax
    jne marker2_bad

    /* Phase 3: a plain handler (no ASTIA_SA_SIGINFO).  The context slot is
       populated anyway, which is what lets the restorer sigreturn. */
    movl $handler_plain, action3
    movl $0, action3 + 4
    movl $0, action3 + 8
    movl $restorer, action3 + 12

    movl $21, %eax             /* SYS_SIGACTION */
    movl $12, %ebx             /* SIGUSR2 */
    movl $action3, %ecx
    xorl %edx, %edx
    int $0x80

    testl %eax, %eax
    js action3_failed

    movl $10, %eax             /* SYS_GETPID */
    int $0x80
    movl %eax, %ebx
    movl $20, %eax             /* SYS_KILL */
    movl $12, %ecx             /* SIGUSR2 */
    int $0x80
after_kill2:
    movl $0x81, %ebx
    jmp exit

handler_plain:
    /* i386 SysV function entry: esp % 16 == 12 (the call pushed the
       return address). */
    movl %esp, %eax
    andl $15, %eax
    cmpl $12, %eax
    jne plain_align_bad

    cmpl $12, 4(%esp)
    jne plain_signo_bad

    movl 12(%esp), %eax
    testl %eax, %eax
    jz plain_context_bad
    cmpl $after_kill2, 28(%eax) /* saved eip is the int 0x80 return address */
    jne plain_context_bad

    movl $0x44, (%eax)
    movl $phase4, 28(%eax)
    ret

restorer:
    /* The handler's ret left esp at the signo slot:
       [esp] signo, [esp+4] info, [esp+8] context. */
    movl 8(%esp), %ebx
    movl $29, %eax             /* SYS_SIGRETURN */
    int $0x80

    /* sigreturn only returns on error. */
    movl $0x75, %ebx
    jmp exit

phase4:
    /* Phase 4: the signal frame carries the x87 state.  st0 = 1.0 before
       the signal, the handler turns it into 2.0, and sigreturn must bring
       the interrupted 1.0 back. */
    fld1
    fnstsw fp_before
    movl $handler_fp, action4
    movl $0, action4 + 4
    movl $0, action4 + 8
    movl $restorer, action4 + 12

    movl $21, %eax             /* SYS_SIGACTION */
    movl $12, %ebx             /* SIGUSR2 */
    movl $action4, %ecx
    xorl %edx, %edx
    int $0x80

    testl %eax, %eax
    js action4_failed

    movl $10, %eax             /* SYS_GETPID */
    int $0x80
    movl %eax, %ebx
    movl $20, %eax             /* SYS_KILL */
    movl $12, %ecx
    int $0x80
    movl $0x82, %ebx           /* the handler resumes us instead */
    jmp exit

handler_fp:
    fld1
    fld1
    faddp                      /* st0 = 2.0 and a rotated TOP, live only */
    movl 12(%esp), %eax
    testl %eax, %eax
    jz fp_context_bad
    /* The context is user-writable: a reserved MXCSR bit must be masked by
       the kernel before FXRSTOR, not trusted. */
    movl $0xFFFFFFFF, 60(%eax)
    movl $after_fp_resume, 28(%eax)
    ret

after_fp_resume:
    fnstsw fp_after
    fstpt fp_result

    cmpl $0x00000000, fp_result
    jne fp_bad
    cmpl $0x80000000, fp_result + 4
    jne fp_bad
    cmpw $0x3fff, fp_result + 8
    jne fp_bad
    movw fp_before, %ax
    cmpw %ax, fp_after         /* TOP and condition codes restored */
    jne fp_bad

    /* Phase 5: a forked child inherits the FP state. */
    fld1
    movl $15, %eax             /* SYS_FORK */
    int $0x80
    testl %eax, %eax
    jne fork_parent
    fstpt fp_result            /* child */
    cmpl $0x00000000, fp_result
    jne child_bad
    cmpl $0x80000000, fp_result + 4
    jne child_bad
    cmpw $0x3fff, fp_result + 8
    jne child_bad
    movl $0x48, %ebx
    jmp exit
fork_parent:
    movl %eax, %ebx
    movl $13, %eax             /* SYS_WAITPID */
    movl $fp_status, %ecx
    xorl %edx, %edx
    int $0x80
    cmpl $0x4800, fp_status
    jne fork_bad
    movl $0x44, %ebx
    jmp exit

fp_bad:
    movl $0x47, %ebx
    jmp exit
child_bad:
    movl $0x49, %ebx
    jmp exit
fork_bad:
    movl $0x50, %ebx
    jmp exit
action4_failed:
    movl $0x83, %ebx
    jmp exit
fp_context_bad:
    movl $0x84, %ebx
    jmp exit

done:
    /* eax was restored from the handler-rewritten context. */
    movl %eax, %ebx
    movl $8, %eax              /* SYS_EXIT */
    int $0x80
1:  jmp 1b

restorer_bad:
    movl $0x76, %ebx
    jmp exit
signo_bad:
    movl $0x71, %ebx
    jmp exit
info_bad:
    movl $0x72, %ebx
    jmp exit
context_bad:
    movl $0x73, %ebx
    jmp exit
action_failed:
    movl $0x74, %ebx
    jmp exit
marker_bad:
    movl $0x77, %ebx
    jmp exit
action2_failed:
    movl $0x79, %ebx
    jmp exit
signo2_bad:
    movl $0x7a, %ebx
    jmp exit
info2_bad:
    movl $0x7b, %ebx
    jmp exit
context2_bad:
    movl $0x7c, %ebx
    jmp exit
action3_failed:
    movl $0x7d, %ebx
    jmp exit
plain_align_bad:
    movl $0x7e, %ebx
    jmp exit
plain_signo_bad:
    movl $0x7f, %ebx
    jmp exit
plain_context_bad:
    movl $0x80, %ebx
    jmp exit
marker2_bad:
    movl $0x81, %ebx
exit:
    movl $8, %eax              /* SYS_EXIT */
    int $0x80
1:  jmp 1b

    .data
    .balign 4
action:
    .long 0, 0, 0, 0
action2:
    .long 0, 0, 0, 0
action3:
    .long 0, 0, 0, 0
action4:
    .long 0, 0, 0, 0
fp_result:
    .long 0, 0, 0
fp_status:
    .long 0
fp_before:
    .word 0
fp_after:
    .word 0
