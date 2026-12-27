EXTERN wow64_x86_return:BYTE
EXTERN wow64_x86_return_context_enter_guest:BYTE
EXTERN wow64_x86_return_exception_deliver:BYTE
EXTERN wow64_amd64_bridge_registers:PROC
EXTERN wow64_amd64_c_specific_handler:QWORD
EXTERN wow64_amd64_chkstk:QWORD
EXTERN wow64_amd64_exception_raise:PROC
EXTERN wow64_amd64_context_return_host:PROC

INCLUDE context_capture_x64.inc
INCLUDE context_access_x64.inc

.code

; @brief 将一个固定原型形参从原 x86 参数区装入 AMD64 寄存器。
; @param arg_offset 相对于 R10 所持原 ESP 的字节偏移。
; @param arg_width 源形参占用的字节数，PE32 指针使用 4，完整地址或 64 位计数使用相邻两槽。
; @param reg64 完整 64 位形参使用的寄存器。
; @param reg32 32 位形参使用的寄存器，写入后高位清零。
FROM_X86 MACRO arg_offset:REQ, arg_width:REQ, reg64:REQ, reg32:REQ
    IF arg_width EQ 8
        mov reg64, [r10+arg_offset]
    ELSE
        mov reg32, [r10+arg_offset]
    ENDIF
ENDM

; @brief 生成 AMD64 落点，按实际 ABI 调用本机函数并沿原 x86 帧返回。
; @param entry_name 本机目标和所生成落点名的后缀。
; @param arg1 第一个 x86 参数的字节宽度，经 RCX 交付。
; @param arg2 第二个 x86 参数的字节宽度，经 RDX 交付。
; @param arg3 第三个 x86 参数的字节宽度，经 R8 交付。
; @param arg4 第四个 x86 参数的字节宽度，经 R9 交付。
; @param arg5 第五个 x86 参数的字节宽度，放入 AMD64 栈参数区。
; @param arg6 第六个 x86 参数的字节宽度，放入 AMD64 栈参数区。
; @param arg7 第七个 x86 参数的字节宽度，放入 AMD64 栈参数区。
; @param work_arg 非零时用此 AMD64 形参交付实际帧保存的 R13、R14、R15。
; @param return32 正常返回时进入的 x86 落点。
; @param result_bytes 为 8 时把 RAX 拆为原 x86 ABI 所用的 EDX:EAX。
AMD64_LANDING MACRO entry_name:REQ, arg1:=<0>, arg2:=<0>, arg3:=<0>, arg4:=<0>, \
                    arg5:=<0>, arg6:=<0>, arg7:=<0>, work_arg:=<0>, \
                    return32:=<wow64_x86_return>, result_bytes:=<0>
    EXTERN wow64_amd64_&entry_name:PROC
    PUBLIC wow64_amd64_landing_&entry_name
; @brief 以固定原型接收 x86 调用帧并交由生成宏准备本机 AMD64 调用。
; @param ECX 原 x86 调用时的 ESP，指向返回地址与参数槽。
wow64_amd64_landing_&entry_name PROC FRAME
    mov esp, ecx
    mov r10, rsp
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    IF work_arg
        sub rsp, 80
        mov [rsp+48], r13
        mov [rsp+56], r14
        mov [rsp+64], r15
    ELSEIF arg7
        sub rsp, 64
    ELSEIF arg5
        sub rsp, 48
    ELSE
        sub rsp, 32
    ENDIF
    IF arg5
        FROM_X86 (4+arg1+arg2+arg3+arg4), arg5, rax, eax
        mov [rsp+32], rax
    ENDIF
    IF arg6
        FROM_X86 (4+arg1+arg2+arg3+arg4+arg5), arg6, rax, eax
        mov [rsp+40], rax
    ENDIF
    IF arg7
        FROM_X86 (4+arg1+arg2+arg3+arg4+arg5+arg6), arg7, rax, eax
        mov [rsp+48], rax
    ENDIF
    IF arg1
        FROM_X86 4, arg1, rcx, ecx
    ENDIF
    IF arg2
        FROM_X86 (4+arg1), arg2, rdx, edx
    ENDIF
    IF arg3
        FROM_X86 (4+arg1+arg2), arg3, r8, r8d
    ENDIF
    IF arg4
        FROM_X86 (4+arg1+arg2+arg3), arg4, r9, r9d
    ENDIF
    IF work_arg EQ 4
        lea r9, [rsp+48]
    ELSEIF work_arg EQ 5
        lea rax, [rsp+48]
        mov [rsp+32], rax
    ELSEIF work_arg EQ 6
        lea rax, [rsp+48]
        mov [rsp+40], rax
    ENDIF
    call wow64_amd64_&entry_name
    IF result_bytes EQ 8
        mov rdx, rax
        shr rdx, 32
    ENDIF
    mov rsp, rbp
    pop rbp
    push 23h
    lea r11, [return32]
    push r11
    retfq
wow64_amd64_landing_&entry_name ENDP
ENDM

; @brief 初始化 PE32 所承载的 AMD64 运行时。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付TLS 环境槽偏移。
; @param RDX 调用本机入口时交付首次 NX 的 TLS CPU 偏移。
; @param R8 调用本机入口时交付首次 NX 的 TLS 现场标志偏移。
; @param R9 调用本机入口时交付GUEST 扩展状态掩码。
; @param [RSP+28h] 调用本机入口时交付AMD64 代码段描述输出。
; @param [RSP+30h] 调用本机入口时交付早期失败操作名称地址输出。
; @return NT 初始化状态。
AMD64_LANDING init, 4, 4, 4, 8, 4, 4
; @brief 查询当前进程的实际 AMD64 页面。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付查询地址。
; @param RDX 调用本机入口时交付系统页面信息输出。
; @return 实际 NT 查询状态。
AMD64_LANDING memory_query, 8, 4
; @brief 查询实际 AMD64 页面与其高表属性连续段。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付高地址起址。
; @param RDX 调用本机入口时交付系统页面信息输出。
; @param R8 调用本机入口时交付连续长度输出。
; @param R9 调用本机入口时交付受管归属输出。
; @param [RSP+28h] 调用本机入口时交付当前执行属性输出。
; @return 实际 NT 查询状态。
AMD64_LANDING memory_query_segment, 8, 4, 4, 4, 4
; @brief 申请当前进程高地址虚拟内存。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付请求及返回基址指针。
; @param RDX 调用本机入口时交付请求及返回长度指针。
; @param R8 调用本机入口时交付系统分配方式。
; @param R9 调用本机入口时交付新页面保护。
; @return 实际 NT 分配状态。
AMD64_LANDING memory_allocate, 4, 4, 4, 4
; @brief 修改当前进程真实虚拟内存页面保护。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付改权范围基址指针。
; @param RDX 调用本机入口时交付改权字节数指针。
; @param R8 调用本机入口时交付新保护标志。
; @param R9 调用本机入口时交付原保护输出。
; @return 实际 NT 改权状态。
AMD64_LANDING memory_protect, 4, 4, 4, 4
; @brief 撤销提交或释放当前进程的真实虚拟内存。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付实际范围基址指针。
; @param RDX 调用本机入口时交付实际范围字节数指针。
; @param R8 调用本机入口时交付系统释放方式。
; @return 实际 NT 释放状态。
AMD64_LANDING memory_free, 4, 4, 4
; @brief 请求 Windows 刷新本进程指令缓存。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付刷新起址。
; @param RDX 调用本机入口时交付刷新字节数。
; @return 实际 NT 刷新状态。
AMD64_LANDING memory_flush_instruction_cache, 8, 8
; @brief 从真实 AMD64 地址读回字节。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付真实读取地址。
; @param RDX 调用本机入口时交付结果缓冲。
; @param R8 调用本机入口时交付读取字节数。
AMD64_LANDING memory_read, 8, 4, 8
; @brief 向真实 AMD64 地址写入字节。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付真实写入地址。
; @param RDX 调用本机入口时交付源缓冲。
; @param R8 调用本机入口时交付写入字节数。
AMD64_LANDING memory_write, 8, 4, 8
; @brief 在 AMD64 SEH 帧中复制真实内存。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付真实访问起址。
; @param RDX 调用本机入口时交付读出或写入的缓冲。
; @param R8 调用本机入口时交付复制字节数。
; @param R9 调用本机入口时交付写入方向标志。
; @param [RSP+28h] 调用本机入口时交付临时页保护。
; @return 复制完成、复制异常或暂时无法开始的状态。
AMD64_LANDING memory_copy, 8, 4, 8, 4, 4
; @brief 在真实地址上完成 AMD64 原子比较交换。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付真实原子对象地址。
; @param RDX 调用本机入口时交付操作字节宽度。
; @param R8 调用本机入口时交付比较值指针。
; @param R9 调用本机入口时交付替换值指针。
; @param [RSP+28h] 调用本机入口时交付旧值输出。
AMD64_LANDING atomic_cmpxchg, 8, 4, 4, 4, 4
; @brief 从 PE32 HOST 安装 AMD64 GUEST 现场并继续其控制流。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付GUEST CPU 现场。
; @param RDX 调用本机入口时交付本线程的 TEB 视图。
; @param R8 调用本机入口时交付AMD64 环境槽。
; @param R9 调用本机入口时交付本次调用帧借用的 WoW64 工作寄存器地址。
AMD64_LANDING context_enter_guest, 4, 4, 4, , , , , 4, wow64_x86_return_context_enter_guest
; @brief 为 x86 GUEST 切出保存交回所需现场并安装 TEB64 错误值。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付GUEST CPU 现场。
; @param RDX 调用本机入口时交付本线程的 TEB 视图。
; @param R8 调用本机入口时交付AMD64 环境槽。
; @param R9 调用本机入口时交付x86 HOST 续行现场。
AMD64_LANDING context_start_x86, 4, 4, 4, 4
; @brief 在随后的 x86 NtContinue 前恢复 TEB64 环境并选取 x86 续行。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付AMD64 环境地址。
; @param RDX 调用本机入口时交付原 x86 现场。
; @param R8 调用本机入口时交付合成现场时的输出缓冲。
; @return 应交给 NtContinue 的 x86 CONTEXT 指针。
AMD64_LANDING context_prepare_x86_resume, 8, 4, 4
; @brief 借用当前原生往返关联的 GUEST CPU 现场。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付AMD64 配对环境地址。
; @return 活动往返的 CPU 现场指针，无往返时为空。
AMD64_LANDING context_cpu, 8
; @brief 使用真实 AMD64 GUEST 现场向 Windows 投递仿真异常。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付GUEST 故障现场。
; @param RDX 调用本机入口时交付本线程的 TEB 视图。
; @param R8 调用本机入口时交付AMD64 环境槽。
; @param R9 调用本机入口时交付Windows 异常记录。
; @param [RSP+28h] 调用本机入口时交付是否首次机会。
; @param [RSP+30h] 调用本机入口时交付本次调用帧借用的 WoW64 工作寄存器地址。
AMD64_LANDING exception_deliver, 4, 4, 4, 4, 4, , , 6, wow64_x86_return_exception_deliver
; @brief 在目标线程已暂停时安装 GUEST 现场及环境。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付目标线程句柄。
; @param RDX 调用本机入口时交付目标 TEB 视图。
; @param R8 调用本机入口时交付目标 AMD64 环境槽。
; @param R9 调用本机入口时交付目标真实 TEB32。
; @param [RSP+28h] 调用本机入口时交付GUEST 是否使用 AMD64 模式。
; @param [RSP+30h] 调用本机入口时交付逻辑 GUEST CPU。
; @param [RSP+38h] 调用本机入口时交付调试寄存器输入。
; @return 是否通过 AMD64 系统 CONTEXT 安装了 GUEST。
AMD64_LANDING context_suspend, 4, 4, 4, 4, 4, 4, 4
; @brief 在原系统 Resume 前恢复已暂停目标的 HOST 现场。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付目标线程句柄。
; @param RDX 调用本机入口时交付AMD64 配对环境地址。
; @param R8 调用本机入口时交付目标真实 TEB32。
; @return 是否通过 AMD64 系统 CONTEXT 恢复了 HOST。
AMD64_LANDING context_resume, 4, 8, 4
; @brief 按 TEB64 字节布局读取 GUEST 环境视图。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付当前 TEB 视图。
; @param RDX 调用本机入口时交付AMD64 环境槽。
; @param R8 调用本机入口时交付起始字节偏移。
; @param R9 调用本机入口时交付读取字节数。
; @return 低字节在前的读值，由 EDX:EAX 返回。
AMD64_LANDING context_teb_read, 4, 4, 4, 4, , , , , , 8
; @brief 按 TEB64 字节布局写入 GUEST 环境视图。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付当前 TEB 视图。
; @param RDX 调用本机入口时交付AMD64 环境槽。
; @param R8 调用本机入口时交付起始字节偏移。
; @param R9 调用本机入口时交付写入字节数。
; @param [RSP+28h] 调用本机入口时交付低位提供待写字节的标量值。
AMD64_LANDING context_teb_write, 4, 4, 4, 4, 8
; @brief 归还线程配对使用的 AMD64 环境及 HOST 现场。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付原 AMD64 配对环境地址。
AMD64_LANDING context_close, 8
; @brief 捕获 AMD64 已登记调用的观察参数和返回边界。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付调用点 GUEST CPU。
; @param RDX 调用本机入口时交付实际目标地址或服务号。
; @param R8 调用本机入口时交付是否使用 syscall ABI。
; @param R9 调用本机入口时交付syscall 原续行。
; @param [RSP+28h] 调用本机入口时交付返回观察数据的输出。
; @return handler 地址，由 EDX:EAX 返回，无 handler 时为零。
AMD64_LANDING api_capture, 4, 8, 4, 8, 4, , , , , 8
; @brief 格式化 AMD64 实参和实际返回结果。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付实际返回 CPU 现场。
; @param RDX 调用本机入口时交付借用的签名地址。
; @param R8 调用本机入口时交付入口保留的实参字节。
; @param R9 调用本机入口时交付间接返回对象地址。
; @return PE32 堆中返回日志的 UTF-8 文本指针。
AMD64_LANDING api_format, 4, 8, 4, 8
; @brief 为已撤 X 的 AMD64 syscall 原指令写入实际续行入口。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付原 syscall PC。
; @param RDX 调用本机入口时交付原后继指令 PC。
; @param R8 调用本机入口时交付可写机器码输出缓冲。
AMD64_LANDING api_syscall_write, 8, 8, 4
; @brief 登记实际生效的高地址受管范围。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付起始地址。
; @param RDX 调用本机入口时交付范围字节数。
; @param R8 调用本机入口时交付当前及分配时的执行属性。
AMD64_LANDING region_add, 8, 8, 4
; @brief 按实际分配结果登记高地址范围。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付实际分配起址。
; @param RDX 调用本机入口时交付实际分配字节数。
; @param R8 调用本机入口时交付系统分配方式。
; @param R9 调用本机入口时交付请求的执行属性。
AMD64_LANDING region_allocate, 8, 8, 4, 4
; @brief 更新高地址已登记块的当前执行属性。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付实际改权起址。
; @param RDX 调用本机入口时交付改权字节数。
; @param R8 调用本机入口时交付新的执行属性。
AMD64_LANDING region_protect, 8, 8, 4
; @brief 登记高表内用于跟踪真实可执行页的缺口。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付实际范围起址。
; @param RDX 调用本机入口时交付范围字节数。
; @param R8 调用本机入口时交付GUEST 执行属性。
; @param R9 调用本机入口时交付原生页面是否仍可执行。
AMD64_LANDING region_track, 8, 8, 4, 4
; @brief 撤销实际释放或取消映射的高表范围。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付实际释放起址。
; @param RDX 调用本机入口时交付实际释放字节数。
AMD64_LANDING region_remove, 8, 8
; @brief 按实际高地址查询单个受管块。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付查询地址。
; @param RDX 调用本机入口时交付命中时接收块属性的缓冲。
; @return 是否命中受管块。
AMD64_LANDING region_lookup, 8, 4
; @brief 查找高表内受管块或缺口的连续边界。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付查询起址。
; @param RDX 调用本机入口时交付范围的尾后地址上界。
; @param R8 调用本机入口时交付命中时接收块属性的缓冲。
; @param R9 调用本机入口时交付输出连续段尾后地址。
; @return 起址是否属于受管块。
AMD64_LANDING region_lookup_span, 8, 8, 4, 4
; @brief 取得可供 PE32 消费的受管范围副本。
; @param ECX 原 PE32 调用栈地址，供落点读取实参。
; @param RCX 调用本机入口时交付是否追加高表。
; @param RDX 调用本机入口时交付条目数输出。
; @return 由 PE32 调用者释放的数组。
AMD64_LANDING region_snapshot, 4, 4

; @brief 按目标 x86 形参宽度将 AMD64 寄存器值写到 cdecl 参数区。
; @param arg_offset 相对当前 RSP 的字节偏移。
; @param arg_width 写入参数槽的字节数，4 或 8。
; @param reg64 写入完整 64 位值的寄存器。
; @param reg32 写入 32 位值的寄存器。
TO_X86 MACRO arg_offset:REQ, arg_width:REQ, reg64:REQ, reg32:REQ
    IF arg_width EQ 8
        mov [rsp+arg_offset], reg64
    ELSE
        mov [rsp+arg_offset], reg32
    ENDIF
ENDM

; @brief 生成 AMD64 调用入口，保存浮点现场和展开可见的 XMM6/XMM7，为 PE32 被调方准备空 x87 栈和 cdecl 参数。
; @param entry_name 生成入口和 x86 落点的名称后缀。
; @param arg1 RCX 参数在 x86 cdecl 中的字节数，零表示没有对应参数。
; @param arg2 RDX 参数在 x86 cdecl 中的字节数。
; @param arg3 R8 参数在 x86 cdecl 中的字节数。
; @param arg4 R9 参数在 x86 cdecl 中的字节数。
; @param result_bytes 为 4 时在正常落点将 x86 EAX 结果零扩展至 RAX。
; @param first_work 非零时由 RCX 提供首次 NX 保存的 R13、R14、R15。
AMD64_TO_X86 MACRO entry_name:REQ, arg1:REQ, arg2:=<0>, arg3:=<0>, arg4:=<0>, result_bytes:=<0>, first_work:=<0>
    LOCAL bridge_ready
    EXTERN wow64_x86_landing_&entry_name:BYTE
    PUBLIC wow64_call_x86_&entry_name
; @brief 建立可展开的 AMD64 调用帧，把当前实际形参交给 x86 调用点。
; @param RCX,RDX,R8,R9 固定原型的 AMD64 寄存器参数，首次接入用 RCX 交付工作寄存器数组。
wow64_call_x86_&entry_name PROC FRAME
    push rbx
    .pushreg rbx
    push rbp
    .pushreg rbp
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    push r13
    .pushreg r13
    push r14
    .pushreg r14
    push r15
    .pushreg r15
    sub rsp, 608
    .allocstack 608
    fxsave64 [rsp+96]
    .savexmm128 xmm6, 352
    .savexmm128 xmm7, 368
    .endprolog
    fninit
    IF first_work
        mov rax, rcx
    ELSE
        IF arg1
            mov [rsp+64], rcx
        ENDIF
        IF arg2
            mov [rsp+72], rdx
        ENDIF
        IF arg3
            mov [rsp+80], r8
        ENDIF
        IF arg4
            mov [rsp+88], r9
        ENDIF
        call wow64_amd64_bridge_registers
        test rax, rax
        jz bridge_ready
    ENDIF
    mov r13, [rax]
    mov r14, [rax+8]
    mov r15, [rax+16]
bridge_ready:
    IF first_work EQ 0
        IF arg1
            mov rcx, [rsp+64]
        ENDIF
        IF arg2
            mov rdx, [rsp+72]
        ENDIF
        IF arg3
            mov r8, [rsp+80]
        ENDIF
        IF arg4
            mov r9, [rsp+88]
        ENDIF
    ENDIF
    IF arg1
        TO_X86 0, arg1, rcx, ecx
    ENDIF
    IF arg2
        TO_X86 arg1, arg2, rdx, edx
    ENDIF
    IF arg3
        TO_X86 (arg1+arg2), arg3, r8, r8d
    ENDIF
    IF arg4
        TO_X86 (arg1+arg2+arg3), arg4, r9, r9d
    ENDIF
    push 23h
    lea r11, [wow64_x86_landing_&entry_name]
    push r11
    retfq
    PUBLIC wow64_amd64_return_&entry_name
; @brief 从 x86 目标正常返回后恢复保留于实际调用帧的 AMD64 寄存器与浮点状态。
; @param RSP 指向此桥帧的参数及浮点保存区。
; @param EAX 有结果时传入的 PE32 值，窄返回按宏参数选择是否零扩展。
IFDEF WINUC_LLVM_ML
wow64_amd64_return_&entry_name:
ELSE
wow64_amd64_return_&entry_name::
ENDIF
    mov esp, esp
    IF result_bytes EQ 4
        mov eax, eax
    ENDIF
    fxrstor64 [rsp+96]
    add rsp, 608
    pop r15
    pop r14
    pop r13
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    ret
wow64_call_x86_&entry_name ENDP
ENDM

; @brief 从 PE32 后端堆申请缓冲。
; @param RCX 分配字节数。
; @return RAX 交付由 PE32 返回的值。PE32 分配基址。
AMD64_TO_X86 alloc, 8, , , , 4
; @brief 归还原 PE32 堆分配。
; @param RCX 分配基址。
AMD64_TO_X86 free, 4
; @brief 通过固定 x86 入口登记低表受管范围。
; @param RCX 低段实际起址。
; @param RDX 低段字节数。
; @param R8 低段的执行属性。
AMD64_TO_X86 low_add, 8, 8, 4
; @brief 将实际分配的低段交给 PE32 region 所有者。
; @param RCX 低段实际起址。
; @param RDX 低段字节数。
; @param R8 系统 MEM_* 分配标志。
; @param R9 要登记的执行属性。
AMD64_TO_X86 low_allocate, 8, 8, 4, 4
; @brief 在 PE32 低表更新已登记区间的当前执行属性。
; @param RCX 低段改权起址。
; @param RDX 改权字节数。
; @param R8 新的当前执行属性。
AMD64_TO_X86 low_protect, 8, 8, 4
; @brief 在 PE32 低表登记低段可执行缺口。
; @param RCX 低段实际起址。
; @param RDX 低段字节数。
; @param R8 用于登记的 GUEST 执行属性。
; @param R9 Windows 页面是否仍具原生执行权限。
AMD64_TO_X86 low_track, 8, 8, 4, 4
; @brief 通过固定 x86 入口撤销实际释放的低表范围。
; @param RCX 低段实际起址。
; @param RDX 撤销字节数。
AMD64_TO_X86 low_remove, 8, 8
; @brief 向 PE32 低表所有者取得可追加高表版本的范围副本。
; @param RCX 是否纳入本表高地址项，本构建请求低段时传零。
; @param RDX 为调用方预留的尾部条目数。
; @param R8 接收实际低表条目数的 PE32 可寻址指针。
; @return RAX 交付 PE32 所有者分配的数组地址，调用者用 common_free 归还。
AMD64_TO_X86 low_snapshot, 4, 8, 4, , 4
; @brief 进入 PE32 资源准备函数，接入首次受管 AMD64 NX 的线程。
; @param RCX 指向首次 NX 保存的 R13、R14、R15，供实际 x86 调用帧使用。
; @return RAX 交付由 PE32 返回的值。借用的 PE32 TEB 视图地址。
AMD64_TO_X86 first_thread_open, 0, , , , 4, 1
; @brief 在已安装的独立 HOST 栈上进入 PE32 线程入口。
AMD64_TO_X86 first_thread_entry, 0
; @brief 经 PE32 线程所有者为已暂停目标安装 GUEST 现场。
; @param RCX 已暂停的实际线程句柄。
AMD64_TO_X86 thread_suspend, 4
; @brief 经 PE32 线程所有者在原 Resume 前恢复目标 HOST 现场。
; @param RCX 仍处于暂停状态的目标线程句柄。
AMD64_TO_X86 thread_resume, 4
; @brief 向 PE32 真实线程记录查询其唯一 Uc。
; @param RCX 目标真实线程句柄。
; @return RAX 交付由 PE32 返回的值。借用的 Uc，未匹配时为空。
AMD64_TO_X86 thread_uc, 4, , , , 4
; @brief 从 PE32 Uc 导出目标 GUEST CPU 现场。
; @param RCX 目标线程 Uc。
; @param RDX GUEST CPU 现场输出。
; @param R8 可选的调试寄存器数组输出。
AMD64_TO_X86 thread_cpu_get, 4, 4, 4
; @brief 向 PE32 Uc 提交目标 GUEST CPU 现场。
; @param RCX 目标线程 Uc。
; @param RDX GUEST CPU 现场输入。
; @param R8 可选的调试寄存器数组输入。
AMD64_TO_X86 thread_cpu_set, 4, 4, 4
; @brief 让 PE32 内存资源所有者处理已经完成的真实释放。
; @param RCX 已经释放的起址。
; @param RDX 已经释放的字节数。
AMD64_TO_X86 memory_release, 8, 8
; @brief 向 PE32 缓存所有者发布指定范围失效。
; @param RCX 变更起址。
; @param RDX 变更字节数。
AMD64_TO_X86 cache_invalidate, 8, 8
; @brief 向 PE32 缓存所有者发布全量失效。
AMD64_TO_X86 cache_flush, 0
; @brief 用真实 NT 路径查找对应的 PE32 画像注册表目录。
; @param RCX PE32 可访问的路径指针。
; @return RAX 交付由 PE32 返回的值。画像的借用目录地址，未找到时为空。
AMD64_TO_X86 registry_find, 4, , , , 4
; @brief 请 PE32 画像为指定目录和名称生成注册表值。
; @param RCX 借用的画像目录。
; @param RDX PE32 可访问的值名称。
; @param R8 PE32 可访问的结果缓冲。
; @return RAX 交付由 PE32 返回的值。是否找到可生成的值。
AMD64_TO_X86 registry_value, 4, 4, 4, , 4

PUBLIC __C_specific_handler
; @brief 按 Windows AMD64 语言处理 ABI 转发至 ntdll 中已绑定的异常处理器。
; @param RCX 系统异常记录。
; @param RDX 正在处理的帧位置。
; @param R8 供处理器使用的系统 CONTEXT。
; @param R9 系统异常分派上下文。
; @return Windows 异常分派结果。
__C_specific_handler PROC
    jmp QWORD PTR [wow64_amd64_c_specific_handler]
__C_specific_handler ENDP

PUBLIC __chkstk
; @brief 沿 AMD64 编译器 ABI 转发栈页探测请求至 ntdll。
; @param RAX 待使用的栈空间字节数。
__chkstk PROC
    jmp QWORD PTR [wow64_amd64_chkstk]
__chkstk ENDP

; @brief 将当前 AMD64 HOST 调用帧的普通 ABI 续行保存到系统现场。
; @param RCX 接收续行的 AMD64 CONTEXT，保存返回地址、SP 和 ABI 相关寄存器。
CONTEXT_CAPTURE_X64 wow64_amd64_context_capture

PUBLIC wow64_amd64_land_host_x86
; @brief 在已安装 HOST 环境后进入原 x86 HOST 续行。
; @param RDX 原 x86 HOST 的续行 EIP，按选择子 23h 远返回。
wow64_amd64_land_host_x86 PROC
    push 23h
    push rdx
    retfq
wow64_amd64_land_host_x86 ENDP

PUBLIC wow64_amd64_exception_entry
; @brief 在 AMD64 GUEST 栈中保留原故障 PC，进入系统异常投递 C 函数。
; @param RCX 原生异常记录、故障 CONTEXT 及首次机会标记。
; @param RDX 原故障 PC，作为本帧的返回位置供系统处理。
; @param RSP 由 GUEST 现场预留返回地址槽的栈位置。
wow64_amd64_exception_entry PROC FRAME
    mov [rsp], rdx
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 32
    call wow64_amd64_exception_raise
wow64_amd64_exception_entry ENDP

; @brief 为真实 GUEST 内存操作建立可展开的 AMD64 调用帧。
; @param name 生成的 GUEST 入口符号。
; @param operation 消费普通 AMD64 ABI 实参的操作。
; @param stack_argument 非零时把 R10 作为第五个参数写入实际调用栈。
GUEST_MEMORY_CALL MACRO name:REQ, operation:REQ, stack_argument:=<0>
    EXTERN operation:PROC
    PUBLIC name
; @brief 使用原指令 PC 建立 GUEST 调用帧，原生操作正常返回后恢复 HOST。
; @param RCX,RDX,R8,R9 交给原生操作的前四个 AMD64 形参。
; @param R10 宏指定第五形参时交给操作的栈参数。
; @param R11 原 GUEST 指令 PC，用作本帧的返回位置。
name PROC FRAME
    mov [rsp], r11
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    IF stack_argument
        sub rsp, 30h
        mov [rsp+20h], r10
    ELSE
        sub rsp, 20h
    ENDIF
    call operation
    call wow64_amd64_context_return_host
name ENDP
ENDM

; @brief 在 AMD64 GUEST 环境执行一次原子比较交换，并在正常完成时恢复 HOST。
; @param RCX 真实被操作地址。
; @param RDX 操作字节宽度。
; @param R8 输入比较值指针。
; @param R9 输入替换值指针。
; @param R10 输出旧值的 HOST 缓冲指针。
; @param R11 原 GUEST 指令 PC，用作真实调用帧的返回位置。
GUEST_MEMORY_CALL wow64_amd64_guest_cmpxchg, wow64_amd64_atomic_cmpxchg, 1

; @brief 真实 GUEST 标量访问完成后建立 AMD64 调用帧并交回 HOST。
; @param RSP 指向原访问入口写好的 GUEST 返回位置，该处含原指令 PC。
wow64_amd64_guest_access_complete PROC FRAME
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    .endprolog
    and rsp, -16
    sub rsp, 20h
    call wow64_amd64_context_return_host
    nop
wow64_amd64_guest_access_complete ENDP

; @brief 在 AMD64 GUEST 环境原生读取 1 字节，正常完成后交回 HOST。
; @param RCX GUEST 读取地址。
; @param RDX HOST 输出缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_READ wow64_amd64_guest_read_1, al, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生读取 2 字节，正常完成后交回 HOST。
; @param RCX GUEST 读取地址。
; @param RDX HOST 输出缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_READ wow64_amd64_guest_read_2, ax, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生读取 4 字节，正常完成后交回 HOST。
; @param RCX GUEST 读取地址。
; @param RDX HOST 输出缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_READ wow64_amd64_guest_read_4, eax, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生读取 8 字节，正常完成后交回 HOST。
; @param RCX GUEST 读取地址。
; @param RDX HOST 输出缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_READ wow64_amd64_guest_read_8, rax, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生写入 1 字节，正常完成后交回 HOST。
; @param RCX GUEST 写入地址。
; @param RDX HOST 输入缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_WRITE wow64_amd64_guest_write_1, al, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生写入 2 字节，正常完成后交回 HOST。
; @param RCX GUEST 写入地址。
; @param RDX HOST 输入缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_WRITE wow64_amd64_guest_write_2, ax, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生写入 4 字节，正常完成后交回 HOST。
; @param RCX GUEST 写入地址。
; @param RDX HOST 输入缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_WRITE wow64_amd64_guest_write_4, eax, wow64_amd64_guest_access_complete
; @brief 在 AMD64 GUEST 环境原生写入 8 字节，正常完成后交回 HOST。
; @param RCX GUEST 写入地址。
; @param RDX HOST 输入缓冲。
; @param R11 原 GUEST 指令 PC。
GUEST_SCALAR_WRITE wow64_amd64_guest_write_8, rax, wow64_amd64_guest_access_complete

PUBLIC memcpy
; @brief 按 AMD64 C ABI 复制不重叠的字节区间。
; @param RCX 目标缓冲起址。
; @param RDX 源缓冲起址。
; @param R8 复制字节数。
; @return RAX 交付原目标指针。
memcpy PROC FRAME
    push rdi
    .pushreg rdi
    push rsi
    .pushreg rsi
    .endprolog
    mov rax, rcx
    mov rdi, rcx
    mov rsi, rdx
    mov rcx, r8
    rep movsb
    pop rsi
    pop rdi
    ret
memcpy ENDP

PUBLIC memset
; @brief 按 AMD64 C ABI 用同一个字节填充目标缓冲。
; @param RCX 目标缓冲起址。
; @param RDX 低八位为填充字节。
; @param R8 填充字节数。
; @return RAX 交付原目标指针。
memset PROC FRAME
    push rdi
    .pushreg rdi
    .endprolog
    mov rdi, rcx
    mov rcx, r8
    mov eax, edx
    rep stosb
    mov rax, rdi
    sub rax, r8
    pop rdi
    ret
memset ENDP

END
