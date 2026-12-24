; AMD64 HOST ABI continuation in an AMD64 SDK CONTEXT.
CONTEXT_CAPTURE_X64 MACRO entry:REQ
PUBLIC entry
entry PROC
    mov DWORD PTR [rcx+30h], 10000bh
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
    mov WORD PTR [rcx+38h], cs
    mov WORD PTR [rcx+42h], ss
    pushfq
    pop rax
    and eax, 0fffffeffh
    mov [rcx+44h], eax
    fxsave64 [rcx+100h]
    mov eax, [rcx+118h]
    mov [rcx+34h], eax
    ret
entry ENDP
ENDM
