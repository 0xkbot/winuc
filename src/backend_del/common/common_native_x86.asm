; Integer/pointer ABI calls on the current source environment native stack.
; Input: target@0, arguments@8, count@12, cs64@16.
; Returning calls own their actual C32 continuation and conversion registers.
; R14 supplies the current available native SP; neither entry replaces any TEB.
.686
.xmm
.model flat, c
NATIVE_ARGUMENTS macro
    local native_registers, native_load, native_invoke
    db 045h, 08bh, 05ah, 008h ; mov    r11d,DWORD PTR [r10+0x8]
    db 041h, 08bh, 04ah, 00ch ; mov    ecx,DWORD PTR [r10+0xc]
    db 048h, 083h, 0ech, 020h ; sub    rsp,0x20
    db 083h, 0f9h, 004h ; cmp    ecx,0x4
    jbe native_registers
    db 083h, 0e9h, 004h ; sub    ecx,0x4
    db 048h, 08dh, 004h, 0cdh, 000h, 000h, 000h, 000h ; lea    rax,[rcx*8+0x0]
    db 048h, 029h, 0c4h ; sub    rsp,rax
    db 048h, 083h, 0e4h, 0f0h ; and    rsp,0xfffffffffffffff0
    db 041h, 08dh, 073h, 020h ; lea    esi,[r11+0x20]
    db 048h, 08dh, 07ch, 024h, 020h ; lea    rdi,[rsp+0x20]
    db 0fch ; cld
    db 0f3h, 048h, 0a5h ; rep movs QWORD PTR es:[rdi],QWORD PTR ds:[rsi]
    jmp native_load
native_registers:
    db 048h, 083h, 0e4h, 0f0h ; and    rsp,0xfffffffffffffff0
native_load:
    db 041h, 083h, 07ah, 00ch, 000h ; cmp    DWORD PTR [r10+0xc],0x0
    je native_invoke
    db 049h, 08bh, 00bh ; mov    rcx,QWORD PTR [r11]
    db 041h, 083h, 07ah, 00ch, 001h ; cmp    DWORD PTR [r10+0xc],0x1
    je native_invoke
    db 049h, 08bh, 053h, 008h ; mov    rdx,QWORD PTR [r11+0x8]
    db 041h, 083h, 07ah, 00ch, 002h ; cmp    DWORD PTR [r10+0xc],0x2
    je native_invoke
    db 04dh, 08bh, 043h, 010h ; mov    r8,QWORD PTR [r11+0x10]
    db 041h, 083h, 07ah, 00ch, 003h ; cmp    DWORD PTR [r10+0xc],0x3
    je native_invoke
    db 04dh, 08bh, 04bh, 018h ; mov    r9,QWORD PTR [r11+0x18]
native_invoke:
    db 049h, 08bh, 002h ; mov    rax,QWORD PTR [r10]
    db 0ffh, 0d0h ; call   rax
endm
.code
common_native_call64_asm proc
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi
    ; RETFQ consumes the paired 64-bit return PC and source code selector.
    sub esp, 16
    mov dword ptr [esp], offset native_call_return32
    mov dword ptr [esp+4], 0
    xor eax, eax
    mov ax, cs
    mov [esp+8], eax
    mov dword ptr [esp+12], 0
    mov ecx, [ebp+8]
    movzx eax, word ptr [ecx+16]
    push eax
    push offset native_call_entry64
    retf
native_call_entry64:
    db 089h, 0edh ; mov    ebp,ebp
    db 089h, 0e4h ; mov    esp,esp
    db 041h, 050h ; push   r8
    db 041h, 051h ; push   r9
    db 041h, 052h ; push   r10
    db 041h, 053h ; push   r11
    db 041h, 054h ; push   r12
    db 041h, 055h ; push   r13
    db 041h, 056h ; push   r14
    db 041h, 057h ; push   r15
    db 048h, 089h, 0e3h ; mov    rbx,rsp
    db 04ch, 089h, 0f4h ; mov    rsp,r14
    db 044h, 08bh, 055h, 008h ; mov    r10d,DWORD PTR [rbp+0x8]
    NATIVE_ARGUMENTS
    db 048h, 089h, 0c2h ; mov    rdx,rax
    db 048h, 0c1h, 0eah, 020h ; shr    rdx,0x20
    db 048h, 089h, 0dch ; mov    rsp,rbx
    db 041h, 05fh ; pop    r15
    db 041h, 05eh ; pop    r14
    db 041h, 05dh ; pop    r13
    db 041h, 05ch ; pop    r12
    db 041h, 05bh ; pop    r11
    db 041h, 05ah ; pop    r10
    db 041h, 059h ; pop    r9
    db 041h, 058h ; pop    r8
    db 048h, 0cbh ; retfq
native_call_return32:
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret
common_native_call64_asm endp

common_native_jump64_asm proc
    mov ecx, [esp+4]
    movzx eax, word ptr [ecx+16]
    push eax
    push offset native_jump_entry64
    retf
native_jump_entry64:
    ; Source CPU was captured by the real producer; no abandoned ABI snapshot.
    db 041h, 089h, 0cah ; mov r10d,ecx
    db 04ch, 089h, 0f4h ; mov rsp,r14
    NATIVE_ARGUMENTS
    int 3
common_native_jump64_asm endp
end
