; PE32后端自身的原生NT辅助调用。输入record: target@0, registers[4]@8, stack@40, stack_count@44, cs64@48, frame@52。
; 仅整数/指针NT辅助调用；同一真实调用帧保存WoW64扩展寄存器，EDX:EAX返回64位值。
.686
.xmm
.model flat, c
.code
assume fs:nothing
common_native_call64_asm proc
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi
    ; saved RSP@-40, TEB32@-32, far-return frame@-28.
    ; HOST64 stack fields live only in record.frame->native_stack.
    sub esp, 28
    mov dword ptr [esp+12], offset native_call_return32
    mov dword ptr [esp+16], 0
    xor eax, eax
    mov ax, cs
    mov [esp+20], eax
    mov dword ptr [esp+24], 0
    mov eax, fs:[18h]
    mov [ebp-32], eax
    mov ecx, [ebp+8]
    movzx eax, word ptr [ecx+48]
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
    db 048h, 089h, 065h, 0d8h ; mov    QWORD PTR [rbp-0x28],rsp
    db 044h, 08bh, 055h, 008h ; mov    r10d,DWORD PTR [rbp+0x8]
    db 045h, 08bh, 05ah, 034h ; mov    r11d,DWORD PTR [r10+0x34]
    db 065h, 048h, 08bh, 004h, 025h, 008h, 000h, 000h, 000h ; mov    rax,QWORD PTR gs:0x8
    db 049h, 089h, 003h ; mov    QWORD PTR [r11],rax
    db 065h, 048h, 08bh, 004h, 025h, 010h, 000h, 000h, 000h ; mov    rax,QWORD PTR gs:0x10
    db 049h, 089h, 043h, 008h ; mov    QWORD PTR [r11+0x8],rax
    db 065h, 048h, 08bh, 004h, 025h, 078h, 014h, 000h, 000h ; mov    rax,QWORD PTR gs:0x1478
    db 049h, 089h, 043h, 010h ; mov    QWORD PTR [r11+0x10],rax
    db 065h, 08bh, 004h, 025h, 048h, 017h, 000h, 000h ; mov    eax,DWORD PTR gs:0x1748
    db 041h, 089h, 043h, 018h ; mov    DWORD PTR [r11+0x18],eax
    db 044h, 08bh, 055h, 0e0h ; mov    r10d,DWORD PTR [rbp-0x20]
    db 041h, 08bh, 042h, 004h ; mov    eax,DWORD PTR [r10+0x4]
    db 065h, 048h, 089h, 004h, 025h, 008h, 000h, 000h, 000h ; mov    QWORD PTR gs:0x8,rax
    db 041h, 08bh, 042h, 008h ; mov    eax,DWORD PTR [r10+0x8]
    db 065h, 048h, 089h, 004h, 025h, 010h, 000h, 000h, 000h ; mov    QWORD PTR gs:0x10,rax
    db 041h, 08bh, 082h, 00ch, 00eh, 000h, 000h ; mov    eax,DWORD PTR [r10+0xe0c]
    db 065h, 048h, 089h, 004h, 025h, 078h, 014h, 000h, 000h ; mov    QWORD PTR gs:0x1478,rax
    db 041h, 08bh, 082h, 078h, 00fh, 000h, 000h ; mov    eax,DWORD PTR [r10+0xf78]
    db 065h, 089h, 004h, 025h, 048h, 017h, 000h, 000h ; mov    DWORD PTR gs:0x1748,eax
    db 044h, 08bh, 055h, 008h ; mov    r10d,DWORD PTR [rbp+0x8]
    db 041h, 08bh, 04ah, 02ch ; mov    ecx,DWORD PTR [r10+0x2c]
    db 048h, 08dh, 004h, 0cdh, 020h, 000h, 000h, 000h ; lea    rax,[rcx*8+0x20]
    db 048h, 029h, 0c4h ; sub    rsp,rax
    db 048h, 083h, 0e4h, 0f0h ; and    rsp,0xfffffffffffffff0
    db 041h, 08bh, 072h, 028h ; mov    esi,DWORD PTR [r10+0x28]
    db 048h, 08dh, 07ch, 024h, 020h ; lea    rdi,[rsp+0x20]
    db 0fch ; cld
    db 0f3h, 048h, 0a5h ; rep movs QWORD PTR es:[rdi],QWORD PTR ds:[rsi]
    db 049h, 08bh, 04ah, 008h ; mov    rcx,QWORD PTR [r10+0x8]
    db 049h, 08bh, 052h, 010h ; mov    rdx,QWORD PTR [r10+0x10]
    db 04dh, 08bh, 042h, 018h ; mov    r8,QWORD PTR [r10+0x18]
    db 04dh, 08bh, 04ah, 020h ; mov    r9,QWORD PTR [r10+0x20]
    db 049h, 08bh, 002h ; mov    rax,QWORD PTR [r10]
    db 0ffh, 0d0h ; call   rax
    db 044h, 08bh, 055h, 0e0h ; mov    r10d,DWORD PTR [rbp-0x20]
    db 065h, 04ch, 08bh, 01ch, 025h, 008h, 000h, 000h, 000h ; mov    r11,QWORD PTR gs:0x8
    db 045h, 089h, 05ah, 004h ; mov    DWORD PTR [r10+0x4],r11d
    db 065h, 04ch, 08bh, 01ch, 025h, 010h, 000h, 000h, 000h ; mov    r11,QWORD PTR gs:0x10
    db 045h, 089h, 05ah, 008h ; mov    DWORD PTR [r10+0x8],r11d
    db 065h, 04ch, 08bh, 01ch, 025h, 078h, 014h, 000h, 000h ; mov    r11,QWORD PTR gs:0x1478
    db 045h, 089h, 09ah, 00ch, 00eh, 000h, 000h ; mov    DWORD PTR [r10+0xe0c],r11d
    db 065h, 044h, 08bh, 01ch, 025h, 048h, 017h, 000h, 000h ; mov    r11d,DWORD PTR gs:0x1748
    db 045h, 089h, 09ah, 078h, 00fh, 000h, 000h ; mov    DWORD PTR [r10+0xf78],r11d
    db 044h, 08bh, 055h, 008h ; mov    r10d,DWORD PTR [rbp+0x8]
    db 045h, 08bh, 052h, 034h ; mov    r10d,DWORD PTR [r10+0x34]
    db 04dh, 08bh, 01ah ; mov    r11,QWORD PTR [r10]
    db 065h, 04ch, 089h, 01ch, 025h, 008h, 000h, 000h, 000h ; mov    QWORD PTR gs:0x8,r11
    db 04dh, 08bh, 05ah, 008h ; mov    r11,QWORD PTR [r10+0x8]
    db 065h, 04ch, 089h, 01ch, 025h, 010h, 000h, 000h, 000h ; mov    QWORD PTR gs:0x10,r11
    db 04dh, 08bh, 05ah, 010h ; mov    r11,QWORD PTR [r10+0x10]
    db 065h, 04ch, 089h, 01ch, 025h, 078h, 014h, 000h, 000h ; mov    QWORD PTR gs:0x1478,r11
    db 045h, 08bh, 05ah, 018h ; mov    r11d,DWORD PTR [r10+0x18]
    db 065h, 044h, 089h, 01ch, 025h, 048h, 017h, 000h, 000h ; mov    DWORD PTR gs:0x1748,r11d
    db 048h, 089h, 0c2h ; mov    rdx,rax
    db 048h, 0c1h, 0eah, 020h ; shr    rdx,0x20
    db 048h, 08bh, 065h, 0d8h ; mov    rsp,QWORD PTR [rbp-0x28]
    db 041h, 05fh ; pop    r15
    db 041h, 05eh ; pop    r14
    db 041h, 05dh ; pop    r13
    db 041h, 05ch ; pop    r12
    db 041h, 05bh ; pop    r11
    db 041h, 05ah ; pop    r10
    db 041h, 059h ; pop    r9
    db 041h, 058h ; pop    r8
    db 048h, 083h, 0c4h, 00ch ; add    rsp,0xc
    db 048h, 0cbh ; retfq
native_call_return32:
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret
common_native_call64_asm endp
end
