.686p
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
    lea esp, [ebp-8]
    pop esi
    pop ebx
    pop ebp
    ret
_loader_invoke ENDP
END
