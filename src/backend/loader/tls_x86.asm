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
    mov [esp+30h], eax
    mov [esp+34h], edx
    fxsave [esp+100h]
    mov eax, [esp+120h]
    mov [esp+40h], eax
    mov eax, [esp+124h]
    mov [esp+44h], eax
    mov ax, [esp+128h]
    mov [esp+48h], ax
    mov byte ptr [esp+4Ah], 0
    mov [esp+28h], esp
    mov dword ptr [esp+2Ch], 0
    mov dword ptr [esp+20h], offset loader_tls_returned
    mov dword ptr [esp+24h], 0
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
