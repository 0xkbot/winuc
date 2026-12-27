.686p
.model flat
IFNDEF WINUC_LLVM_ML
    OPTION DOTNAME
ENDIF

EXTERN _context_host_capture:PROC
EXTERN _runtime_host_tls_block:BYTE

.code

; @brief 编码一个宽度固定为立即数 32 位的 PUSH，供远返回消费。
; @param landing 低地址 PE32 映像中的目标落点。
PUSH_ADDRESS MACRO landing:REQ
    DB 68h
    DD landing
ENDM

; @brief 让生成的 cdecl 入口把原 ESP 交给 ECX，再按对应固定原型进入 AMD64 落点。
; @param entry_name 生成入口及其 AMD64 落点的名称后缀。
; @param host_offset 非零时为栈上 x86 HOST 现场指针的偏移，零用于普通调用。
X86_TO_AMD64 MACRO entry_name:REQ, host_offset:=<0>
    EXTERN _wow64_amd64_landing_&entry_name:BYTE
    PUBLIC _wow64_call_amd64_&entry_name
; @brief 从原 x86 调用帧发起固定原型的 AMD64 调用。
; @param ESP x86 返回地址与按原型排列的 cdecl 形参。
_wow64_call_amd64_&entry_name:
    IF host_offset
        ; The final argument names the host slot. A compatibility-mode NX
        ; can resume here through the saved x86 call frame.
        push DWORD PTR [esp+host_offset]
        call _context_host_capture
        add esp, 4
        test eax, eax
        jz _wow64_x86_return_&entry_name
    ENDIF
    mov ecx, esp
    push 33h
    PUSH_ADDRESS _wow64_amd64_landing_&entry_name
    retf
    IF host_offset
        PUBLIC _wow64_x86_return_&entry_name
; @brief 从同次 HOST 保存的 x86 调用帧完成远端续行并返回。
; @param ESP 原 cdecl 调用帧，host_offset 处取 HOST 现场，入口清除其标志。
_wow64_x86_return_&entry_name:
        mov eax, [esp+host_offset]
        mov DWORD PTR [eax], 0
        ret
    ENDIF
ENDM

; @brief 初始化 PE32 所承载的 AMD64 运行时。
; @param ESP 栈中按 cdecl 原型依次为TLS 环境槽偏移、首次 NX 的 TLS CPU 偏移、首次 NX 的 TLS 现场标志偏移、GUEST 扩展状态掩码、AMD64 代码段描述输出、早期失败操作名称地址输出。
; @return NT 初始化状态。
X86_TO_AMD64 init
; @brief 查询当前进程的实际 AMD64 页面。
; @param ESP 栈中按 cdecl 原型依次为查询地址、系统页面信息输出。
; @return 实际 NT 查询状态。
X86_TO_AMD64 memory_query
; @brief 查询实际 AMD64 页面与其高表属性连续段。
; @param ESP 栈中按 cdecl 原型依次为高地址起址、系统页面信息输出、连续长度输出、受管归属输出、当前执行属性输出。
; @return 实际 NT 查询状态。
X86_TO_AMD64 memory_query_segment
; @brief 申请当前进程高地址虚拟内存。
; @param ESP 栈中按 cdecl 原型依次为请求及返回基址指针、请求及返回长度指针、系统分配方式、新页面保护。
; @return 实际 NT 分配状态。
X86_TO_AMD64 memory_allocate
; @brief 修改当前进程真实虚拟内存页面保护。
; @param ESP 栈中按 cdecl 原型依次为改权范围基址指针、改权字节数指针、新保护标志、原保护输出。
; @return 实际 NT 改权状态。
X86_TO_AMD64 memory_protect
; @brief 撤销提交或释放当前进程的真实虚拟内存。
; @param ESP 栈中按 cdecl 原型依次为实际范围基址指针、实际范围字节数指针、系统释放方式。
; @return 实际 NT 释放状态。
X86_TO_AMD64 memory_free
; @brief 请求 Windows 刷新本进程指令缓存。
; @param ESP 栈中按 cdecl 原型依次为刷新起址、刷新字节数。
; @return 实际 NT 刷新状态。
X86_TO_AMD64 memory_flush_instruction_cache
; @brief 从真实 AMD64 地址读回字节。
; @param ESP 栈中按 cdecl 原型依次为真实读取地址、结果缓冲、读取字节数。
X86_TO_AMD64 memory_read
; @brief 向真实 AMD64 地址写入字节。
; @param ESP 栈中按 cdecl 原型依次为真实写入地址、源缓冲、写入字节数。
X86_TO_AMD64 memory_write
; @brief 在 AMD64 SEH 帧中复制真实内存。
; @param ESP 栈中按 cdecl 原型依次为真实访问起址、读出或写入的缓冲、复制字节数、写入方向标志、临时页保护。
; @return 复制完成、复制异常或暂时无法开始的状态。
X86_TO_AMD64 memory_copy
; @brief 在真实地址上完成 AMD64 原子比较交换。
; @param ESP 栈中按 cdecl 原型依次为真实原子对象地址、操作字节宽度、比较值指针、替换值指针、旧值输出。
X86_TO_AMD64 atomic_cmpxchg
; @brief 从 PE32 HOST 安装 AMD64 GUEST 现场并继续其控制流。
; @param ESP 栈中按 cdecl 原型依次为GUEST CPU 现场、本线程的 TEB 视图、AMD64 环境槽、x86 HOST 续行现场。
; @details 同时生成专用 x86 返回落点，从原 HOST 调用帧的最后一个现场参数恢复并继续。
X86_TO_AMD64 context_enter_guest, 16
; @brief 为 x86 GUEST 切出保存交回所需现场并安装 TEB64 错误值。
; @param ESP 栈中按 cdecl 原型依次为GUEST CPU 现场、本线程的 TEB 视图、AMD64 环境槽、x86 HOST 续行现场。
X86_TO_AMD64 context_start_x86
; @brief 在随后的 x86 NtContinue 前恢复 TEB64 环境并选取 x86 续行。
; @param ESP 栈中按 cdecl 原型依次为AMD64 环境地址、原 x86 现场、合成现场时的输出缓冲。
; @return 应交给 NtContinue 的 x86 CONTEXT 指针。
X86_TO_AMD64 context_prepare_x86_resume
; @brief 借用当前原生往返关联的 GUEST CPU 现场。
; @param ESP 栈中按 cdecl 原型依次为AMD64 配对环境地址。
; @return 活动往返的 CPU 现场指针，无往返时为空。
X86_TO_AMD64 context_cpu
; @brief 使用真实 AMD64 GUEST 现场向 Windows 投递仿真异常。
; @param ESP 栈中按 cdecl 原型依次为GUEST 故障现场、本线程的 TEB 视图、AMD64 环境槽、Windows 异常记录、是否首次机会、x86 HOST 续行现场。
; @details 同时生成专用 x86 返回落点，从原 HOST 调用帧的最后一个现场参数恢复并继续。
X86_TO_AMD64 exception_deliver, 24
; @brief 在目标线程已暂停时安装 GUEST 现场及环境。
; @param ESP 栈中按 cdecl 原型依次为目标线程句柄、目标 TEB 视图、目标 AMD64 环境槽、目标真实 TEB32、GUEST 是否使用 AMD64 模式、逻辑 GUEST CPU、调试寄存器输入。
; @return 是否通过 AMD64 系统 CONTEXT 安装了 GUEST。
X86_TO_AMD64 context_suspend
; @brief 在原系统 Resume 前恢复已暂停目标的 HOST 现场。
; @param ESP 栈中按 cdecl 原型依次为目标线程句柄、AMD64 配对环境地址、目标真实 TEB32。
; @return 是否通过 AMD64 系统 CONTEXT 恢复了 HOST。
X86_TO_AMD64 context_resume
; @brief 按 TEB64 字节布局读取 GUEST 环境视图。
; @param ESP 栈中按 cdecl 原型依次为当前 TEB 视图、AMD64 环境槽、起始字节偏移、读取字节数。
; @return 低字节在前的读值，由 EDX:EAX 返回。
X86_TO_AMD64 context_teb_read
; @brief 按 TEB64 字节布局写入 GUEST 环境视图。
; @param ESP 栈中按 cdecl 原型依次为当前 TEB 视图、AMD64 环境槽、起始字节偏移、写入字节数、低位提供待写字节的标量值。
X86_TO_AMD64 context_teb_write
; @brief 归还线程配对使用的 AMD64 环境及 HOST 现场。
; @param ESP 栈中按 cdecl 原型依次为原 AMD64 配对环境地址。
X86_TO_AMD64 context_close
; @brief 捕获 AMD64 已登记调用的观察参数和返回边界。
; @param ESP 栈中按 cdecl 原型依次为调用点 GUEST CPU、实际目标地址或服务号、是否使用 syscall ABI、syscall 原续行、返回观察数据的输出。
; @return handler 地址，由 EDX:EAX 返回，无 handler 时为零。
X86_TO_AMD64 api_capture
; @brief 格式化 AMD64 实参和实际返回结果。
; @param ESP 栈中按 cdecl 原型依次为实际返回 CPU 现场、借用的签名地址、入口保留的实参字节、间接返回对象地址。
; @return PE32 堆中返回日志的 UTF-8 文本指针。
X86_TO_AMD64 api_format
; @brief 为已撤 X 的 AMD64 syscall 原指令写入实际续行入口。
; @param ESP 栈中按 cdecl 原型依次为原 syscall PC、原后继指令 PC、可写机器码输出缓冲。
X86_TO_AMD64 api_syscall_write
; @brief 登记实际生效的高地址受管范围。
; @param ESP 栈中按 cdecl 原型依次为起始地址、范围字节数、当前及分配时的执行属性。
X86_TO_AMD64 region_add
; @brief 按实际分配结果登记高地址范围。
; @param ESP 栈中按 cdecl 原型依次为实际分配起址、实际分配字节数、系统分配方式、请求的执行属性。
X86_TO_AMD64 region_allocate
; @brief 更新高地址已登记块的当前执行属性。
; @param ESP 栈中按 cdecl 原型依次为实际改权起址、改权字节数、新的执行属性。
X86_TO_AMD64 region_protect
; @brief 登记高表内用于跟踪真实可执行页的缺口。
; @param ESP 栈中按 cdecl 原型依次为实际范围起址、范围字节数、GUEST 执行属性、原生页面是否仍可执行。
X86_TO_AMD64 region_track
; @brief 撤销实际释放或取消映射的高表范围。
; @param ESP 栈中按 cdecl 原型依次为实际释放起址、实际释放字节数。
X86_TO_AMD64 region_remove
; @brief 按实际高地址查询单个受管块。
; @param ESP 栈中按 cdecl 原型依次为查询地址、命中时接收块属性的缓冲。
; @return 是否命中受管块。
X86_TO_AMD64 region_lookup
; @brief 查找高表内受管块或缺口的连续边界。
; @param ESP 栈中按 cdecl 原型依次为查询起址、范围的尾后地址上界、命中时接收块属性的缓冲、输出连续段尾后地址。
; @return 起址是否属于受管块。
X86_TO_AMD64 region_lookup_span
; @brief 取得可供 PE32 消费的受管范围副本。
; @param ESP 栈中按 cdecl 原型依次为是否追加高表、条目数输出。
; @return 由 PE32 调用者释放的数组。
X86_TO_AMD64 region_snapshot

PUBLIC _wow64_x86_return
; @brief 普通 AMD64 固定入口返回 x86 后沿原调用帧执行 RET。
; @param ESP 指向原 x86 调用帧的返回地址。
; @param EAX 窄整数或指针结果。
; @param EDX:EAX 需要 64 位的整数结果。
_wow64_x86_return:
    ret

; @brief 用 AMD64 调用方准备的 cdecl 参数区调用 PE32 所有者，再远返回 AMD64。
; @param entry_name 生成落点与 AMD64 恢复入口的名称后缀。
; @param target 用既有 x86 ABI 调用的实际 PE32 目标。
X86_LANDING MACRO entry_name:REQ, target:REQ
    EXTERN _&target:PROC
    EXTERN _wow64_amd64_return_&entry_name:BYTE
    PUBLIC _wow64_x86_landing_&entry_name
; @brief 在 x86 模式调用同一端的实际 PE32 目标。
; @param ESP AMD64 入口按原型铺设的 cdecl 参数区。
_wow64_x86_landing_&entry_name:
    call _&target
    push 33h
    PUSH_ADDRESS _wow64_amd64_return_&entry_name
    retf
ENDM

; @brief 从 PE32 后端堆申请缓冲。
; @param ESP 已准备好的 cdecl 参数，依次为分配字节数。
; @return EAX 交付给 AMD64 续行。PE32 分配基址。
X86_LANDING alloc, common_alloc
; @brief 归还原 PE32 堆分配。
; @param ESP 已准备好的 cdecl 参数，依次为分配基址。
X86_LANDING free, common_free
; @brief 在 PE32 低表登记实际生效的受管范围。
; @param ESP 已准备好的 cdecl 参数，依次为范围起址、范围字节数、GUEST 执行属性。
X86_LANDING low_add, region_low_add
; @brief 在 PE32 低表登记实际分配范围。
; @param ESP 已准备好的 cdecl 参数，依次为实际分配起址、实际分配字节数、系统分配方式、GUEST 执行属性。
X86_LANDING low_allocate, region_low_allocate
; @brief 在 PE32 低表更新受管范围的当前执行属性。
; @param ESP 已准备好的 cdecl 参数，依次为实际改权起址、改权字节数、当前执行属性。
X86_LANDING low_protect, region_low_protect
; @brief 在 PE32 低表登记可执行缺口。
; @param ESP 已准备好的 cdecl 参数，依次为范围起址、范围字节数、GUEST 执行属性、原生页面当前是否可执行。
X86_LANDING low_track, region_low_track
; @brief 从 PE32 低表撤销已释放的范围。
; @param ESP 已准备好的 cdecl 参数，依次为实际释放起址、实际释放字节数。
X86_LANDING low_remove, region_low_remove
; @brief 由 PE32 所有者取得低表块副本，并为另一表预留尾部。
; @param ESP 已准备好的 cdecl 参数，依次为是否纳入本表的高地址项、额外预留的尾部条目数、低表条目数输出指针。
; @return EAX 交付给 AMD64 续行。由调用方使用 common_free 归还的数组。
X86_LANDING low_snapshot, region_table_snapshot
; @brief 进入 PE32 资源准备函数，接入首次受管 AMD64 NX 的线程。
; @param R13/R14/R15 首次 NX 为后续系统调用提供的工作值。
; @return EAX 交付给 AMD64 续行。借用的 PE32 TEB 视图地址。
X86_LANDING first_thread_open, context_wow64_first_thread_open
; @brief 在已安装的独立 HOST 栈上进入 PE32 线程入口。
X86_LANDING first_thread_entry, runtime_thread_entry
; @brief 经 PE32 线程所有者为已暂停目标安装 GUEST 现场。
; @param ESP 已准备好的 cdecl 参数，依次为已暂停的实际线程句柄。
X86_LANDING thread_suspend, wow64_x86_thread_suspend
; @brief 经 PE32 线程所有者在原 Resume 前恢复目标 HOST 现场。
; @param ESP 已准备好的 cdecl 参数，依次为仍处于暂停状态的目标线程句柄。
X86_LANDING thread_resume, wow64_x86_thread_resume
; @brief 向 PE32 真实线程记录查询其唯一 Uc。
; @param ESP 已准备好的 cdecl 参数，依次为目标真实线程句柄。
; @return EAX 交付给 AMD64 续行。借用的 Uc，未匹配时为空。
X86_LANDING thread_uc, wow64_x86_thread_uc
; @brief 从 PE32 Uc 导出目标 GUEST CPU 现场。
; @param ESP 已准备好的 cdecl 参数，依次为目标线程 Uc、GUEST CPU 现场输出、可选的调试寄存器数组输出。
X86_LANDING thread_cpu_get, wow64_x86_thread_cpu_get
; @brief 向 PE32 Uc 提交目标 GUEST CPU 现场。
; @param ESP 已准备好的 cdecl 参数，依次为目标线程 Uc、GUEST CPU 现场输入、可选的调试寄存器数组输入。
X86_LANDING thread_cpu_set, wow64_x86_thread_cpu_set
; @brief 让 PE32 内存资源所有者处理已经完成的真实释放。
; @param ESP 已准备好的 cdecl 参数，依次为已经释放的起址、已经释放的字节数。
X86_LANDING memory_release, memory_release
; @brief 向 PE32 缓存所有者发布指定范围失效。
; @param ESP 已准备好的 cdecl 参数，依次为变更起址、变更字节数。
X86_LANDING cache_invalidate, runtime_cache_invalidate
; @brief 向 PE32 缓存所有者发布全量失效。
X86_LANDING cache_flush, runtime_cache_flush
; @brief 用真实 NT 路径查找对应的 PE32 画像注册表目录。
; @param ESP 已准备好的 cdecl 参数，依次为PE32 可访问的路径指针。
; @return EAX 交付给 AMD64 续行。画像的借用目录地址，未找到时为空。
X86_LANDING registry_find, hardware_registry_find
; @brief 请 PE32 画像为指定目录和名称生成注册表值。
; @param ESP 已准备好的 cdecl 参数，依次为借用的画像目录、PE32 可访问的值名称、PE32 可访问的结果缓冲。
; @return EAX 交付给 AMD64 续行。是否找到可生成的值。
X86_LANDING registry_value, hardware_registry_value

.rdata SEGMENT DWORD READ 'CONST'
PUBLIC _wow64_tls_block_offset
IFDEF WINUC_LLVM_ML
    _wow64_tls_block_offset DD _runtime_host_tls_block@SECREL32
ELSE
    _wow64_tls_block_offset DD SECTIONREL _runtime_host_tls_block
ENDIF
.rdata ENDS

.w64pd$A SEGMENT DWORD READ 'CONST'
PUBLIC _wow64_functions_begin
_wow64_functions_begin:
.w64pd$A ENDS

.w64pd$Z SEGMENT DWORD READ 'CONST'
PUBLIC _wow64_functions_end
_wow64_functions_end:
.w64pd$Z ENDS

END
