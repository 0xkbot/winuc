.686p
.xmm
.model flat
.code
PUBLIC _loader_invoke
_loader_invoke PROC
    push ebp
    mov ebp, esp
    push ebx
    push esi
    mov ebx, [ebp+8]
    mov esi, [ebp+12]
    mov ecx, [ebp+16]
copy_arguments:
    test ecx, ecx
    jz call_target
    dec ecx
    push DWORD PTR [esi+ecx*4]
    jmp copy_arguments
call_target:
    call ebx
invoke_return:
    pushfd
    push eax
    mov eax, [ebp+20]
    test eax, eax
    jz capture_done
    mov DWORD PTR [eax], 10027h
    mov WORD PTR [eax+8ch], gs
    mov WORD PTR [eax+90h], fs
    mov WORD PTR [eax+94h], es
    mov WORD PTR [eax+98h], ds
    mov [eax+9ch], edi
    mov [eax+0a0h], esi
    mov [eax+0a4h], ebx
    mov [eax+0a8h], edx
    mov [eax+0ach], ecx
    mov [eax+0b4h], ebp
    mov DWORD PTR [eax+0b8h], OFFSET invoke_return
    mov WORD PTR [eax+0bch], cs
    mov WORD PTR [eax+0c8h], ss
    mov edx, [esp]
    mov [eax+0b0h], edx
    mov edx, [esp+4]
    mov [eax+0c0h], edx
    lea edx, [esp+8]
    mov [eax+0c4h], edx
    mov ecx, [ebp+24]
    fxsave [ecx]
    mov eax, [ebp+28]
    test eax, eax
    jz capture_done
    xor edx, edx
    xsave [ecx]
capture_done:
    mov eax, [esp]
    lea esp, [ebp-8]
    pop esi
    pop ebx
    pop ebp
    ret
_loader_invoke ENDP
END
