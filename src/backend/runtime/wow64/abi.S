/* Cross-ABI calls have concrete targets; no arbitrary target or argument package. */
#include "abi.inc"
.text

.globl wow64_continue
wow64_continue:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    xorl %edx, %edx
    call *__imp_NtContinue(%rip)
    WOW64_LEAVE

.globl wow64_get_thread_context
wow64_get_thread_context:
    WOW64_ENTER
    WOW64_FRAME
    movslq 8(%rbp), %rcx
    movl 12(%rbp), %edx
    call *__imp_NtGetContextThread(%rip)
    WOW64_LEAVE

.globl wow64_set_thread_context
wow64_set_thread_context:
    WOW64_ENTER
    WOW64_FRAME
    movslq 8(%rbp), %rcx
    movl 12(%rbp), %edx
    call *__imp_NtSetContextThread(%rip)
    WOW64_LEAVE

.globl wow64_context_prepare
wow64_context_prepare:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    movq 16(%rbp), %r8
    movl 24(%rbp), %r9d
    call context_system_prepare
    WOW64_LEAVE

.globl wow64_common_bind
wow64_common_bind:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    call common_bind_ntdll
    WOW64_LEAVE

.globl wow64_trace_bind
wow64_trace_bind:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    call trace_bind_ntdll
    WOW64_LEAVE

.globl wow64_memory_bind
wow64_memory_bind:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    call memory_bind_ntdll
    WOW64_LEAVE

/* Native PEB loader list, borrowed only during initialization. No DLL is loaded. */
.globl wow64_ntdll_base
wow64_ntdll_base:
    WOW64_ENTER
    movq %gs:0x60, %rax
    movq 0x18(%rax), %rax
    leaq 0x20(%rax), %r8
    movq (%r8), %rdx
1:
    cmpq %r8, %rdx
    je 4f
    cmpw $18, 0x48(%rdx)
    jne 3f
    movq 0x50(%rdx), %rcx
    leaq ntdll_name(%rip), %r9
    xorl %r10d, %r10d
2:
    movzwl (%rcx,%r10,2), %eax
    orl $0x20, %eax
    cmpw (%r9,%r10,2), %ax
    jne 3f
    incq %r10
    cmpq $9, %r10
    jne 2b
    movq 0x20(%rdx), %rax
    WOW64_LEAVE
3:
    movq (%rdx), %rdx
    jmp 1b
4:
    xorl %eax, %eax
    WOW64_LEAVE
.section .rdata,"dr"
ntdll_name:
    .short 'n','t','d','l','l','.','d','l','l'

/* Sorted COFF subsections delimit the native RUNTIME_FUNCTION array in this image. */
.section .w64p$A,"dr"
.globl runtime_functions_begin
runtime_functions_begin:
.section .w64p$Z,"dr"
.globl runtime_functions_end
runtime_functions_end:

/* Only the explicit HOST capture calls this to fill native architectural fields. */
.text
.globl wow64_context_capture_native
wow64_context_capture_native:
    WOW64_ENTER
    movl 8(%rbp), %ecx
    movq %r12, 0xd8(%rcx)
    movq %r13, 0xe0(%rcx)
    movq %r14, 0xe8(%rcx)
    movq %r15, 0xf0(%rcx)
    fxsave64 0x100(%rcx)
    stmxcsr 0x34(%rcx)
    WOW64_LEAVE

.globl wow64_context_env_prepare
wow64_context_env_prepare:
    WOW64_ENTER
    WOW64_FRAME
    call context_env_prepare
    WOW64_LEAVE

.globl wow64_context_env_open
wow64_context_env_open:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    call context_env_open
    WOW64_LEAVE

.globl wow64_context_env_close
wow64_context_env_close:
    WOW64_ENTER
    WOW64_FRAME
    call context_env_close
    WOW64_LEAVE

.globl wow64_context_init
wow64_context_init:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    call context_init
    WOW64_LEAVE

.globl context_guest_export
context_guest_export:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    call native_context_guest_export
    WOW64_LEAVE

.globl context_guest_import
context_guest_import:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    call native_context_guest_import
    WOW64_LEAVE

.globl context_transfer
context_transfer:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movzbl 12(%rbp), %edx
    movl 16(%rbp), %r8d
    call native_context_transfer
    WOW64_LEAVE

.globl context_thread_suspend
context_thread_suspend:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    call native_context_thread_suspend
    WOW64_LEAVE

.globl context_thread_resume
context_thread_resume:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    call native_context_thread_resume
    WOW64_LEAVE

.text
.globl wow64_query_memory
wow64_query_memory:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    movl 16(%rbp), %edx
    call memory_query_system
    WOW64_LEAVE

.globl wow64_memory_read
wow64_memory_read:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    movl 16(%rbp), %edx
    movq 20(%rbp), %r8
    call memory_read_system
    WOW64_LEAVE

.globl wow64_memory_write
wow64_memory_write:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    movl 16(%rbp), %edx
    movq 20(%rbp), %r8
    call memory_write_system
    WOW64_LEAVE

.globl wow64_mem_access
wow64_mem_access:
    WOW64_ENTER
    WOW64_FRAME 48
    movl 8(%rbp), %ecx
    movq 12(%rbp), %rdx
    movl 20(%rbp), %r8d
    movl 24(%rbp), %r9d
    movq 28(%rbp), %rax
    movq %rax, 32(%rsp)
    movzbl 36(%rbp), %eax
    movq %rax, 40(%rsp)
    call runtime_mem_access
    WOW64_LEAVE

.globl wow64_allocate_memory
wow64_allocate_memory:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    movl 16(%rbp), %r8d
    movl 20(%rbp), %r9d
    call memory_allocate_system
    WOW64_LEAVE

.globl wow64_protect_memory
wow64_protect_memory:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    movl 16(%rbp), %r8d
    movl 20(%rbp), %r9d
    call memory_protect_system
    WOW64_LEAVE

.globl wow64_free_memory
wow64_free_memory:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    movl 16(%rbp), %r8d
    call memory_free_system
    WOW64_LEAVE

.globl wow64_flush_instruction_cache
wow64_flush_instruction_cache:
    WOW64_ENTER
    WOW64_FRAME
    movq 8(%rbp), %rcx
    movq 16(%rbp), %rdx
    call memory_flush_system
    WOW64_LEAVE

.globl wow64_atomic_cmpxchg
wow64_atomic_cmpxchg:
    WOW64_ENTER
    WOW64_FRAME 48
    movq 8(%rbp), %rcx
    movl 16(%rbp), %edx
    movl 20(%rbp), %r8d
    movl 24(%rbp), %r9d
    movl 28(%rbp), %eax
    movq %rax, 32(%rsp)
    call runtime_atomic_cmpxchg_direct
    WOW64_LEAVE

.globl runtime_cache_sync
.seh_proc runtime_cache_sync
runtime_cache_sync:
    WOW64_HOST_PROLOGUE
    movl %ecx, (%rsp)
    WOW64_HOST_CALL compat_runtime_cache_sync
.seh_endproc

.globl runtime_cache_invalidate_host
.seh_proc runtime_cache_invalidate_host
runtime_cache_invalidate_host:
    WOW64_HOST_PROLOGUE
    movq %rcx, (%rsp)
    movq %rdx, 8(%rsp)
    WOW64_HOST_CALL compat_runtime_cache_invalidate
.seh_endproc

.globl wow64_x86_platform_native
wow64_x86_platform_native:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    call runtime_x86_platform_native
    WOW64_LEAVE

/* Original run() owns this low GUEST stack for its whole initialization chain. */
.globl uc_win_run_target
.seh_proc uc_win_run_target
uc_win_run_target:
    WOW64_HOST_PROLOGUE
    movl %ecx, (%rsp)
    movq %rdx, 4(%rsp)
    movq %r8, 12(%rsp)
    WOW64_HOST_CALL compat_uc_win_run_target
.seh_endproc

.globl loader_image_initialize
.seh_proc loader_image_initialize
loader_image_initialize:
    WOW64_HOST_PROLOGUE
    movl %ecx, (%rsp)
    WOW64_HOST_CALL compat_loader_image_initialize
.seh_endproc

.globl loader_dll_start
.seh_proc loader_dll_start
loader_dll_start:
    WOW64_HOST_PROLOGUE
    movl %ecx, (%rsp)
    movq %rdx, 4(%rsp)
    movzbl %r8b, %eax
    movl %eax, 12(%rsp)
    WOW64_HOST_CALL compat_loader_dll_start, 1
.seh_endproc

.globl wow64_segment_write
wow64_segment_write:
    WOW64_ENTER
    WOW64_FRAME 48
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    movl 16(%rbp), %r8d
    movq 20(%rbp), %r9
    movl 28(%rbp), %eax
    movq %rax, 32(%rsp)
    call uc_win_x86_segment_write
    WOW64_LEAVE

.globl wow64_context_veh_register
wow64_context_veh_register:
    WOW64_ENTER
    WOW64_FRAME
    call context_veh_register
    movzbl %al, %eax
    WOW64_LEAVE

.globl context_guest_save
context_guest_save:
    WOW64_ENTER
    WOW64_FRAME
    movl 8(%rbp), %ecx
    movl 12(%rbp), %edx
    movq 16(%rbp), %r8
    call native_context_guest_save
    WOW64_LEAVE

.globl context_first_landing
context_first_landing:
    WOW64_ENTER
    WOW64_FRAME
    call native_context_first_landing
    WOW64_LEAVE
