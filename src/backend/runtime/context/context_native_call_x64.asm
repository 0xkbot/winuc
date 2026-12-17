; Synchronous Win64-to-cdecl32 call using the current real HOST stack.
extern context_native_call32_host_enter:proc
extern context_native_call32_host_leave:proc
.code
context_native_call32_entry proc frame
    push rbx
    .pushreg rbx
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    push rbp
    .pushreg rbp
    push r12
    .pushreg r12
    push r13
    .pushreg r13
    push r14
    .pushreg r14
    push r15
    .pushreg r15
    sub rsp, 0E8h
    .allocstack 0E8h
    movaps [rsp+20h], xmm6
    .savexmm128 xmm6, 20h
    movaps [rsp+30h], xmm7
    .savexmm128 xmm7, 30h
    movaps [rsp+40h], xmm8
    .savexmm128 xmm8, 40h
    movaps [rsp+50h], xmm9
    .savexmm128 xmm9, 50h
    movaps [rsp+60h], xmm10
    .savexmm128 xmm10, 60h
    movaps [rsp+70h], xmm11
    .savexmm128 xmm11, 70h
    movaps [rsp+80h], xmm12
    .savexmm128 xmm12, 80h
    movaps [rsp+90h], xmm13
    .savexmm128 xmm13, 90h
    movaps [rsp+0A0h], xmm14
    .savexmm128 xmm14, 0A0h
    movaps [rsp+0B0h], xmm15
    .savexmm128 xmm15, 0B0h
    .endprolog
    stmxcsr [rsp+0C0h]
    fnstcw [rsp+0C4h]
    ; Explicit borrowed layouts: common frame@arg6, original GUEST64 fields@arg7.
    mov rax, [rsp+158h]
    mov [rsp+0C8h], rax
    mov rax, [rsp+160h]
    mov [rsp+0D0h], rax
    ; The two concrete domain transitions may install legacy FP state. Protect
    ; this caller's ABI state above, and retain the actual arguments across them.
    mov rbx, rcx
    mov rsi, rdx
    mov rdi, r8
    mov rbp, r9
    mov [rsp+0D8h], r9
    mov rcx, r9
    call context_native_call32_host_enter
    mov rcx, rbx
    mov rdx, rsi
    mov r8, rdi
    mov r9, rbp
    mov r10, r9
    mov r9, [r10]
    mov esi, [r9+98h]
    sub esi, 32
    and esi, -16
    mov [rsi], rsp
    mov [rsi+8], ecx
    movzx eax, word ptr [r9+38h]
    mov [rsi+12], eax
    mov r11, rsi
    mov rdi, rsi
    sub rdi, r8
    mov rbx, rdi
    mov rsi, rdx
    mov ecx, r8d
    cld
    rep movsb
    mov rsi, r11
    ; Values captured at the actual ABI entry, before the C64 prolog.
    mov r12, [r10+8]
    mov r13, [r10+10h]
    mov r14, [r10+18h]
    mov r15, [r10+20h]
    mov ebp, [r9+0A0h]
    mov eax, [rsp+150h]
    db 48h, 8Dh, 15h         ; lea rdx,[rip+call32_enter]
call32_enter_displacement:
    dd call32_enter - call32_enter_displacement - 4
    ; Pair Windows' conversion stack with the HOST conversion registers.
    ; No C call or stack probe runs between installing this view and switching SP.
    mov r10, [rsp+0C8h]
    mov r11, [r10]
    mov qword ptr gs:[8h], r11
    mov r11, [r10+8]
    mov qword ptr gs:[10h], r11
    mov r11, [r10+10h]
    mov qword ptr gs:[1478h], r11
    mov r11d, [r10+18h]
    mov dword ptr gs:[1748h], r11d
    mov rsp, rbx
    push rax
    push rdx
    db 48h, 0CBh
call32_enter:
    ; C32 saves HOST errors, calls cdecl, and retains EDX:EAX.
    db 64h,0A1h,34h,00h,00h,00h,89h,46h,18h
    db 64h,0A1h,0F4h,0Bh,00h,00h,89h,46h,1Ch
    db 0FFh,56h,08h
    db 89h,46h,10h,89h,56h,14h
    db 8Bh,46h,18h,64h,0A3h,34h,00h,00h,00h
    db 8Bh,46h,1Ch,64h,0A3h,0F4h,0Bh,00h,00h
    db 0FFh,76h,0Ch
    db 68h
    dd call32_return64
    db 0CBh
call32_return64:
    mov rsp, [rsi]
    ; This actual HOST exit updates the same entering common frame.
    mov r10, [rsp+0C8h]
    mov r11, qword ptr gs:[8h]
    mov [r10], r11
    mov r11, qword ptr gs:[10h]
    mov [r10+8], r11
    mov r11, qword ptr gs:[1478h]
    mov [r10+10h], r11
    mov r11d, dword ptr gs:[1748h]
    mov [r10+18h], r11d
    ; Return to this entry's original GUEST64 stack view before any C continuation.
    mov r10, [rsp+0D0h]
    mov r11, [r10]
    mov qword ptr gs:[8h], r11
    mov r11, [r10+8]
    mov qword ptr gs:[10h], r11
    mov r11, [r10+10h]
    mov qword ptr gs:[1478h], r11
    mov r11d, [r10+18h]
    mov dword ptr gs:[1748h], r11d
    mov rcx, [rsp+0D8h]
    call context_native_call32_host_leave
    mov rax, [rsi+16]
    ldmxcsr [rsp+0C0h]
    fldcw [rsp+0C4h]
    movaps xmm6, [rsp+20h]
    movaps xmm7, [rsp+30h]
    movaps xmm8, [rsp+40h]
    movaps xmm9, [rsp+50h]
    movaps xmm10, [rsp+60h]
    movaps xmm11, [rsp+70h]
    movaps xmm12, [rsp+80h]
    movaps xmm13, [rsp+90h]
    movaps xmm14, [rsp+0A0h]
    movaps xmm15, [rsp+0B0h]
    add rsp, 0E8h
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rdi
    pop rsi
    pop rbx
    ret
context_native_call32_entry endp
end
