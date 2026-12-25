EXTERN context_host_offset:DWORD
EXTERN context_record_offset:DWORD
EXTERN common_thread_tls:PROC
EXTERN context_switch:PROC
EXTERN context_first_landing:PROC
INCLUDE context_capture_x64.inc
INCLUDE context_access_x64.inc

.code
CONTEXT_CAPTURE_X64 context_host_capture

PUBLIC context_landing
context_landing PROC
    and rsp, -16
    sub rsp, 20h
    call common_thread_tls
    test rax, rax
    jz first_landing
    mov r11d, [context_host_offset]
    mov r8, [rax+r11]
    cmp DWORD PTR [r8+30h], 0
    je first_landing
    mov r11d, [context_record_offset]
    lea rcx, [rax+r11]
    xor edx, edx
    call context_switch
first_landing:
    call context_first_landing
context_landing ENDP

EXTERN runtime_exception_raise:PROC
PUBLIC runtime_exception_entry
runtime_exception_entry PROC FRAME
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
runtime_exception_entry ENDP

context_access_complete PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    call common_thread_tls
    mov ecx, [context_record_offset]
    add rcx, rax
    xor edx, edx
    call context_switch
    nop
context_access_complete ENDP

GUEST_SCALAR_READ context_guest_read_1, al, context_access_complete
GUEST_SCALAR_READ context_guest_read_2, ax, context_access_complete
GUEST_SCALAR_READ context_guest_read_4, eax, context_access_complete
GUEST_SCALAR_READ context_guest_read_8, rax, context_access_complete
GUEST_SCALAR_WRITE context_guest_write_1, al, context_access_complete
GUEST_SCALAR_WRITE context_guest_write_2, ax, context_access_complete
GUEST_SCALAR_WRITE context_guest_write_4, eax, context_access_complete
GUEST_SCALAR_WRITE context_guest_write_8, rax, context_access_complete

EXTERN runtime_atomic_guest:PROC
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
