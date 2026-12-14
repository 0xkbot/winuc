; PE32后端自身的原生NT辅助调用。输入record: target@0, args[17]@8, cs64@144。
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
    ; saved RSP@-68, native base/limit/deallocation@-60/-52/-44, guarantee@-36,
    ; TEB32@-32, native far-return frame@-28. All belong to this real C32 call.
    sub esp, 56
    mov dword ptr [esp+40], offset native_call_return32
    mov dword ptr [esp+44], 0
    xor eax, eax
    mov ax, cs
    mov [esp+48], eax
    mov dword ptr [esp+52], 0
    mov eax, fs:[18h]
    mov [ebp-32], eax
    mov ecx, [ebp+8]
    movzx eax, word ptr [ecx+144]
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
    db 048h, 089h, 065h, 0bch ; mov    QWORD PTR [rbp-0x44],rsp
    db 065h, 048h, 08bh, 004h, 025h, 008h, 000h, 000h, 000h ; mov    rax,QWORD PTR gs:0x8
    db 048h, 089h, 045h, 0c4h ; mov    QWORD PTR [rbp-0x3c],rax
    db 065h, 048h, 08bh, 004h, 025h, 010h, 000h, 000h, 000h ; mov    rax,QWORD PTR gs:0x10
    db 048h, 089h, 045h, 0cch ; mov    QWORD PTR [rbp-0x34],rax
    db 065h, 048h, 08bh, 004h, 025h, 078h, 014h, 000h, 000h ; mov    rax,QWORD PTR gs:0x1478
    db 048h, 089h, 045h, 0d4h ; mov    QWORD PTR [rbp-0x2c],rax
    db 065h, 08bh, 004h, 025h, 048h, 017h, 000h, 000h ; mov    eax,DWORD PTR gs:0x1748
    db 089h, 045h, 0dch ; mov    DWORD PTR [rbp-0x24],eax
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
    db 048h, 083h, 0e4h, 0f0h ; and    rsp,0xfffffffffffffff0
    db 048h, 081h, 0ech, 090h, 000h, 000h, 000h ; sub    rsp,0x90
    db 049h, 08dh, 072h, 028h ; lea    rsi,[r10+0x28]
    db 048h, 08dh, 07ch, 024h, 020h ; lea    rdi,[rsp+0x20]
    db 0b9h, 00dh, 000h, 000h, 000h ; mov    ecx,0xd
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
    db 04ch, 08bh, 05dh, 0c4h ; mov    r11,QWORD PTR [rbp-0x3c]
    db 065h, 04ch, 089h, 01ch, 025h, 008h, 000h, 000h, 000h ; mov    QWORD PTR gs:0x8,r11
    db 04ch, 08bh, 05dh, 0cch ; mov    r11,QWORD PTR [rbp-0x34]
    db 065h, 04ch, 089h, 01ch, 025h, 010h, 000h, 000h, 000h ; mov    QWORD PTR gs:0x10,r11
    db 04ch, 08bh, 05dh, 0d4h ; mov    r11,QWORD PTR [rbp-0x2c]
    db 065h, 04ch, 089h, 01ch, 025h, 078h, 014h, 000h, 000h ; mov    QWORD PTR gs:0x1478,r11
    db 044h, 08bh, 05dh, 0dch ; mov    r11d,DWORD PTR [rbp-0x24]
    db 065h, 044h, 089h, 01ch, 025h, 048h, 017h, 000h, 000h ; mov    DWORD PTR gs:0x1748,r11d
    db 048h, 089h, 0c2h ; mov    rdx,rax
    db 048h, 0c1h, 0eah, 020h ; shr    rdx,0x20
    db 048h, 08bh, 065h, 0bch ; mov    rsp,QWORD PTR [rbp-0x44]
    db 041h, 05fh ; pop    r15
    db 041h, 05eh ; pop    r14
    db 041h, 05dh ; pop    r13
    db 041h, 05ch ; pop    r12
    db 041h, 05bh ; pop    r11
    db 041h, 05ah ; pop    r10
    db 041h, 059h ; pop    r9
    db 041h, 058h ; pop    r8
    db 048h, 083h, 0c4h, 028h ; add    rsp,0x28
    db 048h, 0cbh ; retfq
native_call_return32:
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret
common_native_call64_asm endp
end
