; @brief 生成保存 AMD64 HOST ABI 续行的入口，供原 GUEST 交回时恢复。
; @param entry 生成的入口符号。
; @param RCX 输出 AMD64 CONTEXT 指针，保存本次调用返回后的 PC、SP 和 ABI 所需寄存器。
; @return 捕获路径用 RAX 暂存 MXCSR。需要报告 NX 来源的入口从恢复现场的 RAX 取得标记。
CONTEXT_CAPTURE_X64 MACRO entry:REQ
PUBLIC entry
; @brief 捕获调用者的 AMD64 HOST ABI 续行。
; @param RCX 接收续行的系统 CONTEXT。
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
