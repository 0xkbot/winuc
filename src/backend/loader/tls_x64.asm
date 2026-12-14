; Same-prototype TLS call on the actual Windows frame; only logging results cross this boundary.
extern loader_tls_return:proc
.code
loader_tls_call proc frame
    sub rsp, 58h
    .allocstack 58h
    .endprolog
    mov rax, rcx
    mov rcx, rdx
    mov rdx, r8
    mov r8, r9
    call rax
loader_tls_returned::
    cld
    mov [rsp+30h], rax
    movq qword ptr [rsp+38h], xmm0
    mov byte ptr [rsp+4Ah], 1
    mov [rsp+28h], rsp
    lea rax, loader_tls_returned
    mov [rsp+20h], rax
    lea rcx, [rsp+20h]
    call loader_tls_return
    add rsp, 58h
    ret
loader_tls_call endp
end
