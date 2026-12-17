; Built as AMD64 code and carried by the PE32 backend with its native function table.
.code
public context_native_trap_resume
extern context_native_landing_c:proc
extern context_native_first_landing_c:proc
context_native_first_landing proc frame
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    cld
    and rsp, -16
    sub rsp, 20h
    call context_native_first_landing_c
    int 3
context_native_first_landing endp
extern context_native_wow64_read:proc
; Capture the entering domain's actual Windows fields before a C prolog.
context_native_wow64_initialize_entry proc
    mov [rdx], r12
    mov [rdx+8], r13
    mov [rdx+10h], r14
    mov [rdx+18h], r15
    jmp context_native_wow64_read
context_native_wow64_initialize_entry endp
extern context_native_execute_c:proc
extern context_native_chkstk:qword
extern context_native_c_specific_handler:qword
__C_specific_handler proc
    jmp qword ptr [context_native_c_specific_handler]
__C_specific_handler endp
__chkstk proc
    jmp qword ptr [context_native_chkstk]
__chkstk endp
; Capture the Windows conversion registers before any C prolog repurposes them.
context_native_execute proc
    mov [rcx+8], r12
    mov [rcx+10h], r13
    mov [rcx+18h], r14
    mov [rcx+20h], r15
    jmp context_native_execute_c
context_native_execute endp
context_native_landing proc frame
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    cld
    and rsp, -16
    sub rsp, 20h
    call context_native_landing_c
    int 3
context_native_landing endp
context_native_capture_host proc frame
    sub rsp, 28h
    .allocstack 28h
    .endprolog
    mov [rsp+20h], rcx
    call rdx
    mov rcx, [rsp+20h]
    mov rax, [rsp+28h]
    mov [rcx+0F8h], rax
    lea rax, [rsp+30h]
    mov [rcx+98h], rax
    xor eax, eax
    add rsp, 28h
    ret
context_native_capture_host endp
; Same handler machine frame as the native x64 backend (K=30h).

context_native_syscall_handler_return proc frame
    .pushframe
    .allocstack 30h
    .endprolog
    mov rcx, [rsp+30h]
    mov r11, [rsp+40h]
    lea rsp, [rsp+30h]
    iretq
context_native_syscall_handler_return endp

context_native_trap_raise proc frame
    push rbp
    .pushreg rbp
    sub rsp, 40h
    .allocstack 40h
    .endprolog
    mov [rsp+20h], rcx
    mov [rsp+28h], rdx
    mov [rsp+30h], r8
    mov rcx, r8
    call r9
    mov rdx, [rsp+30h]
    lea rax, context_native_trap_resume
    mov [rdx+0F8h], rax
    lea rax, [rsp+48h]
    mov [rdx+98h], rax
    mov rax, [rsp+40h]
    mov [rdx+0A0h], rax
    mov rcx, [rsp+28h]
    mov r8d, 1
    call qword ptr [rsp+20h]
    add rsp, 40h
    pop rbp
    jmp context_native_trap_resume
context_native_trap_raise endp
; Both the submitted PC and Windows' PC-1 are leaf returns with the captured
; entry SP. They must not inherit trap_raise's allocation unwind recipe.
context_native_trap_leaf proc
    ret
context_native_trap_resume::
    ret
context_native_trap_leaf endp

context_native_close_frame proc frame
    .pushframe
    .allocstack 20h
    .endprolog
    ud2
context_native_close_frame endp

end
