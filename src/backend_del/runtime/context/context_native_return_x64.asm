; PE32's single public normal-return address, decoded in the actual guest mode.
; The AMD64 path keeps the two discriminator saves as its real frame prologue.
extern context_return_boundary32:proc
extern context_native_public_return:proc
extern g_context_xstate:qword
public context_return_boundary
.code
context_return_boundary proc frame
    pushfq
    .allocstack 8
    push rax
    .allocstack 8
    xor eax, eax
    db 40h, 90h                 ; compatibility: inc eax; nop, AMD64: REX nop
    test eax, eax
    jz return64
    db 58h, 9Dh                 ; compatibility: pop eax; popfd
    jmp context_return_boundary32
return64:
    push rbp
    .pushreg rbp
    sub rsp, 8B8h
    .allocstack 8B8h
    lea rbp, [rsp+40h]
    .setframe rbp, 40h
    .endprolog
    ; The raw basic CONTEXT and hardware save area are private to this frame.
    mov [rbp+80h], rcx
    mov [rbp+88h], rdx
    mov [rbp+90h], rbx
    mov [rbp+0A8h], rsi
    mov [rbp+0B0h], rdi
    mov [rbp+0B8h], r8
    mov [rbp+0C0h], r9
    mov [rbp+0C8h], r10
    mov [rbp+0D0h], r11
    mov [rbp+0D8h], r12
    mov [rbp+0E0h], r13
    mov [rbp+0E8h], r14
    mov [rbp+0F0h], r15
    mov rax, [rbp+880h]
    mov [rbp+78h], rax
    mov rax, [rbp+878h]
    mov [rbp+0A0h], rax
    lea rax, [rbp+890h]
    mov [rbp+98h], rax
    mov eax, [rbp+888h]
    mov [rbp+44h], eax
    lea rax, context_return_boundary
    mov [rbp+0F8h], rax
    mov dword ptr [rbp+30h], 100007h
    mov ax, cs
    mov [rbp+38h], ax
    mov ax, ds
    mov [rbp+3Ah], ax
    mov ax, es
    mov [rbp+3Ch], ax
    mov ax, fs
    mov [rbp+3Eh], ax
    mov ax, gs
    mov [rbp+40h], ax
    mov ax, ss
    mov [rbp+42h], ax
    cld
    lea r10, [rbp+500h]
    and r10, -64
    xor eax, eax
    irp slot, <200h,208h,210h,218h,220h,228h,230h,238h>
        mov qword ptr [r10+slot], rax
    endm
    mov rax, g_context_xstate
    test eax, 4
    jz return_fx
    xor edx, edx
    xsave64 [r10]
return_fx:
    fxsave64 [r10]
    mov rcx, rbp
    mov rdx, r10
    and rsp, -16
    call context_native_public_return
    int 3
context_return_boundary endp
end
