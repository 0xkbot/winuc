; 同真实线程HOST/GUEST交接。完整实际结果采集只服务公开Uc返回。
extern context_landing_c:proc
extern context_first_landing:proc
extern context_capture_finish:proc
extern context_public_return:proc
extern context_probe_complete:proc
extern context_term_handler:proc
extern common_context_init:proc
extern g_context_xstate:qword
extern g_context_size:dword
extern RtlCaptureContext:proc
extern __chkstk:proc
public context_probe_read_insn
public context_probe_write_insn
public context_trap_raise_resume
public context_return_boundary
public context_exception_boundary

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

; 原Windows栈的实际callback调用帧。scope首字段只写真实TargetFrame。


; returnPC-1位于零序言真实终结帧内，Windows可找到其语言处理器。
context_public_frame proc frame:context_term_handler
    .endprolog
    nop
context_return_boundary::
    call context_capture_public
    int 3
context_exception_boundary::
    call context_capture_public
    int 3
context_public_frame endp

; 公开调用方可读全部CPU结果：在任何普通C调用前采实际易失组与FP/XSTATE。
; 非易失GPR由系统Capture提供，仅补本入口实际改变的BP/SP/PC/flags。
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
    and rsp, -16
    mov eax, g_context_size
    add rax, 15
    and rax, -16
    call __chkstk
    sub rsp, rax
    mov rcx, rsp
    sub rsp, 20h
    call common_context_init
    mov [rbp+40h], rax
    mov rcx, rax
    call RtlCaptureContext
    mov rcx, [rbp+40h]
    mov rdx, [rbp+38h]
    call context_capture_finish
    mov r10, [rbp+40h]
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
    ; 两个完成入口都以5字节near call进入；从真实返回地址还原本次入口PC。
    mov rax, [rbp+418h]
    sub rax, 5
    mov [r10+0F8h], rax
    mov rcx, r10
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

; runtime_probe_t.value is at 168; its existing fault/identity prefix is unchanged.
context_value_read_1 proc
    movzx eax, byte ptr [rdx]
    jmp context_value_read_done
context_value_read_1 endp
context_value_read_2 proc
    movzx eax, word ptr [rdx]
    jmp context_value_read_done
context_value_read_2 endp
context_value_read_4 proc
    mov eax, dword ptr [rdx]
    jmp context_value_read_done
context_value_read_4 endp
context_value_read_8 proc
    mov rax, qword ptr [rdx]
    jmp context_value_read_done
context_value_read_8 endp
context_value_read_done proc
    mov [rcx+168], rax
    mov dword ptr [rcx+16], 0
    jmp context_probe_return
context_value_read_done endp
context_value_write_1 proc
    mov byte ptr [rdx], r8b
    jmp context_value_write_done
context_value_write_1 endp
context_value_write_2 proc
    mov word ptr [rdx], r8w
    jmp context_value_write_done
context_value_write_2 endp
context_value_write_4 proc
    mov dword ptr [rdx], r8d
    jmp context_value_write_done
context_value_write_4 endp
context_value_write_8 proc
    mov qword ptr [rdx], r8
    jmp context_value_write_done
context_value_write_8 endp
context_value_write_done proc
    mov dword ptr [rcx+16], 0
    jmp context_probe_return
context_value_write_done endp

; ---------------------------------------------------------------- 投递原语对断点 PC 调整的测量桩（runtime_exception_init）
; context_trap_raise(raise, record, context)：以本桩当前现场投递 record（docs/exception.md#仿真指令故障向-windows-投递）。
; RtlCaptureContext 取本桩现场，再写 PC = context_trap_raise_resume、SP = 入口 SP（栈顶为返回地址），
; 以 raise(record, context, TRUE) 发起。测量 VEH 记录后把 PC 改回续行标号、RAX 置 0，续行 ret 返回调用方；
; 系统调用返回时 RAX 为其状态，原样返回。
context_trap_raise proc
    mov [rsp+8], rcx            ; raise
    mov [rsp+10h], rdx          ; record
    mov [rsp+18h], r8           ; context
    sub rsp, 28h                ; 影子空间并对齐
    mov rcx, r8
    call RtlCaptureContext
    mov rdx, [rsp+28h+18h]
    lea rax, context_trap_raise_resume
    mov [rdx+0F8h], rax         ; CONTEXT.Rip
    lea rax, [rsp+28h]
    mov [rdx+98h], rax          ; CONTEXT.Rsp = 入口 SP
    mov rcx, [rsp+28h+10h]
    mov r8d, 1
    call qword ptr [rsp+28h+8]
    add rsp, 28h
context_trap_raise_resume::
    ret
context_trap_raise endp

; ---------------------------------------------------------------- syscall 门返回桩（docs/syscall.md#syscall）
; 入口 SP 为门帧 S：S+0x90 起为 machine frame（RIP=续行 PC、CS、RFLAGS=入口 flags、RSP=原 SP、SS）。
; 恢复 RCX=续行 PC、R11=入口 flags，iretq 原子恢复 RIP / RFLAGS / RSP；RAX 为 NTSTATUS。
; unwind 元数据（.pushframe 后 .allocstack 90h，序言长度 0）使 NT HOOK 内的异常经本帧展开回 guest 调用方。
syscall_gate_return proc frame
    .pushframe
    .allocstack 90h
    .endprolog
    mov rcx, [rsp+90h]
    mov r11, [rsp+0A0h]
    lea rsp, [rsp+90h]
    iretq
syscall_gate_return endp


end
