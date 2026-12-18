; Domain-local exception delivery. The switch boundary has already installed GUEST.
extern context_native_raise_returned:proc
.code
context_native_raise_thin proc frame
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    mov rax, [rcx+10h]
    mov r8d, [rcx+18h]
    mov rdx, [rcx+8]
    mov rcx, [rcx]
    call rax
    mov ecx, eax
    call context_native_raise_returned
    int 3
context_native_raise_thin endp
end
