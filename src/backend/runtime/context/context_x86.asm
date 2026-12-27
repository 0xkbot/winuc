.686p
.xmm
.model flat
EXTERN _context_host_offset:DWORD
EXTERN _context_record_offset:DWORD
EXTERN _common_thread_tls:PROC
EXTERN _context_switch:PROC
EXTERN _context_first_landing:PROC

; @brief 生成保存 x86 HOST ABI 续行的入口，供原 GUEST 交回时恢复。
; @param entry 生成的入口符号。
CONTEXT_CAPTURE_X86 MACRO entry:REQ
PUBLIC entry
; @brief 从 x86 HOST 调用帧保存 ABI 续行至系统 CONTEXT。
; @param [ESP+4] 输出 CONTEXT 指针。保存的 PC 和 SP 指向本次调用返回后的续行。
; @return 捕获时 EAX 仍为现场槽地址。经现场恢复时 EAX 为零，由固定 WoW64 入口区分两条路径。
entry PROC
    mov eax, [esp+4]
    mov DWORD PTR [eax], 10027h
    mov [eax+9ch], edi
    mov [eax+0a0h], esi
    mov [eax+0a4h], ebx
    mov [eax+0a8h], edx
    mov [eax+0ach], ecx
    ; The fixed WoW64 GUEST entries distinguish capture (EAX = slot) from resume (EAX = 0).
    mov DWORD PTR [eax+0b0h], 0
    mov [eax+0b4h], ebp
    mov edx, [esp]
    mov [eax+0b8h], edx
    lea edx, [esp+4]
    mov [eax+0c4h], edx
    pushfd
    pop edx
    and edx, 0fffffeffh
    mov [eax+0c0h], edx
    xor edx, edx
    mov dx, cs
    mov [eax+0bch], edx
    mov dx, ss
    mov [eax+0c8h], edx
    mov dx, ds
    mov [eax+98h], edx
    mov dx, es
    mov [eax+94h], edx
    mov dx, fs
    mov [eax+90h], edx
    mov dx, gs
    mov [eax+8ch], edx
    sub esp, 528
    and esp, -16
    fxsave [esp]
    mov esi, esp
    lea edi, [eax+0cch]
    mov ecx, 128
    cld
    rep movsd
    mov esp, [eax+0c4h]
    sub esp, 4
    mov esi, [eax+0a0h]
    mov edi, [eax+9ch]
    ret
entry ENDP
ENDM

.code
CONTEXT_CAPTURE_X86 _context_host_capture

PUBLIC _context_landing
; @brief 从系统恢复的 x86 GUEST NX 落点交回 HOST。没有可用 HOST 续行时进入首次线程接入。
; @param ESP 系统安装的 GUEST 栈。落点重对齐栈后调用当前线程的交接入口。
_context_landing PROC
    and esp, -16
    call _common_thread_tls
    test eax, eax
    jz first_landing
    mov ecx, [_context_host_offset]
    mov edx, [eax+ecx]
    cmp DWORD PTR [edx], 0
    je first_landing
    mov ecx, [_context_record_offset]
    lea eax, [eax+ecx]
    push 0
    push eax
    call _context_switch
first_landing:
    call _context_first_landing
_context_landing ENDP

EXTERN _runtime_exception_raise:PROC
PUBLIC @runtime_exception_entry@8
; @brief 在实际 x86 GUEST 栈上建立原型匹配的异常投递调用帧，然后调用 runtime_exception_raise。
; @param ECX HOST 调用帧存活期间借用的三个参数字，依次为异常记录、故障现场、FirstChance。
; @param EDX 被投递故障的原 GUEST PC，写入帧的返回槽供 Windows 展开。
@runtime_exception_entry@8 PROC
    mov [esp], edx
    push DWORD PTR [ecx+8]
    push DWORD PTR [ecx+4]
    push DWORD PTR [ecx]
    call _runtime_exception_raise
@runtime_exception_entry@8 ENDP

; @brief 标量访存在 x86 GUEST 完成后恢复本线程的 HOST 续行。
; @param ESP 当前 GUEST 栈，栈顶已写入原 GUEST PC。
_context_access_complete PROC
    and esp, -16
    call _common_thread_tls
    add eax, [_context_record_offset]
    sub esp, 8
    push 0
    push eax
    call _context_switch
_context_access_complete ENDP

; @brief 生成在 x86 GUEST 中完成一次真实标量访存的入口，成功后跳至当前线程 HOST 交回。
; @param name 生成的入口符号。
; @param operation 执行标量载入和存储的指令。
; @param scratch 暂存值的寄存器，宽度与标量一致。
; @param dest 目标寄存器名，读时为 EDX，写时为 EAX。
; @param source 来源寄存器名，读时为 EAX，写时为 EDX。
; @param EAX GUEST 目标地址。
; @param EDX 存活 HOST 帧中的标量地址。
; @param ECX 原 GUEST PC，写入栈顶供系统在实际访存故障时展开。
GUEST_SCALAR_X86 MACRO name:REQ, operation:REQ, scratch:REQ, dest:REQ, source:REQ
PUBLIC name
; @brief 以宏指定宽度在 GUEST 栈上执行真实标量访存。
; @param EAX GUEST 地址。
; @param EDX HOST 标量地址。
; @param ECX 原 GUEST PC。
name PROC
    mov [esp], ecx
    operation scratch, [source]
    operation [dest], scratch
    jmp _context_access_complete
name ENDP
ENDM

; @brief 在 x86 GUEST 读取 1 字节，完成后经落点交回 HOST。
; @param EAX 待读取的真实 GUEST 地址。
; @param EDX 接收读取值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_read_1, mov, cl, edx, eax
; @brief 在 x86 GUEST 读取 2 字节，完成后经落点交回 HOST。
; @param EAX 待读取的真实 GUEST 地址。
; @param EDX 接收读取值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_read_2, mov, cx, edx, eax
; @brief 在 x86 GUEST 读取 4 字节，完成后经落点交回 HOST。
; @param EAX 待读取的真实 GUEST 地址。
; @param EDX 接收读取值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_read_4, mov, ecx, edx, eax
; @brief 在 x86 GUEST 读取 8 字节，完成后经落点交回 HOST。
; @param EAX 待读取的真实 GUEST 地址。
; @param EDX 接收读取值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_read_8, movq, xmm0, edx, eax
; @brief 在 x86 GUEST 写入 1 字节，完成后经落点交回 HOST。
; @param EAX 待写入的真实 GUEST 地址。
; @param EDX 提供写入值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_write_1, mov, cl, eax, edx
; @brief 在 x86 GUEST 写入 2 字节，完成后经落点交回 HOST。
; @param EAX 待写入的真实 GUEST 地址。
; @param EDX 提供写入值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_write_2, mov, cx, eax, edx
; @brief 在 x86 GUEST 写入 4 字节，完成后经落点交回 HOST。
; @param EAX 待写入的真实 GUEST 地址。
; @param EDX 提供写入值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_write_4, mov, ecx, eax, edx
; @brief 在 x86 GUEST 写入 8 字节，完成后经落点交回 HOST。
; @param EAX 待写入的真实 GUEST 地址。
; @param EDX 提供写入值的 HOST 标量地址。
; @param ECX 写入返回槽的原 GUEST PC，供真实异常展开。
GUEST_SCALAR_X86 _context_guest_write_8, movq, xmm0, eax, edx

EXTERN _runtime_atomic_guest:PROC
PUBLIC @context_atomic_call@8
; @brief 将原子访存的机器字参数按实际 x86 ABI 推入 GUEST 栈，再调用 runtime_atomic_guest。
; @param ECX 指向 HOST 持有的五个参数字，依次为地址、宽度、比较值、新值、观察结果。
; @param EDX 原 GUEST PC，写入真实帧的返回槽。
@context_atomic_call@8 PROC
    mov [esp], edx
    push DWORD PTR [ecx+16]
    push DWORD PTR [ecx+12]
    push DWORD PTR [ecx+8]
    push DWORD PTR [ecx+4]
    push DWORD PTR [ecx+0]
    call _runtime_atomic_guest
@context_atomic_call@8 ENDP

PUBLIC _context_atomic_cas_1, _context_atomic_cas_2, _context_atomic_cas_4, _context_atomic_cas_8
; @brief 对 GUEST 地址执行 1 字节原子比较交换，并写出交换前观察到的值。
; @param [ESP+4] 入口栈中待原子操作的真实地址。
; @param [ESP+8] 入口栈中比较值的缓冲区指针。
; @param [ESP+12] 入口栈中新值的缓冲区指针。
; @param [ESP+16] 入口栈中接收观察值的 16 字节缓冲区，未占用的高位写零。
_context_atomic_cas_1 PROC
    push edi
    mov edx, [esp+8]
    mov ecx, [esp+12]
    mov al, [ecx]
    mov ecx, [esp+16]
    mov cl, [ecx]
    lock cmpxchg BYTE PTR [edx], cl
    movzx eax, al
    jmp cas_observed
_context_atomic_cas_1 ENDP
; @brief 对 GUEST 地址执行 2 字节原子比较交换，并写出交换前观察到的值。
; @param [ESP+4] 入口栈中待原子操作的真实地址。
; @param [ESP+8] 入口栈中比较值的缓冲区指针。
; @param [ESP+12] 入口栈中新值的缓冲区指针。
; @param [ESP+16] 入口栈中接收观察值的 16 字节缓冲区，未占用的高位写零。
_context_atomic_cas_2 PROC
    push edi
    mov edx, [esp+8]
    mov ecx, [esp+12]
    mov ax, [ecx]
    mov ecx, [esp+16]
    mov cx, [ecx]
    lock cmpxchg WORD PTR [edx], cx
    movzx eax, ax
    jmp cas_observed
_context_atomic_cas_2 ENDP
; @brief 对 GUEST 地址执行 4 字节原子比较交换，并写出交换前观察到的值。
; @param [ESP+4] 入口栈中待原子操作的真实地址。
; @param [ESP+8] 入口栈中比较值的缓冲区指针。
; @param [ESP+12] 入口栈中新值的缓冲区指针。
; @param [ESP+16] 入口栈中接收观察值的 16 字节缓冲区，未占用的高位写零。
_context_atomic_cas_4 PROC
    push edi
    mov edx, [esp+8]
    mov ecx, [esp+12]
    mov eax, [ecx]
    mov ecx, [esp+16]
    mov ecx, [ecx]
    lock cmpxchg DWORD PTR [edx], ecx
_context_atomic_cas_4 ENDP
cas_observed:
    mov edi, [esp+20]
    mov [edi], eax
    mov DWORD PTR [edi+4], 0
    mov DWORD PTR [edi+8], 0
    mov DWORD PTR [edi+12], 0
    pop edi
    ret
; @brief 对 GUEST 地址执行 8 字节原子比较交换，并写出交换前观察到的值。
; @param [ESP+4] 入口栈中待原子操作的真实地址。
; @param [ESP+8] 入口栈中比较值的缓冲区指针。
; @param [ESP+12] 入口栈中新值的缓冲区指针。
; @param [ESP+16] 入口栈中接收观察值的 16 字节缓冲区，未占用的高位写零。
_context_atomic_cas_8 PROC
    push ebx
    push esi
    push edi
    mov esi, [esp+16]
    mov ecx, [esp+20]
    mov eax, [ecx]
    mov edx, [ecx+4]
    mov ecx, [esp+24]
    mov ebx, [ecx]
    mov ecx, [ecx+4]
    lock cmpxchg8b QWORD PTR [esi]
    mov edi, [esp+28]
    mov [edi], eax
    mov [edi+4], edx
    mov DWORD PTR [edi+8], 0
    mov DWORD PTR [edi+12], 0
    pop edi
    pop esi
    pop ebx
    ret
_context_atomic_cas_8 ENDP
END
