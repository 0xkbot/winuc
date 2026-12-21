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
    lea rsp, [rbp]
    pop r12
    pop rdi
    pop rsi
    pop rbx
    pop rbp
    ret
loader_invoke ENDP
END
