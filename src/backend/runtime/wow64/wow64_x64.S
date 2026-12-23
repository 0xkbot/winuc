    .def @feat.00; .scl 3; .type 0; .endef
    .set @feat.00, 0
    .text
/* A 4-byte source slot contains a pointer or a scalar no wider than DWORD.
 * A 64-bit address or count occupies two adjacent source slots. */
    .macro from_x86 offset, width, reg64, reg32
    .if \width == 8
        movq \offset(%r10), \reg64
    .else
        movl \offset(%r10), \reg32
    .endif
    .endm

    .macro enter64 name, a=0, b=0, c=0, d=0, e=0
    .globl wow64_landing_\name
    .seh_proc wow64_landing_\name
wow64_landing_\name:
    movl %ecx, %esp
    movq %rsp, %r10
    pushq %rbp
    .seh_pushreg %rbp
    movq %rsp, %rbp
    .seh_setframe %rbp, 0
    .seh_endprologue
    andq $-16, %rsp
    .if \e
        subq $48, %rsp
        from_x86 (4+\a+\b+\c+\d), \e, %rax, %eax
        movq %rax, 32(%rsp)
    .else
        subq $32, %rsp
    .endif
    .if \a
        from_x86 4, \a, %rcx, %ecx
    .endif
    .if \b
        from_x86 (4+\a), \b, %rdx, %edx
    .endif
    .if \c
        from_x86 (4+\a+\b), \c, %r8, %r8d
    .endif
    .if \d
        from_x86 (4+\a+\b+\c), \d, %r9, %r9d
    .endif
    callq wow64_native_\name
    movq %rax, %rdx
    shrq $32, %rdx
    movq %rbp, %rsp
    popq %rbp
    pushq $0x23
    leaq wow64_return_x86(%rip), %r11
    pushq %r11
    lretq
    .seh_endproc
    .endm

    enter64 ntdll_init
    enter64 query_memory, 8, 4
    enter64 allocate_memory, 4, 4, 4, 4
    enter64 protect_memory, 4, 4, 4, 4
    enter64 free_memory, 4, 4, 4
    enter64 flush_instruction_cache, 8, 8
    enter64 memory_read, 8, 4, 8
    enter64 memory_write, 8, 4, 8
    enter64 memory_copy, 8, 4, 8, 4, 4
    enter64 atomic_cmpxchg, 8, 4, 4, 4, 4
    enter64 context_initialize, 4, 8, 4
    enter64 context_run, 4, 4, 4
    enter64 context_run_x86, 4, 4, 4, 4
    enter64 context_cpu, 8
    enter64 context_raise, 4, 4, 4, 4, 4
    enter64 context_teb_read, 4, 4, 4, 4
    enter64 context_teb_write, 4, 4, 4, 4, 8
    enter64 context_close, 8
    enter64 api_initialize
    enter64 api_capture, 4, 4
    enter64 api_format, 4, 8, 4, 8
    enter64 region_init
    enter64 region_add, 8, 8, 4
    enter64 region_allocate, 8, 8, 4, 4
    enter64 region_protect, 8, 8, 4
    enter64 region_track, 8, 8, 4
    enter64 region_remove, 8, 8
    enter64 region_lookup, 8, 4
    enter64 region_access_segment, 8, 8, 4, 4
    enter64 region_snapshot, 4, 4

    .macro to_x86 offset, width, reg64, reg32
    .if \width == 8
        movq \reg64, \offset(%rsp)
    .else
        movl \reg32, \offset(%rsp)
    .endif
    .endm

/* Preserve the AMD64 nonvolatile state that can be used by x86. The 24
 * argument bytes are followed by the aligned XMM saves in this frame. */
    .macro enter32 name, a, b=0, c=0, d=0, result=0
    .globl wow64_x86_\name
    .seh_proc wow64_x86_\name
wow64_x86_\name:
    pushq %rbx
    .seh_pushreg %rbx
    pushq %rbp
    .seh_pushreg %rbp
    pushq %rsi
    .seh_pushreg %rsi
    pushq %rdi
    .seh_pushreg %rdi
    subq $72, %rsp
    .seh_stackalloc 72
    movaps %xmm6, 32(%rsp)
    .seh_savexmm %xmm6, 32
    movaps %xmm7, 48(%rsp)
    .seh_savexmm %xmm7, 48
    .seh_endprologue
    to_x86 0, \a, %rcx, %ecx
    .if \b
        to_x86 \a, \b, %rdx, %edx
    .endif
    .if \c
        to_x86 (\a+\b), \c, %r8, %r8d
    .endif
    .if \d
        to_x86 (\a+\b+\c), \d, %r9, %r9d
    .endif
    pushq $0x23
    leaq wow64_landing_\name(%rip), %r11
    pushq %r11
    lretq
    .globl wow64_return_\name
wow64_return_\name:
    movl %esp, %esp
    .if \result == 8
        movl %edx, %edx
        shlq $32, %rdx
        movl %eax, %eax
        orq %rdx, %rax
    .elseif \result == 4
        movl %eax, %eax
    .endif
    movaps 32(%rsp), %xmm6
    movaps 48(%rsp), %xmm7
    addq $72, %rsp
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    retq
    .seh_endproc
    .endm

    enter32 alloc, 8, result=4
    enter32 continue, 4, result=4
    enter32 free, 4
    enter32 failure, 4, 4
    enter32 low_add, 8, 8, 4
    enter32 low_allocate, 8, 8, 4, 4
    enter32 low_protect, 8, 8, 4
    enter32 low_track, 8, 8, 4
    enter32 low_remove, 8, 8
    enter32 low_access_segment, 8, 8, 4, 4, result=8
    enter32 low_snapshot, 4, 8, 4, result=4

    .globl __C_specific_handler
__C_specific_handler:
    jmpq *wow64_c_specific_handler(%rip)

/* Native HOST ABI continuation in an AMD64 SDK CONTEXT. */
    .globl wow64_context_capture
wow64_context_capture:
    movl $0x10000b, 0x30(%rcx)
    movq %rbx, 0x90(%rcx)
    leaq 8(%rsp), %rax
    movq %rax, 0x98(%rcx)
    movq %rbp, 0xa0(%rcx)
    movq %rsi, 0xa8(%rcx)
    movq %rdi, 0xb0(%rcx)
    movq %r12, 0xd8(%rcx)
    movq %r13, 0xe0(%rcx)
    movq %r14, 0xe8(%rcx)
    movq %r15, 0xf0(%rcx)
    movq (%rsp), %rax
    movq %rax, 0xf8(%rcx)
    movw %cs, 0x38(%rcx)
    movw %ss, 0x42(%rcx)
    pushfq
    popq %rax
    andl $~0x100, %eax
    movl %eax, 0x44(%rcx)
    fxsave64 0x100(%rcx)
    movl 0x118(%rcx), %eax
    movl %eax, 0x34(%rcx)
    retq

    .globl wow64_context_landing
wow64_context_landing:
    andq $-16, %rsp
    subq $32, %rsp
    callq wow64_native_context_landing

/* The GUEST frame receives the original fault PC as its return location. */
    .globl wow64_exception_entry
    .seh_proc wow64_exception_entry
wow64_exception_entry:
    movq %rdx, (%rsp)
    pushq %rbp
    .seh_pushreg %rbp
    movq %rsp, %rbp
    .seh_setframe %rbp, 0
    .seh_endprologue
    andq $-16, %rsp
    subq $32, %rsp
    callq wow64_exception_raise
    .seh_endproc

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
    movq %r8, %rcx
    movl %edx, %eax
    rep stosb
    movq %rdi, %rax
    subq %r8, %rax
    popq %rdi
    retq
    .seh_endproc
