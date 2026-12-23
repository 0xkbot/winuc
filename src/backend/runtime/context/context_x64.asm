IFDEF WINUC_WOW64_NATIVE
EXTERN runtime_tls_context_offset:DWORD
EXTERN runtime_tls_record_offset:DWORD
ELSE
EXTERN context_env_offset:DWORD
EXTERN context_record_offset:DWORD
ENDIF
EXTERN context_host_offset:DWORD
EXTERN common_thread_tls:PROC
EXTERN context_transfer:PROC
EXTERN context_first_landing:PROC

.code
PUBLIC context_host_capture
context_host_capture PROC
IFDEF WINUC_WOW64_NATIVE
    mov DWORD PTR [rcx+30h], 10000fh
    mov ax, ds
    mov [rcx+3ah], ax
    mov ax, es
    mov [rcx+3ch], ax
    mov ax, fs
    mov [rcx+3eh], ax
    mov ax, gs
    mov [rcx+40h], ax
ELSE
    mov DWORD PTR [rcx+30h], 10000bh
ENDIF
    mov [rcx+90h], rbx
    lea rax, [rsp+8]
    mov [rcx+98h], rax
    mov [rcx+0a0h], rbp
    mov [rcx+0a8h], rsi
    mov [rcx+0b0h], rdi
    mov [rcx+0d8h], r12
    mov [rcx+0e0h], r13
    mov [rcx+0e8h], r14
    mov [rcx+0f0h], r15
    mov rax, [rsp]
    mov [rcx+0f8h], rax
    mov ax, cs
    mov [rcx+38h], ax
    mov ax, ss
    mov [rcx+42h], ax
    pushfq
    pop rax
    and eax, 0fffffeffh
    mov [rcx+44h], eax
    fxsave64 [rcx+100h]
    mov eax, [rcx+118h]
    mov [rcx+34h], eax
    ret
context_host_capture ENDP

PUBLIC context_landing
context_landing PROC
    and rsp, -16
    sub rsp, 20h
    call common_thread_tls
    test rax, rax
    jz first_landing
IFDEF WINUC_WOW64_NATIVE
    mov r11d, [runtime_tls_context_offset]
    mov r8d, [rax+r11]
ELSE
    mov r11d, [context_env_offset]
    mov r8, [rax+r11]
ENDIF
    mov r11d, [context_host_offset]
    mov r8, [r8+r11]
    cmp DWORD PTR [r8+30h], 0
    je first_landing
IFDEF WINUC_WOW64_NATIVE
    mov r11d, [runtime_tls_record_offset]
    mov ecx, [rax+r11]
ELSE
    mov r11d, [context_record_offset]
    mov rcx, [rax+r11]
ENDIF
    xor edx, edx
    call context_transfer
first_landing:
    call context_first_landing
context_landing ENDP

EXTERN runtime_exception_raise:PROC
PUBLIC context_exception_call
context_exception_call PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    mov rax, rcx
    mov rcx, [rax]
    mov rdx, [rax+8]
    mov r8, [rax+10h]
    call runtime_exception_raise
context_exception_call ENDP

EXTERN runtime_access_guest:PROC
EXTERN runtime_atomic_guest:PROC

PUBLIC context_access_call
context_access_call PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 30h
    mov rax, rcx
    mov rcx, [rax]
    mov rdx, [rax+8]
    mov r8, [rax+10h]
    mov r9, [rax+18h]
    mov r10, [rax+20h]
    mov [rsp+20h], r10
    call runtime_access_guest
context_access_call ENDP

PUBLIC context_atomic_call
context_atomic_call PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 30h
    mov rax, rcx
    mov rcx, [rax]
    mov rdx, [rax+8]
    mov r8, [rax+10h]
    mov r9, [rax+18h]
    mov r10, [rax+20h]
    mov [rsp+20h], r10
    call runtime_atomic_guest
context_atomic_call ENDP

PUBLIC context_atomic_cas_1, context_atomic_cas_2, context_atomic_cas_4, context_atomic_cas_8, context_atomic_cas_16
context_atomic_cas_1 PROC
    mov al, [rdx]
    mov dl, [r8]
    lock cmpxchg BYTE PTR [rcx], dl
    movzx eax, al
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_1 ENDP
context_atomic_cas_2 PROC
    mov ax, [rdx]
    mov dx, [r8]
    lock cmpxchg WORD PTR [rcx], dx
    movzx eax, ax
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_2 ENDP
context_atomic_cas_4 PROC
    mov eax, [rdx]
    mov edx, [r8]
    lock cmpxchg DWORD PTR [rcx], edx
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_4 ENDP
context_atomic_cas_8 PROC
    mov rax, [rdx]
    mov rdx, [r8]
    lock cmpxchg QWORD PTR [rcx], rdx
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_8 ENDP
context_atomic_cas_16 PROC FRAME
    push rbx
    .pushreg rbx
    .endprolog
    mov r10, rcx
    mov r11, r9
    mov rax, [rdx]
    mov rdx, [rdx+8]
    mov rbx, [r8]
    mov rcx, [r8+8]
    lock cmpxchg16b [r10]
    mov [r11], rax
    mov [r11+8], rdx
    pop rbx
    ret
context_atomic_cas_16 ENDP
END
