/* Actual AMD64 compiler dependencies, used directly by AMD64 compilation units. */
.text
.globl memcpy
.seh_proc memcpy
memcpy:
    pushq %rdi
    .seh_pushreg %rdi
    pushq %rsi
    .seh_pushreg %rsi
    .seh_endprologue
    movq %rcx, %rax
    movq %rcx, %rdi
    movq %rdx, %rsi
    movq %r8, %rcx
    rep movsb
    popq %rsi
    popq %rdi
    retq
.seh_endproc

.globl memset
.seh_proc memset
memset:
    pushq %rdi
    .seh_pushreg %rdi
    .seh_endprologue
    movq %rcx, %rdi
    movq %rcx, %r9
    movl %edx, %eax
    movq %r8, %rcx
    rep stosb
    movq %r9, %rax
    popq %rdi
    retq
.seh_endproc

.globl __chkstk
.seh_proc __chkstk
__chkstk:
    pushq %rcx
    pushq %rax
    .seh_stackalloc 16
    .seh_endprologue
    leaq 24(%rsp), %rcx
1:
    cmpq $4096, %rax
    jb 2f
    subq $4096, %rcx
    testb $0, (%rcx)
    subq $4096, %rax
    jmp 1b
2:
    subq %rax, %rcx
    testb $0, (%rcx)
    popq %rax
    popq %rcx
    retq
.seh_endproc

.globl __C_specific_handler
__C_specific_handler:
    jmp *__imp___C_specific_handler(%rip)

.data
.globl _fltused
_fltused:
    .long 0
