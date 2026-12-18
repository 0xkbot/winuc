; 同真实线程HOST/GUEST交接。完整实际结果采集只服务公开Uc返回。
extern context_landing_c:proc
extern context_first_landing:proc
extern context_public_return:proc
extern context_close_finish:proc
extern context_raise_failure:proc
extern context_probe_complete:proc
extern context_term_handler:proc
extern g_context_xstate:qword
extern RtlCaptureContext:proc
public context_probe_read_insn
public context_probe_write_insn
public context_trap_raise_resume
public context_return_boundary
public context_exception_boundary
public context_close_complete

.code

; Capture提供基础ABI现场；精确续行是调用方的PC/SP。首次0，系统恢复时由C写回1。
context_capture_host proc frame
    sub rsp, 28h
    .allocstack 28h
    .endprolog
    mov [rsp+20h], rcx
    call RtlCaptureContext
    mov rcx, [rsp+20h]
    mov rax, [rsp+28h]
    mov [rcx+0F8h], rax
    lea rax, [rsp+30h]
    mov [rcx+98h], rax
    xor eax, eax
    add rsp, 28h
    ret
context_capture_host endp

; Windows已保持原GUEST SP；只按实际C ABI交给landing。
; GUEST exception operation; original fault CPU is an argument.
context_raise_entry proc frame
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    mov rax, [rcx+10h]
    mov r8, [rcx+18h]
    mov rdx, [rcx+8]
    mov rcx, [rcx]
    call rax
    mov ecx, eax
    call context_raise_failure
    int 3
context_raise_entry endp

context_landing proc
    cld
    and rsp, -16
    sub rsp, 20h
    call context_landing_c
    int 3
context_landing endp

context_first_entry proc
    sub rsp, 20h
    call context_first_landing
    int 3
context_first_entry endp

; returnPC-1位于零序言真实终结帧内，Windows可找到其语言处理器。
context_public_frame proc frame:context_term_handler
    .endprolog
    nop
context_return_boundary::
    call context_capture_public
    int 3
context_exception_boundary::
    call context_capture_public
public_exception_resume::
    int 3
context_close_complete::
    cld
    and rsp, -16
    sub rsp, 20h
    call context_close_finish
    int 3
context_public_frame endp

; 公开调用方可读全部CPU结果：在任何普通C调用前采实际易失组与FP/XSTATE。
; 基础GPR/段直接采实际寄存器；FP/XSTATE独立交付原始缓冲。
context_capture_public proc frame
    pushfq
    .allocstack 8
    push rbp
    .pushreg rbp
    sub rsp, 448h
    .allocstack 448h
    lea rbp, [rsp+40h]
    .setframe rbp, 40h
    .endprolog
    mov [rbp], rax
    mov [rbp+8], rcx
    mov [rbp+10h], rdx
    mov [rbp+18h], r8
    mov [rbp+20h], r9
    mov [rbp+28h], r10
    mov [rbp+30h], r11
    cld
    lea r10, [rbp+80h]
    and r10, -64
    mov [rbp+38h], r10
    xor eax, eax
    irp slot, <200h,208h,210h,218h,220h,228h,230h,238h>
        mov qword ptr [r10+slot], rax
    endm
    mov rax, g_context_xstate
    test eax, 4
    jz public_fx
    xor edx, edx
    xsave64 [r10]
public_fx:
    fxsave64 [r10]
    ; Fixed base CONTEXT follows the ABI shadow space; it is not installed.
    and rsp, -16
    sub rsp, 4F0h
    lea r10, [rsp+20h]
    mov [r10+90h], rbx
    mov [r10+0A8h], rsi
    mov [r10+0B0h], rdi
    mov [r10+0D8h], r12
    mov [r10+0E0h], r13
    mov [r10+0E8h], r14
    mov [r10+0F0h], r15
    mov dword ptr [r10+30h], 100007h
    mov ax, cs
    mov [r10+38h], ax
    mov ax, ds
    mov [r10+3Ah], ax
    mov ax, es
    mov [r10+3Ch], ax
    mov ax, fs
    mov [r10+3Eh], ax
    mov ax, gs
    mov [r10+40h], ax
    mov ax, ss
    mov [r10+42h], ax
    mov rax, [rbp]
    mov [r10+78h], rax
    mov rax, [rbp+8]
    mov [r10+80h], rax
    mov rax, [rbp+10h]
    mov [r10+88h], rax
    mov rax, [rbp+18h]
    mov [r10+0B8h], rax
    mov rax, [rbp+20h]
    mov [r10+0C0h], rax
    mov rax, [rbp+28h]
    mov [r10+0C8h], rax
    mov rax, [rbp+30h]
    mov [r10+0D0h], rax
    mov rax, [rbp+408h]
    mov [r10+0A0h], rax
    lea rax, [rbp+420h]
    mov [r10+98h], rax
    mov eax, [rbp+410h]
    mov [r10+44h], eax
    ; The two actual call sites select their explicit public completion PC.
    lea rax, context_return_boundary
    lea rdx, public_exception_resume
    cmp [rbp+418h], rdx
    jne public_pc_ready
    lea rax, context_exception_boundary
public_pc_ready:
    mov [r10+0F8h], rax
    mov rcx, r10
    mov rdx, [rbp+38h]
    xor r8d, r8d
    call context_public_return
    int 3
context_capture_public endp

context_probe_return proc
    cld
    and rsp, -16
    sub rsp, 20h
    call context_probe_complete
    int 3
context_probe_return endp

context_atomic_probe_return proc
    mov [rsi], rax
    mov [rsi+8], rdx
    jmp context_probe_return
context_atomic_probe_return endp

context_probe_routine proc
    mov rax, [rcx]
    cmp dword ptr [rcx+8], 0
    jne probe_write
context_probe_read_insn::
    mov dl, byte ptr [rax]
    jmp probe_done
probe_write:
context_probe_write_insn::
    lock or byte ptr [rax], 0
probe_done:
    mov dword ptr [rcx+16], 0
    jmp context_probe_return
context_probe_routine endp

context_atomic_cas_1 proc
    lock cmpxchg byte ptr [rdi], bl
    jmp context_atomic_probe_return
context_atomic_cas_1 endp
context_atomic_cas_2 proc
    lock cmpxchg word ptr [rdi], bx
    jmp context_atomic_probe_return
context_atomic_cas_2 endp
context_atomic_cas_4 proc
    lock cmpxchg dword ptr [rdi], ebx
    jmp context_atomic_probe_return
context_atomic_cas_4 endp
context_atomic_cas_8 proc
    lock cmpxchg qword ptr [rdi], rbx
    jmp context_atomic_probe_return
context_atomic_cas_8 endp
context_atomic_cas_16 proc
    lock cmpxchg16b oword ptr [rdi]
    jmp context_atomic_probe_return
context_atomic_cas_16 endp

; ---------------------------------------------------------------- 投递原语对断点 PC 调整的测量桩（runtime_exception_init）
; context_trap_raise(raise, record, context)：以本桩当前现场投递 record（docs/design/runtime/exception.md#仿真指令故障向-windows-投递）。
; RtlCaptureContext 取本桩现场，再写 PC = context_trap_raise_resume、SP = 入口 SP（栈顶为返回地址），
; 以 raise(record, context, TRUE) 发起。初始化帧的 SEH filter 记录后把 PC 改回续行标号、RAX 置 0，续行 ret 返回调用方；
; 系统调用返回时 RAX 为其状态，原样返回。
context_trap_raise proc frame
    push rbp
    .pushreg rbp
    sub rsp, 40h
    .allocstack 40h
    .endprolog
    mov [rsp+20h], rcx
    mov [rsp+28h], rdx
    mov [rsp+30h], r8
    mov rcx, r8
    call RtlCaptureContext
    mov rdx, [rsp+30h]
    lea rax, context_trap_raise_resume
    mov [rdx+0F8h], rax
    lea rax, [rsp+48h]
    mov [rdx+98h], rax
    mov rax, [rsp+40h]
    mov [rdx+0A0h], rax
    mov rcx, [rsp+28h]
    mov r8d, 1
    call qword ptr [rsp+20h]
    add rsp, 40h
    pop rbp
    jmp context_trap_raise_resume
context_trap_raise endp
; Submitted PC and Windows PC-1 are separate leaf returns with the entry SP.
; Neither may inherit the allocating call function's unwind recipe.
context_trap_leaf proc
    ret
context_trap_raise_resume::
    ret
context_trap_leaf endp

; ---------------------------------------------------------------- syscall 门返回桩（docs/design/runtime/syscall.md#门帧与适配）
; 自定义handler返回桩：S+30h为机器帧，保存guest续行、CS、flags、原SP及SS。
; 系统真实展开按PUSHFRAME/ALLOCSTACK 30h回到guest调用方。
syscall_handler_return proc frame
    .pushframe
    .allocstack 30h
    .endprolog
    mov rcx, [rsp+30h]
    mov r11, [rsp+40h]
    lea rsp, [rsp+30h]
    iretq
syscall_handler_return endp



; Windows unwind links the ordinary close function back to the stopped guest PC/SP.
context_close_frame proc frame
    .pushframe
    .allocstack 20h
    .endprolog
    ud2
context_close_frame endp

end
