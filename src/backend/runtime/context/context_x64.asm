EXTERN context_host_offset:DWORD
EXTERN context_record_offset:DWORD
EXTERN common_thread_tls:PROC
EXTERN context_switch:PROC
EXTERN context_first_landing:PROC
INCLUDE context_capture_x64.inc
INCLUDE context_access_x64.inc

.code
; @brief 捕获 AMD64 HOST 的实际调用帧续行。
; @param RCX 接收续行 PC、SP 及 ABI 所需寄存器的系统 CONTEXT。
; @return 恢复原调用帧时从 RAX 取得 NX 来源标志。
CONTEXT_CAPTURE_X64 context_host_capture

PUBLIC context_landing
; @brief 从系统恢复的 AMD64 GUEST NX 落点交回 HOST。没有可用 HOST 续行时进入首次线程接入。
; @param RSP 系统安装的 GUEST 栈。落点重对齐并准备 shadow space 后调用线程交接入口。
context_landing PROC
    and rsp, -16
    sub rsp, 20h
    call common_thread_tls
    test rax, rax
    jz first_landing
    mov r11d, [context_host_offset]
    mov r8, [rax+r11]
    cmp DWORD PTR [r8+30h], 0
    je first_landing
    mov r11d, [context_record_offset]
    lea rcx, [rax+r11]
    xor edx, edx
    call context_switch
first_landing:
    call context_first_landing
context_landing ENDP

EXTERN runtime_exception_raise:PROC
PUBLIC runtime_exception_entry
; @brief 在实际 AMD64 GUEST 栈上建立可展开的 ABI 调用帧，再调用 runtime_exception_raise。
; @param RCX HOST 调用帧存活期间借用的三个参数字，依次为异常记录、故障现场、FirstChance。
; @param RDX 被投递故障的原 GUEST PC，写入帧的返回槽供 Windows 展开。
runtime_exception_entry PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    mov rax, rcx
    mov rcx, [rax]
    mov rdx, [rax+8]
    mov r8, [rax+10h]
    call runtime_exception_raise
runtime_exception_entry ENDP

; @brief 标量访存在 AMD64 GUEST 完成后恢复本线程的 HOST 续行。
; @param RSP 当前 GUEST 栈，栈顶已写入原 GUEST PC。
context_access_complete PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    call common_thread_tls
    mov ecx, [context_record_offset]
    add rcx, rax
    xor edx, edx
    call context_switch
    nop
context_access_complete ENDP

; @brief 在 AMD64 GUEST 读取 1 字节，完成后经落点交回 HOST。
; @param RCX 待读取的真实 GUEST 地址。
; @param RDX 接收读取值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_READ context_guest_read_1, al, context_access_complete
; @brief 在 AMD64 GUEST 读取 2 字节，完成后经落点交回 HOST。
; @param RCX 待读取的真实 GUEST 地址。
; @param RDX 接收读取值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_READ context_guest_read_2, ax, context_access_complete
; @brief 在 AMD64 GUEST 读取 4 字节，完成后经落点交回 HOST。
; @param RCX 待读取的真实 GUEST 地址。
; @param RDX 接收读取值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_READ context_guest_read_4, eax, context_access_complete
; @brief 在 AMD64 GUEST 读取 8 字节，完成后经落点交回 HOST。
; @param RCX 待读取的真实 GUEST 地址。
; @param RDX 接收读取值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_READ context_guest_read_8, rax, context_access_complete
; @brief 在 AMD64 GUEST 写入 1 字节，完成后经落点交回 HOST。
; @param RCX 待写入的真实 GUEST 地址。
; @param RDX 提供写入值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_WRITE context_guest_write_1, al, context_access_complete
; @brief 在 AMD64 GUEST 写入 2 字节，完成后经落点交回 HOST。
; @param RCX 待写入的真实 GUEST 地址。
; @param RDX 提供写入值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_WRITE context_guest_write_2, ax, context_access_complete
; @brief 在 AMD64 GUEST 写入 4 字节，完成后经落点交回 HOST。
; @param RCX 待写入的真实 GUEST 地址。
; @param RDX 提供写入值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_WRITE context_guest_write_4, eax, context_access_complete
; @brief 在 AMD64 GUEST 写入 8 字节，完成后经落点交回 HOST。
; @param RCX 待写入的真实 GUEST 地址。
; @param RDX 提供写入值的 HOST 标量地址。
; @param R11 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_WRITE context_guest_write_8, rax, context_access_complete

EXTERN runtime_atomic_guest:PROC
PUBLIC context_atomic_call
; @brief 将原子访存参数按 Windows AMD64 ABI 传给 GUEST 中的 runtime_atomic_guest。
; @param RCX 指向 HOST 持有的五个参数字，依次为地址、宽度、比较值、新值、观察结果。
; @param RDX 原 GUEST PC，写入真实帧的返回槽。
context_atomic_call PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 30h
    mov rax, rcx
    mov rcx, [rax]
    mov rdx, [rax+8]
    mov r8, [rax+10h]
    mov r9, [rax+18h]
    mov r10, [rax+20h]
    mov [rsp+20h], r10
    call runtime_atomic_guest
context_atomic_call ENDP

PUBLIC context_atomic_cas_1, context_atomic_cas_2, context_atomic_cas_4, context_atomic_cas_8, context_atomic_cas_16
; @brief 对 GUEST 地址执行 1 字节原子比较交换，并写出交换前观察到的值。
; @param RCX 待原子操作的真实地址。
; @param RDX 指向比较值的缓冲区。
; @param R8 指向新值的缓冲区。
; @param R9 指向接收观察值的 16 字节缓冲区，未占用的高位写零。
context_atomic_cas_1 PROC
    mov al, [rdx]
    mov dl, [r8]
    lock cmpxchg BYTE PTR [rcx], dl
    movzx eax, al
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_1 ENDP
; @brief 对 GUEST 地址执行 2 字节原子比较交换，并写出交换前观察到的值。
; @param RCX 待原子操作的真实地址。
; @param RDX 指向比较值的缓冲区。
; @param R8 指向新值的缓冲区。
; @param R9 指向接收观察值的 16 字节缓冲区，未占用的高位写零。
context_atomic_cas_2 PROC
    mov ax, [rdx]
    mov dx, [r8]
    lock cmpxchg WORD PTR [rcx], dx
    movzx eax, ax
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_2 ENDP
; @brief 对 GUEST 地址执行 4 字节原子比较交换，并写出交换前观察到的值。
; @param RCX 待原子操作的真实地址。
; @param RDX 指向比较值的缓冲区。
; @param R8 指向新值的缓冲区。
; @param R9 指向接收观察值的 16 字节缓冲区，未占用的高位写零。
context_atomic_cas_4 PROC
    mov eax, [rdx]
    mov edx, [r8]
    lock cmpxchg DWORD PTR [rcx], edx
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_4 ENDP
; @brief 对 GUEST 地址执行 8 字节原子比较交换，并写出交换前观察到的值。
; @param RCX 待原子操作的真实地址。
; @param RDX 指向比较值的缓冲区。
; @param R8 指向新值的缓冲区。
; @param R9 指向接收观察值的 16 字节缓冲区，未占用的高位写零。
context_atomic_cas_8 PROC
    mov rax, [rdx]
    mov rdx, [r8]
    lock cmpxchg QWORD PTR [rcx], rdx
    mov [r9], rax
    mov QWORD PTR [r9+8], 0
    ret
context_atomic_cas_8 ENDP
; @brief 对 GUEST 地址执行 16 字节原子比较交换，并写出交换前观察到的值。
; @param RCX 待原子操作的真实地址。
; @param RDX 指向比较值的缓冲区。
; @param R8 指向新值的缓冲区。
; @param R9 指向接收观察值的 16 字节缓冲区。
context_atomic_cas_16 PROC FRAME
    push rbx
    .pushreg rbx
    .endprolog
    mov r10, rcx
    mov r11, r9
    mov rax, [rdx]
    mov rdx, [rdx+8]
    mov rbx, [r8]
    mov rcx, [r8+8]
    lock cmpxchg16b [r10]
    mov [r11], rax
    mov [r11+8], rdx
    pop rbx
    ret
context_atomic_cas_16 ENDP
END
