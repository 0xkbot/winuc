/* Fixed-prototype functions entered from the PE32 low-address call stack.
 * EBP/EBX/ESI/EDI are ordinary x86 nonvolatile registers in this call frame. */
.macro WOW64_ENTER
    .code32
    pushl %ebp
    movl %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    pushl $0x33
    call 991f
991:
    addl $(992f-991b), (%esp)
    lret
992:
    .code64
    movl %esp, %esp
    movl %ebp, %ebp
.endm

.macro WOW64_FRAME bytes=32
    andq $-16, %rsp
    subq $\bytes, %rsp
.endm

/* RAX is returned as EDX:EAX to the x86 caller. */
.macro WOW64_LEAVE
    movq %rax, %rdx
    shrq $32, %rdx
    leaq -12(%rbp), %rsp
    pushq $0x23
    leaq 993f(%rip), %rcx
    pushq %rcx
    lretq
    .code32
993:
    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    retl
    .code64
.endm

/* Only the documented low-stack HOST memory helpers call these two reverse edges. */
.macro WOW64_HOST_PROLOGUE
    pushq %rbp
    .seh_pushreg %rbp
    pushq %rbx
    .seh_pushreg %rbx
    pushq %rsi
    .seh_pushreg %rsi
    pushq %rdi
    .seh_pushreg %rdi
    pushq %r12
    .seh_pushreg %r12
    pushq %r13
    .seh_pushreg %r13
    pushq %r14
    .seh_pushreg %r14
    pushq %r15
    .seh_pushreg %r15
    subq $216, %rsp
    .seh_stackalloc 216
    .irp n,6,7,8,9,10,11,12,13,14,15
        movaps %xmm\n, (48+16*(\n-6))(%rsp)
        .seh_savexmm %xmm\n, (48+16*(\n-6))
    .endr
    .seh_endprologue
.endm

.macro WOW64_HOST_CALL target, bool_result=0
    pushq $0x23
    leaq 994f(%rip), %rax
    pushq %rax
    lretq
    .code32
994:
    call \target
    pushl $0x33
    call 995f
995:
    addl $(996f-995b), (%esp)
    lret
    .code64
996:
    movl %esp, %esp
    .if \bool_result
        movzbl %al, %eax
    .endif
    .irp n,6,7,8,9,10,11,12,13,14,15
        movaps (48+16*(\n-6))(%rsp), %xmm\n
    .endr
    addq $216, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rdi
    popq %rsi
    popq %rbx
    popq %rbp
    retq
.endm
