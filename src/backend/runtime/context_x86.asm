; PE32同真实线程交接；只面向Windows/Wine新WoW64。
.686
.xmm
.model flat, c
assume fs:nothing
extern context_landing_c:proc
extern context_first_landing:proc
extern context_capture_finish:proc
extern context_public_return:proc
extern context_close_finish:proc
extern context_probe_complete:proc
extern common_context_init:proc
extern g_context_xstate:qword
extern g_context_size:dword
extern _chkstk:proc
RtlUnwind PROTO STDCALL :DWORD, :DWORD, :DWORD, :DWORD
RtlCaptureContext PROTO STDCALL :DWORD
public context_probe_read_insn
public context_probe_write_insn
public context_trap_raise_resume

.code

; WoW64 native user CS=33h / compatibility user CS=23h:
; observed Windows 11 22621.2506 wow64cpu and Wine 11 x86_64.
; The PE32 image owns both instruction streams; no separate PE64 module is loaded.
context_native_identity proc
    push ebp
    mov ebp, esp
    push 33h
    push offset native_identity64
    retf
native_identity64:
    ; mov ebp,ebp; mov ecx,[rbp+8]; mov rax,gs:[30h]; mov [rcx],rax
    db 89h,0EDh,8Bh,4Dh,08h,65h,48h,8Bh,04h,25h,30h,00h,00h,00h,48h,89h,01h
    ; mov ax,cs; mov [rcx+8],ax; mov ax,ss; mov [rcx+10],ax
    db 66h,8Ch,0C8h,66h,89h,41h,08h,66h,8Ch,0D0h,66h,89h,41h,0Ah
    ; lea rax,[rip+native_identity32]; push 23h; push rax; retfq
    db 48h,8Dh,05h
    dd native_identity32 - ($ + 4)
    db 6Ah,23h,50h,48h,0CBh
native_identity32:
    pop ebp
    ret
context_native_identity endp

; One C32 public-return capture: output pointers gpr/xmm/ymmh@0/4/8,
; enabled XSTATE@12, actual native/compatibility CS@16/18. No API or TEB change.
context_native_hidden proc
    push ebp
    mov ebp, esp
    mov ecx, [ebp+8]
    movzx eax, word ptr [ecx+16]
    push eax
    push offset native_hidden64
    retf
native_hidden64:
    ; Read real R8-R15 and XMM8-15. AVX extracts store to memory without
    ; changing the source registers or clearing any YMM upper halves.
    db 089h,0EDh,08Bh,04Dh,008h,08Bh,001h,04Ch,089h,000h,04Ch,089h
    db 048h,008h,04Ch,089h,050h,010h,04Ch,089h,058h,018h,04Ch,089h
    db 060h,020h,04Ch,089h,068h,028h,04Ch,089h,070h,030h,04Ch,089h
    db 078h,038h,08Bh,041h,004h,0F3h,044h,00Fh,07Fh,000h,0F3h,044h
    db 00Fh,07Fh,048h,010h,0F3h,044h,00Fh,07Fh,050h,020h,0F3h,044h
    db 00Fh,07Fh,058h,030h,0F3h,044h,00Fh,07Fh,060h,040h,0F3h,044h
    db 00Fh,07Fh,068h,050h,0F3h,044h,00Fh,07Fh,070h,060h,0F3h,044h
    db 00Fh,07Fh,078h,070h,0F7h,041h,00Ch,004h,000h,000h,000h,074h
    db 03Ah,08Bh,041h,008h,0C4h,063h,07Dh,019h,000h,001h,0C4h,063h
    db 07Dh,019h,048h,010h,001h,0C4h,063h,07Dh,019h,050h,020h,001h
    db 0C4h,063h,07Dh,019h,058h,030h,001h,0C4h,063h,07Dh,019h,060h
    db 040h,001h,0C4h,063h,07Dh,019h,068h,050h,001h,0C4h,063h,07Dh
    db 019h,070h,060h,001h,0C4h,063h,07Dh,019h,078h,070h,001h,090h
    db 090h,090h,090h,090h
    ; movzx edx,word [rcx+18]; lea rax,[rip+native_hidden32]; push rdx; push rax; retfq
    db 00Fh,0B7h,051h,012h,048h,08Dh,005h
    dd native_hidden32 - ($ + 4)
    db 052h,050h,048h,0CBh
native_hidden32:
    pop ebp
    ret
context_native_hidden endp

; 系统Capture不含PE32浮点。HOST仅保存C ABI要求的控制环境，不采整份XSTATE。
context_capture_host proc
    push ebp
    mov ebp, esp
    sub esp, 12
    push dword ptr [ebp+8]
    call RtlCaptureContext
    add esp, 12
    mov ecx, [ebp+8]
    fnstcw word ptr [ecx+0CCh]
    stmxcsr dword ptr [ecx+0E4h]
    mov dword ptr [ecx], 10027h
    mov eax, [ebp+4]
    mov [ecx+0B8h], eax
    lea eax, [ebp+8]
    mov [ecx+0C4h], eax
    mov eax, [ebp]
    mov [ecx+0B4h], eax
    xor eax, eax
    pop ebp
    ret
context_capture_host endp

context_landing proc
    cld
    and esp, -16
    sub esp, 12
    push ecx
    call context_landing_c
    int 3
context_landing endp

context_first_entry proc
    sub esp, 12
    push ecx
    call context_first_landing
    int 3
context_first_entry endp

; 原Windows栈调用桩；首槽借用外层C finally的SEH帧，不另建SEH registration。


; 公开返回才需要全部实际CPU结果；普通callback不经过这里。
context_return_boundary proc
    call context_capture_public
    int 3
context_return_boundary endp

context_exception_boundary proc
    call context_capture_public
    int 3
context_exception_boundary endp

context_close_complete proc
    cld
    and esp, -16
    call context_close_finish
    int 3
context_close_complete endp

context_capture_public proc
    pushfd
    push ebp
    mov ebp, esp
    sub esp, 440h
    and esp, -64
    mov [ebp-4], eax
    mov [ebp-8], ecx
    mov [ebp-12], edx
    cld
    lea ecx, [esp+40h]
    mov [ebp-16], ecx
    xor eax, eax
    irp slot, <200h,204h,208h,20Ch,210h,214h,218h,21Ch,220h,224h,228h,22Ch,230h,234h,238h,23Ch>
        mov dword ptr [ecx+slot], eax
    endm
    mov eax, dword ptr g_context_xstate
    test eax, 4
    jz public_fx
    xor edx, edx
    xsave [ecx]
public_fx:
    fxsave [ecx]
    mov eax, g_context_size
    add eax, 15
    and eax, -16
    call _chkstk
    and esp, -16
    mov eax, esp
    sub esp, 12
    push eax
    call common_context_init
    add esp, 16
    mov [ebp-20], eax
    sub esp, 12
    push eax
    call RtlCaptureContext
    add esp, 12
    sub esp, 8
    push dword ptr [ebp-16]
    push dword ptr [ebp-20]
    call context_capture_finish
    add esp, 16
    mov ecx, [ebp-20]
    mov eax, [ebp-4]
    mov [ecx+0B0h], eax
    mov eax, [ebp-8]
    mov [ecx+0ACh], eax
    mov eax, [ebp-12]
    mov [ecx+0A8h], eax
    mov eax, [ebp]
    mov [ecx+0B4h], eax
    lea eax, [ebp+12]
    mov [ecx+0C4h], eax
    mov eax, [ebp+4]
    mov [ecx+0C0h], eax
    ; 两个完成入口都以5字节near call进入；保存实际入口，交HOST消费。
    mov eax, [ebp+8]
    sub eax, 5
    mov [ecx+0B8h], eax
    sub esp, 12
    push ecx
    call context_public_return
    int 3
context_capture_public endp

context_probe_return proc
    cld
    and esp, -16
    call context_probe_complete
    int 3
context_probe_return endp

context_atomic_probe_return proc
    mov [esi], eax
    mov [esi+4], edx
    jmp context_probe_return
context_atomic_probe_return endp

context_probe_routine proc
    mov eax, [ecx]
    cmp dword ptr [ecx+4], 0
    jne probe_write
context_probe_read_insn::
    mov dl, byte ptr [eax]
    jmp probe_done
probe_write:
context_probe_write_insn::
    lock or byte ptr [eax], 0
probe_done:
    mov dword ptr [ecx+8], 0
    jmp context_probe_return
context_probe_routine endp

context_atomic_cas_1 proc
    lock cmpxchg byte ptr [edi], bl
    jmp context_atomic_probe_return
context_atomic_cas_1 endp
context_atomic_cas_2 proc
    lock cmpxchg word ptr [edi], bx
    jmp context_atomic_probe_return
context_atomic_cas_2 endp
context_atomic_cas_4 proc
    lock cmpxchg dword ptr [edi], ebx
    jmp context_atomic_probe_return
context_atomic_cas_4 endp
context_atomic_cas_8 proc
    lock cmpxchg8b qword ptr [edi]
    jmp context_atomic_probe_return
context_atomic_cas_8 endp

; ---------------------------------------------------------------- 投递原语对断点 PC 调整的测量桩（runtime_exception_init）
; context_trap_raise(raise, record, context)：语义同 context_x64.asm。RtlCaptureContext 取本桩现场后，
; 写 Eip = context_trap_raise_resume、Esp = 入口 SP、Ebp = 调用方 EBP，以 raise(record, context, TRUE) 发起（NTAPI）。
; 不改FS异常链；真实初始化C帧的SEH filter消费测量异常。
context_trap_raise proc
    push ebp
    mov ebp, esp
    push dword ptr [ebp+16]
    call RtlCaptureContext
    mov ecx, [ebp+16]
    mov dword ptr [ecx+0B8h], offset context_trap_raise_resume ; CONTEXT.Eip
    lea eax, [ebp+4]
    mov [ecx+0C4h], eax         ; CONTEXT.Esp = 入口 SP
    mov eax, [ebp]
    mov [ecx+0B4h], eax         ; CONTEXT.Ebp = 调用方 EBP
    push 1
    push ecx
    push dword ptr [ebp+12]
    call dword ptr [ebp+8]
    pop ebp
context_trap_raise_resume::
    ret
context_trap_raise endp

; ---------------------------------------------------------------- syscall 门返回桩（docs/syscall.md#syscall）
; 入口 ESP 为门帧 F：[F] 入口 flags、[F+4] 续行 PC；NT 目标已以 ret N 弹出参数。EAX 为 NTSTATUS。
syscall_gate_return proc
    popfd
    ret
syscall_gate_return endp


; 真实SEH链末处理器，Windows展开后直接到.text完成目标。
context_term_handler@16 proc
    mov eax, [esp+4]
    test dword ptr [eax+4], 6
    jnz term_search
    mov eax, [esp+4]
    mov ecx, [esp+8]
    push 0
    push eax
    push offset term_unwound
    push ecx
    call RtlUnwind
term_unwound:
    mov esp, [esp+8]
    jmp context_exception_boundary
term_search:
    mov eax, 1
    ret 16
context_term_handler@16 endp
.safeseh context_term_handler@16

; The explicit continuation also follows the call for systems that restore its
; captured caller context. Install the target SEH frame's SP before final capture.
context_close_unwind proc
    mov eax, [esp+4]
    push 0
    push 0
    push offset close_unwound
    push eax
    call RtlUnwind
close_unwound:
    mov esp, [esp+4]
    jmp context_close_complete
context_close_unwind endp

end
