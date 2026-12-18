.text
.global astia_load_gdt
.type astia_load_gdt, @function
astia_load_gdt:
    /* 32-bit cdecl: (GDTR pointer, TSS selector). */
    movl 4(%esp), %eax
    lgdt (%eax)

    /* Reload CS with a far jump, then the data segments. */
    ljmp $0x08, $1f
1:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    /* Load the task register with the TSS selector.  A zero selector
       means the TSS is already busy (ltr twice faults). */
    movl 8(%esp), %eax
    testl %eax, %eax
    jz 2f
    ltr %ax
2:
    ret
.size astia_load_gdt, .-astia_load_gdt
