.text
.global astia_load_gdt
.type astia_load_gdt, @function
astia_load_gdt:
    /* 32-bit cdecl: the GDTR pointer is the first stack argument. */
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
    ret
.size astia_load_gdt, .-astia_load_gdt
