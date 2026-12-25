EXTERN wow64_return_x86:BYTE
EXTERN wow64_return_context_run_amd64:BYTE
EXTERN wow64_return_exception_deliver_amd64:BYTE
EXTERN wow64_native_bridge_registers:PROC
EXTERN wow64_c_specific_handler:QWORD
EXTERN wow64_chkstk:QWORD
EXTERN wow64_exception_raise:PROC
EXTERN wow64_context_return_host:PROC

INCLUDE context_capture_x64.inc
INCLUDE context_access_x64.inc

.code

; A 4-byte source slot contains a pointer or a scalar no wider than DWORD.
; A 64-bit address or count occupies two adjacent source slots.
from_x86 MACRO arg_offset:REQ, arg_width:REQ, reg64:REQ, reg32:REQ
    IF arg_width EQ 8
        mov reg64, [r10+arg_offset]
    ELSE
        mov reg32, [r10+arg_offset]
    ENDIF
ENDM

amd64_landing MACRO entry_name:REQ, arg1:=<0>, arg2:=<0>, arg3:=<0>, arg4:=<0>, \
                    arg5:=<0>, arg6:=<0>, arg7:=<0>, work_arg:=<0>, \
                    return32:=<wow64_return_x86>, result_bytes:=<0>
    EXTERN wow64_native_&entry_name:PROC
    PUBLIC wow64_landing_&entry_name
wow64_landing_&entry_name PROC FRAME
    mov esp, ecx
    mov r10, rsp
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    IF work_arg
        sub rsp, 80
        mov [rsp+48], r13
        mov [rsp+56], r14
        mov [rsp+64], r15
    ELSEIF arg7
        sub rsp, 64
    ELSEIF arg5
        sub rsp, 48
    ELSE
        sub rsp, 32
    ENDIF
    IF arg5
        from_x86 (4+arg1+arg2+arg3+arg4), arg5, rax, eax
        mov [rsp+32], rax
    ENDIF
    IF arg6
        from_x86 (4+arg1+arg2+arg3+arg4+arg5), arg6, rax, eax
        mov [rsp+40], rax
    ENDIF
    IF arg7
        from_x86 (4+arg1+arg2+arg3+arg4+arg5+arg6), arg7, rax, eax
        mov [rsp+48], rax
    ENDIF
    IF arg1
        from_x86 4, arg1, rcx, ecx
    ENDIF
    IF arg2
        from_x86 (4+arg1), arg2, rdx, edx
    ENDIF
    IF arg3
        from_x86 (4+arg1+arg2), arg3, r8, r8d
    ENDIF
    IF arg4
        from_x86 (4+arg1+arg2+arg3), arg4, r9, r9d
    ENDIF
    IF work_arg EQ 4
        lea r9, [rsp+48]
    ELSEIF work_arg EQ 5
        lea rax, [rsp+48]
        mov [rsp+32], rax
    ELSEIF work_arg EQ 6
        lea rax, [rsp+48]
        mov [rsp+40], rax
    ENDIF
    call wow64_native_&entry_name
    IF result_bytes EQ 8
        mov rdx, rax
        shr rdx, 32
    ENDIF
    mov rsp, rbp
    pop rbp
    push 23h
    lea r11, [return32]
    push r11
    retfq
wow64_landing_&entry_name ENDP
ENDM

amd64_landing init, 4, 4, 4, 8, 4, 4
amd64_landing query_memory, 8, 4
amd64_landing query_memory_segment, 8, 4, 4, 4, 4
amd64_landing allocate_memory, 4, 4, 4, 4
amd64_landing protect_memory, 4, 4, 4, 4
amd64_landing free_memory, 4, 4, 4
amd64_landing flush_instruction_cache, 8, 8
amd64_landing memory_read, 8, 4, 8
amd64_landing memory_write, 8, 4, 8
amd64_landing memory_copy, 8, 4, 8, 4, 4
amd64_landing atomic_cmpxchg, 8, 4, 4, 4, 4
amd64_landing context_run_amd64, 4, 4, 4, , , , , 4, wow64_return_context_run_amd64
amd64_landing context_start_x86, 4, 4, 4, 4
amd64_landing context_prepare_x86_resume, 8, 4, 4
amd64_landing context_cpu, 8
amd64_landing exception_deliver_amd64, 4, 4, 4, 4, 4, , , 6, wow64_return_exception_deliver_amd64
amd64_landing context_suspend, 4, 4, 4, 4, 4, 4, 4
amd64_landing context_resume, 4, 8, 4
amd64_landing context_teb_read, 4, 4, 4, 4, , , , , , 8
amd64_landing context_teb_write, 4, 4, 4, 4, 8
amd64_landing context_close, 8
amd64_landing api_capture, 4, 8, 4, 8, 4, , , , , 8
amd64_landing api_format, 4, 8, 4, 8
amd64_landing api_syscall_write, 8, 8, 4
amd64_landing region_add, 8, 8, 4
amd64_landing region_allocate, 8, 8, 4, 4
amd64_landing region_protect, 8, 8, 4
amd64_landing region_track, 8, 8, 4, 4
amd64_landing region_remove, 8, 8
amd64_landing region_lookup, 8, 4
amd64_landing region_lookup_span, 8, 8, 4, 4
amd64_landing region_snapshot, 4, 4

to_x86 MACRO arg_offset:REQ, arg_width:REQ, reg64:REQ, reg32:REQ
    IF arg_width EQ 8
        mov [rsp+arg_offset], reg64
    ELSE
        mov [rsp+arg_offset], reg32
    ENDIF
ENDM

; The x86 owner uses an empty x87 stack. The actual frame preserves the
; AMD64 caller's floating state and the unwind-visible XMM6/XMM7.
; The first NX bridge takes its WoW64 work values in the first AMD64 argument.
amd64_to_x86 MACRO entry_name:REQ, arg1:REQ, arg2:=<0>, arg3:=<0>, arg4:=<0>, result_bytes:=<0>, first_work:=<0>
    LOCAL bridge_ready
    EXTERN wow64_landing_&entry_name:BYTE
    PUBLIC wow64_x86_&entry_name
wow64_x86_&entry_name PROC FRAME
    push rbx
    .pushreg rbx
    push rbp
    .pushreg rbp
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    push r13
    .pushreg r13
    push r14
    .pushreg r14
    push r15
    .pushreg r15
    sub rsp, 608
    .allocstack 608
    fxsave64 [rsp+96]
    .savexmm128 xmm6, 352
    .savexmm128 xmm7, 368
    .endprolog
    fninit
    IF first_work
        mov rax, rcx
    ELSE
        IF arg1
            mov [rsp+64], rcx
        ENDIF
        IF arg2
            mov [rsp+72], rdx
        ENDIF
        IF arg3
            mov [rsp+80], r8
        ENDIF
        IF arg4
            mov [rsp+88], r9
        ENDIF
        call wow64_native_bridge_registers
        test rax, rax
        jz bridge_ready
    ENDIF
    mov r13, [rax]
    mov r14, [rax+8]
    mov r15, [rax+16]
bridge_ready:
    IF first_work EQ 0
        IF arg1
            mov rcx, [rsp+64]
        ENDIF
        IF arg2
            mov rdx, [rsp+72]
        ENDIF
        IF arg3
            mov r8, [rsp+80]
        ENDIF
        IF arg4
            mov r9, [rsp+88]
        ENDIF
    ENDIF
    IF arg1
        to_x86 0, arg1, rcx, ecx
    ENDIF
    IF arg2
        to_x86 arg1, arg2, rdx, edx
    ENDIF
    IF arg3
        to_x86 (arg1+arg2), arg3, r8, r8d
    ENDIF
    IF arg4
        to_x86 (arg1+arg2+arg3), arg4, r9, r9d
    ENDIF
    push 23h
    lea r11, [wow64_landing_&entry_name]
    push r11
    retfq
    PUBLIC wow64_return_&entry_name
IFDEF WINUC_LLVM_ML
wow64_return_&entry_name:
ELSE
wow64_return_&entry_name::
ENDIF
    mov esp, esp
    IF result_bytes EQ 4
        mov eax, eax
    ENDIF
    fxrstor64 [rsp+96]
    add rsp, 608
    pop r15
    pop r14
    pop r13
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
wow64_x86_&entry_name ENDP
ENDM

amd64_to_x86 alloc, 8, , , , 4
amd64_to_x86 free, 4
amd64_to_x86 low_add, 8, 8, 4
amd64_to_x86 low_allocate, 8, 8, 4, 4
amd64_to_x86 low_protect, 8, 8, 4
amd64_to_x86 low_track, 8, 8, 4, 4
amd64_to_x86 low_remove, 8, 8
amd64_to_x86 low_snapshot, 4, 8, 4, , 4
amd64_to_x86 first_thread_open, 0, , , , 4, 1
amd64_to_x86 first_thread_entry, 0
amd64_to_x86 thread_suspend, 4
amd64_to_x86 thread_resume, 4
amd64_to_x86 thread_uc, 4, , , , 4
amd64_to_x86 thread_cpu_get, 4, 4, 4
amd64_to_x86 thread_cpu_set, 4, 4, 4
amd64_to_x86 memory_release, 8, 8
amd64_to_x86 cache_invalidate, 8, 8
amd64_to_x86 cache_flush, 0
amd64_to_x86 registry_find, 4, , , , 4
amd64_to_x86 registry_value, 4, 4, 4, , 4

PUBLIC __C_specific_handler
__C_specific_handler PROC
    jmp QWORD PTR [wow64_c_specific_handler]
__C_specific_handler ENDP

PUBLIC __chkstk
__chkstk PROC
    jmp QWORD PTR [wow64_chkstk]
__chkstk ENDP

; Native HOST ABI continuation in an AMD64 SDK CONTEXT.
CONTEXT_CAPTURE_X64 wow64_context_capture

; HOST already owns the restored environment. RDX holds the x86 continuation.
PUBLIC wow64_host_landing_x86
wow64_host_landing_x86 PROC
    push 23h
    push rdx
    retfq
wow64_host_landing_x86 ENDP

; The GUEST frame receives the original fault PC as its return location.
PUBLIC wow64_exception_entry
wow64_exception_entry PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 32
    call wow64_exception_raise
wow64_exception_entry ENDP

; The operation sees a normal AMD64 frame with the original instruction as its caller.
guest_memory_call MACRO name:REQ, operation:REQ, stack_argument:=<0>
    EXTERN operation:PROC
    PUBLIC name
name PROC FRAME
    mov [rsp], r11
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    IF stack_argument
        sub rsp, 30h
        mov [rsp+20h], r10
    ELSE
        sub rsp, 20h
    ENDIF
    call operation
    call wow64_context_return_host
name ENDP
ENDM

guest_memory_call wow64_guest_cmpxchg, wow64_native_atomic_cmpxchg, 1

wow64_guest_access_complete PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    call wow64_context_return_host
    nop
wow64_guest_access_complete ENDP

GUEST_SCALAR_READ wow64_guest_read_1, al, wow64_guest_access_complete
GUEST_SCALAR_READ wow64_guest_read_2, ax, wow64_guest_access_complete
GUEST_SCALAR_READ wow64_guest_read_4, eax, wow64_guest_access_complete
GUEST_SCALAR_READ wow64_guest_read_8, rax, wow64_guest_access_complete
GUEST_SCALAR_WRITE wow64_guest_write_1, al, wow64_guest_access_complete
GUEST_SCALAR_WRITE wow64_guest_write_2, ax, wow64_guest_access_complete
GUEST_SCALAR_WRITE wow64_guest_write_4, eax, wow64_guest_access_complete
GUEST_SCALAR_WRITE wow64_guest_write_8, rax, wow64_guest_access_complete

PUBLIC memcpy
memcpy PROC FRAME
    push rdi
    .pushreg rdi
    push rsi
    .pushreg rsi
    .endprolog
    mov rax, rcx
    mov rdi, rcx
    mov rsi, rdx
    mov rcx, r8
    rep movsb
    pop rsi
    pop rdi
    ret
memcpy ENDP

PUBLIC memset
memset PROC FRAME
    push rdi
    .pushreg rdi
    .endprolog
    mov rdi, rcx
    mov rcx, r8
    mov eax, edx
    rep stosb
    mov rax, rdi
    sub rax, r8
    pop rdi
    ret
memset ENDP

END
