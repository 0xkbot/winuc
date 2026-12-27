.686p
.xmm
.model flat
.code
PUBLIC _loader_invoke
; @brief 在当前 x86 GUEST 栈按逆序压入机器字实参，调用目标并按需采集正常返回现场。
; @param target 入口 [ESP+04h]，目标函数 VA。
; @param arguments 入口 [ESP+08h]，借用的四字节实参槽数组。
; @param count 入口 [ESP+0Ch]，待压栈的机器字个数。
; @param capture 入口 [ESP+10h]，清零的 x86 CONTEXT，零表示只取整数返回值。
; @param floating 入口 [ESP+14h]，采集时使用的 64 字节对齐、清零的 832 字节缓冲区。
; @param avx 入口 [ESP+18h]，启用的 XSTATE_MASK_AVX 位或零，仅采集时使用。
; @return EAX 保留被调目标返回值，恢复本帧 ESP 以兼容调用方或被调方收栈。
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
; @brief 目标正常返回的实际落点，按需把当前整数、控制、段和浮点状态写入采集缓冲区。
; @param EAX 目标刚交付的整数结果。
; @param ESP 目标返回后的栈位置，采集时用于 CONTEXT.Esp。
; @param EBP 本调用帧基址，用于读取采集参数并恢复调用方栈。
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
