.686
.xmm
.model flat, c
extern loader_tls_return:proc
.code
loader_tls_call proc
    push ebp
    mov ebp, esp
    push ebx
    push esi
    push edi
    sub esp, 340h
    and esp, -16
    sub esp, 16
    mov [esp+16], ebp
    push dword ptr [ebp+20]
    push dword ptr [ebp+16]
    push dword ptr [ebp+12]
    call dword ptr [ebp+8]
loader_tls_returned::
    cld
    mov [esp+28h], eax
    mov [esp+2Ch], edx
    fxsave [esp+100h]
    mov eax, [esp+120h]
    mov [esp+30h], eax
    mov eax, [esp+124h]
    mov [esp+34h], eax
    mov ax, [esp+128h]
    mov [esp+38h], ax
    mov [esp+24h], esp
    mov dword ptr [esp+20h], offset loader_tls_returned
    lea ecx, [esp+20h]
    sub esp, 12
    push ecx
    call loader_tls_return
    add esp, 16
    mov esp, [esp+16]
    lea esp, [esp-12]
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret
loader_tls_call endp
end
