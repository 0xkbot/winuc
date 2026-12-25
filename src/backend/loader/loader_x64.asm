.code
PUBLIC loader_invoke
loader_invoke PROC FRAME
    push rbp
    .pushreg rbp
    push rbx
    .pushreg rbx
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    push r12
    .pushreg r12
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    mov rbx, rcx
    mov rsi, rdx
    mov rdi, r8
    mov [rbp+30h], r9
    lea r10, [r8*8+15]
    and r10, -16
    cmp r10, 20h
    jae allocate
    mov r10d, 20h
allocate:
    sub rsp, 8
    mov QWORD PTR [rsp], 0
    sub r10, 8
    jnz allocate
    xor r12d, r12d
copy_arguments:
    cmp r12, rdi
    jae call_target
    mov rax, [rsi+r12*8]
    mov [rsp+r12*8], rax
    inc r12
    jmp copy_arguments
call_target:
    mov rcx, [rsp]
    mov rdx, [rsp+8]
    mov r8, [rsp+10h]
    mov r9, [rsp+18h]
    call rbx
invoke_return:
    pushfq
    push rcx
    mov rcx, [rbp+30h]
    test rcx, rcx
    jz restore_frame
    mov DWORD PTR [rcx+30h], 10000fh
    mov WORD PTR [rcx+38h], cs
    mov WORD PTR [rcx+3ah], ds
    mov WORD PTR [rcx+3ch], es
    mov WORD PTR [rcx+3eh], fs
    mov WORD PTR [rcx+40h], gs
    mov WORD PTR [rcx+42h], ss
    mov [rcx+78h], rax
    mov [rcx+88h], rdx
    mov [rcx+90h], rbx
    mov [rcx+0a0h], rbp
    mov [rcx+0a8h], rsi
    mov [rcx+0b0h], rdi
    mov [rcx+0b8h], r8
    mov [rcx+0c0h], r9
    mov [rcx+0c8h], r10
    mov [rcx+0d0h], r11
    mov [rcx+0d8h], r12
    mov [rcx+0e0h], r13
    mov [rcx+0e8h], r14
    mov [rcx+0f0h], r15
    mov rax, [rsp]
    mov [rcx+80h], rax
    mov eax, [rsp+8]
    mov [rcx+44h], eax
    lea rax, [rsp+10h]
    mov [rcx+98h], rax
    ; LEA RAX,[RIP+disp32] uses the same encoding in MASM and llvm-ml.
    DB 48h, 8dh, 05h
    DD invoke_return - invoke_return_address
invoke_return_address:
    mov [rcx+0f8h], rax
    mov rcx, [rbp+50h]
    fxsave64 [rcx]
    mov eax, [rbp+58h]
    test eax, eax
    jz capture_done
    xor edx, edx
    xsave64 [rcx]
capture_done:
    mov rcx, [rbp+30h]
    mov rax, [rcx+78h]
restore_frame:
    lea rsp, [rbp]
    pop r12
    pop rdi
    pop rsi
    pop rbx
    pop rbp
    ret
loader_invoke ENDP
END
