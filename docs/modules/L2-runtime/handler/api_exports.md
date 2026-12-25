# 内置导出登记

> 所属：[handler 共同边界](handler.md)。

## 用途与登记接口

本页集中列出普通函数的内置导出登记候选及实际同原型入口的归属，并定义各实现文件通过宏在编译期静态登记 handler 与签名的方式。导出函数项、模块索引和期限由 [api](../api.md) 管理，具体策略由所属 handler 执行（见[实现索引](handler.md#实现索引)）。

普通函数的 handler 与签名由各实现文件按 DLL 模块以 `API_EXPORT_MODULE` / `API_EXPORT` 宏静态登记；直接系统调用以 `API_SYSCALL_MODULE` / `API_SYSCALL` 放入另一类注册节，复用同一结构布局及同 ABI 的生成签名。WMI / DXGI 的 COM 方法仍在 `api_init` 中主动取得。实际 ntdll 登记时，api 复用导出枚举按函数名匹配 syscall 定义，从真实入口解析编号并建立服务号索引，见[系统调用索引与登记](../api.md#系统调用索引与登记)。

两类静态表的 name/hook/signature 及顺序在构建期固定。DLL 装卸更新普通定义的 `function`，原函数调用从这里取得实际地址。syscall 登记以服务号关联 handler 的实际指令 ABI 入口及签名，`function` 保持初始 NULL。指令入口在实际 GUEST 帧中调用同一 handler 主体。执行时普通调用按地址匹配，直接门指令按实际 ABI 和完整服务号查询。

## 内置登记

下表是编译期静态登记清单。每个候选在对应 DLL 的静态 handler 表中有一项普通定义。模块装载时按名称匹配实际导出。转发解析成功后，目标已有直接 hook 时使用目标的绑定，否则实际目标可继承转发记录的 hook 与签名；同址别名共用最终绑定。Zw* 与 Nt* 同址时经实际地址命中同一导出函数项。解析范围见[导出解析](../../L1-common/pe.md#导出解析)和[地址查询](../api.md#方法绑定与地址查询)。

有具名签名的普通入口用 `API_EXPORT` 引用本原型生成的签名。SystemFunction033 用 `API_EXPORT_UNSIGNED` 登记入口，实际返回后只打印 API 名称。旧 msvcrt 的字面 `time` 别名直接填写同一 `api_export_define_t` 布局，名称仍为 `time`，入口及签名复用本构建真实的 `_time32` / `_time64` 项；完整声明和宽度依据见 [CRT 时间入口](time.md#接口与调用约束)。

线程创建 API 和 CRT 创建入口不建立仅为预登记服务的 HOOK。它们的实际调用、句柄、调度和生命周期交 Windows/CRT；名称、参数和返回值仍沿普通导出识别及通用日志路径处理。线程只有实际接入执行或首次 NX 时才取得后端资源。

GetModuleHandle 系列和资源查询沿 Windows 原流程消费主模块身份，不登记替代处理。模块路径查询只在请求指向样本模块时返回装载时保存的原文件完整路径，其余请求交原函数；对象范围、参数与输出规则见 [process 的主模块身份与原路径契约](process.md#初始化样本的主模块身份)。

| HOOK | 登记候选模块 | 未列入静态登记的入口 |
|---|---|---|
| VirtualAlloc、VirtualAllocEx、VirtualAllocExNuma（memory 分配） | kernel32、kernelbase | — |
| VirtualAlloc2、VirtualAllocFromApp、VirtualAlloc2FromApp（memory 分配） | kernelbase | kernel32 同名入口 |
| NtAllocateVirtualMemory、NtAllocateVirtualMemoryEx（memory 分配） | ntdll | — |
| VirtualProtect、VirtualProtectEx（memory 改权） | kernel32、kernelbase | — |
| VirtualProtectFromApp（memory 改权） | kernelbase | kernel32 同名入口 |
| NtProtectVirtualMemory（memory 改权） | ntdll | — |
| FlushInstructionCache（memory 指令缓存同步） | kernel32、kernelbase | — |
| NtFlushInstructionCache（memory 指令缓存同步，含 syscall） | ntdll | — |
| VirtualFree、VirtualFreeEx（memory 释放） | kernel32、kernelbase | — |
| NtFreeVirtualMemory（memory 释放） | ntdll | — |
| VirtualQuery、VirtualQueryEx（memory 基本查询） | kernel32、kernelbase | — |
| WriteProcessMemory（memory 跨进程写入归档） | kernel32、kernelbase | — |
| NtWriteVirtualMemory（memory 跨进程写入归档） | ntdll | — |
| NtQueryVirtualMemory（memory 基本查询） | ntdll | — |
| MapViewOfFile、MapViewOfFileEx、MapViewOfFileExNuma（memory 映射） | kernel32、kernelbase | — |
| MapViewOfFile3、MapViewOfFile3FromApp、MapViewOfFileNuma2（memory 映射） | kernelbase | kernel32 同名入口 |
| MapViewOfFileFromApp（memory 映射） | kernelbase | kernel32 同名入口 |
| NtMapViewOfSection、NtMapViewOfSectionEx（memory 映射） | ntdll | — |
| UnmapViewOfFile（memory 解除映射） | kernel32、kernelbase | — |
| UnmapViewOfFile2（memory 解除映射） | kernelbase | kernel32 同名入口 |
| UnmapViewOfFileEx（memory 解除映射） | kernelbase | kernel32 同名入口 |
| NtUnmapViewOfSection、NtUnmapViewOfSectionEx（memory 解除映射） | ntdll | — |
| RtlAddVectoredExceptionHandler（runtime：原调用后 VEH 链首维护） | ntdll | kernel32、kernelbase 的 AddVectoredExceptionHandler |
| SuspendThread、ResumeThread、GetThreadContext、SetThreadContext（thread 控制，见 [thread 接口](thread.md#线程接口)） | kernel32、kernelbase | CreateThread、CreateRemoteThread、CreateRemoteThreadEx 直接交 Windows；Wow64SuspendThread、Wow64GetThreadContext、Wow64SetThreadContext 不在 thread 契约内 |
| NtSuspendThread、NtResumeThread、NtGetContextThread、NtSetContextThread（thread 控制） | ntdll | NtCreateThreadEx 直接交 Windows |
| GetModuleFileNameA、GetModuleFileNameW（process 主模块身份，见 [process 初始化样本的主模块身份](process.md#初始化样本的主模块身份)） | kernel32、kernelbase | — |
| K32GetModuleFileNameExA、K32GetModuleFileNameExW（process 主模块身份） | kernel32、kernelbase | kernel32、kernelbase 的 `GetModuleFileNameExA/W`；同址别名按实际地址匹配 |
| GetModuleFileNameExA、GetModuleFileNameExW（process 主模块身份） | psapi | — |
| Sleep、SleepEx、GetTickCount、GetTickCount64、GetSystemTimeAsFileTime、GetSystemTimePreciseAsFileTime、GetSystemTime、GetLocalTime（time） | kernel32、kernelbase | — |
| QueryPerformanceCounter（time） | kernel32 | kernelbase 同名入口；QueryPerformanceFrequency 全部不登记（见 [time 接口](time.md#时间接口)） |
| RtlQueryPerformanceCounter（time） | ntdll | — |
| timeGetTime（time） | winmm、kernel32 | — |
| NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter（time） | ntdll | — |
| _time32、_time64、clock（time） | ucrtbase、msvcrt | ucrtbase 的 `time` |
| time（time） | msvcrt、kernelbase | — |
| _time64（time） | kernelbase | kernelbase 的 `_time32`、`clock` |
| IsDebuggerPresent、CheckRemoteDebuggerPresent（process 反调试） | kernel32、kernelbase | — |
| NtQueryInformationProcess（process 反调试） | ntdll | — |
| NtQuerySystemInformation（system 反调试与画像） | ntdll | RtlGetNativeSystemInformation；同址别名按实际地址匹配，画像范围见 [hardware](hardware/hardware.md#画像入口) |
| NtQuerySystemInformationEx（system 画像拓扑） | ntdll | — |
| PfxInitialize（system ANSI 前缀表初始化） | ntdll | — |
| EtwEventRegister、EtwEventUnregister（[system ETW 注册与注销](system.md#etw-注册和注销)） | ntdll | 固定 Wine 的 advapi32、kernelbase 转发使用实际地址绑定 |
| GetSystemInfo、GetNativeSystemInfo、GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetLogicalProcessorInformation、GetDiskFreeSpaceExW、GetDiskFreeSpaceExA、GetDiskFreeSpaceW、GetDiskFreeSpaceA、IsProcessorFeaturePresent（system / volume 画像） | kernel32、kernelbase | — |
| GetActiveProcessorCount、GetMaximumProcessorCount、GetActiveProcessorGroupCount、GetMaximumProcessorGroupCount、GetSystemCpuSetInformation（system）；GetProcessAffinityMask（process） | kernel32、kernelbase | — |
| GetLogicalProcessorInformationEx（system 画像拓扑） | kernelbase | kernel32 同名入口 |
| EnumDisplayDevicesW、EnumDisplayDevicesA（display 画像） | user32 | — |
| MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、MessageBoxTimeoutA/W、DialogBoxParamA/W、DialogBoxIndirectParamA/W（[ui](ui.md#ui-自动确认)） | user32 的实际直接导出 | 按实际导出解析 |
| SystemFunction033（[crypto](crypto.md#系统加密)） | advapi32、cryptsp 的实际导出 | 按实际转发/同址别名处理 |
| TaskDialog、TaskDialogIndirect（[ui](ui.md#ui-自动确认)） | comctl32 的实际直接导出 | 按实际导出解析 |
| RegQueryValueExA/W、RegGetValueA/W、RegEnumValueA/W（registry） | advapi32、kernelbase | — |
| NtQueryValueKey（registry） | ntdll | — |
| SetupDiGetDeviceRegistryPropertyA/W、SetupDiGetDevicePropertyW、SetupDiGetDeviceInstanceIdA/W（device） | setupapi | — |
| DeviceIoControl（device） | kernel32、kernelbase | — |
| NtDeviceIoControlFile（device）、NtQueryVolumeInformationFile（volume） | ntdll | — |

UI 与 crypto 行按实际装载模块导出登记；Timeout 原型与行为边界见 [UI](ui.md#ui-自动确认)。

### PE32 的 AMD64 NT 登记

PE32 的 AMD64 NT 干预使用上表已登记的 `Nt*` handler 清单与本进程 x64 ntdll 实际导出的交集。内存、线程、进程、系统信息、注册表、时间、设备和卷的原函数均按 AMD64 SDK 原型调用，沿用各主题的策略和成功消费边界。其它具名 `Nt*`、`Zw*` 导出继续进入普通地址观察。AMD64 `SYSCALL` 使用同一 ABI 的显式服务号登记，普通导出的自动签名关联只用于地址观察。

AMD64 处理单元使用相同的登记宏，以 AMD64 布局生成 `api_export_module_t` 和 `api_export_define_t`。`wow64_native_api_initialize` 从实际 x64 ntdll 导出建立普通和 syscall 索引，并回填普通定义的 `function`。同一个 NT 的普通入口与指令入口进入同一 AMD64 handler 主体，原地址从普通定义取得。PE32 所有者访问和调用准备分别见 [handler 主线角色](handler.md#主线角色)和[调用准备](../api.md#调用准备与日志)。

## 静态登记宏

实际同原型 handler 和登记定义归所属 API 主题。普通导出以 `API_EXPORT_MODULE` 交付 `API_EXPORT` 或 `API_EXPORT_UNSIGNED` 候选。需要调用原目标时，handler 使用所属 DLL 表的具名项读取 `function->target`。不同的实际地址分别登记各自的原目标，可以共用处理逻辑。名称来自导出标识符，具名签名按实际 ABI 引用。完整结构与宏声明见 [api](../api.md#函数项与静态登记接口)。

```c
enum { KERNEL32_VIRTUAL_ALLOC, KERNEL32_EXPORT_COUNT };
static api_export_define_t kernel32_exports[KERNEL32_EXPORT_COUNT] = {
    [KERNEL32_VIRTUAL_ALLOC] = API_EXPORT(VirtualAlloc, hook_kernel32_virtual_alloc),
};
API_EXPORT_MODULE(L"kernel32.dll", kernel32_exports);
```

### 同时干预普通 NT 调用和直接 syscall

同一主题的承载 ABI 和 PE32 内的 AMD64 处理单元展开同一份声明。每项给出具名编号、导出和签名名、同原型主体、完整形参表，以及 x86 机器字数和 AMD64 栈参数槽数。`API_NT_HANDLERS` 在每个实现单元生成本 ABI 的普通定义、从该定义读取原目标的原函数访问接口、指令 ABI 入口和 syscall 定义。实际 ABI 所需的专用处理仍在所属主题完成。 [共同宏定义](../api.md#函数项与静态登记接口)

```c
#define REGISTRY_NT_HANDLERS(X) \
    X(QUERY_VALUE_KEY, NtQueryValueKey, hook_ntdll_nt_query_value_key, \
      (HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, \
       ULONG length, PULONG returned), 6, 2)

API_NT_HANDLERS(REGISTRY_NT_HANDLERS);
```

`API_EXPORT` 与 `API_SYSCALL` 交付各自入口和签名。普通调用按地址命中主体，直接 syscall 按实际 ABI 的服务号命中指令入口，再进入同一 ABI 的主体。系统调用的参数适配归[指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。只登记 syscall 签名时使用 `API_SYSCALL_MODULE` 和零 hook。

```c
static api_export_define_t ntdll_syscalls[] = {
    API_SYSCALL(NtReadFile, 0),
};
API_SYSCALL_MODULE(L"ntdll.dll", ntdll_syscalls);
```

`NtReadFile` 示例由 Windows 执行原系统调用，实际返回时由 `call_return` 打印参数与结果。hook 或 signature 非空表达本模式的监控覆盖。未覆盖的 syscall 保持原服务号、寄存器、SP 及参数区交 Windows，签名仅供日志格式化。

每份普通与 syscall 业务登记按其实际 ABI 编译。承载 ABI 登记覆盖 PE32 的 x86 和 PE32+ 的 AMD64。PE32 另有[原生 AMD64 NT 登记](#pe32-的-amd64-nt-登记)。普通调用与 syscall 共用调用准备、`call_state_t` 和 `call_pending_t`。现场交接归 [context](../context.md)。

PE32 业务静态登记按承载 ABI 使用本映像的原生指针和地址槽，名称、handler、签名及表指针均为32位，沿 PE32 链接与装载重定位保存。具体布局见[函数项与静态登记接口](../api.md#函数项与静态登记接口)。

### COM 方法

所属主题用方法清单描述接口、方法成员、日志名称和 handler。`api_init` 按实际 COM 接口取得方法地址，主题使用同一清单填写方法项并调用 `api_methods_record`。WMI 和 DXGI 的实际对象取得、方法索引和引用归还见[方法绑定](../api.md#方法绑定与地址查询)。

## 失败边界

静态登记只描述候选。模块装载通知在实际装载后匹配名称，零 RVA 和未解析的转发项没有可供安装 hook 的实际地址。线程创建 API、CRT 创建入口、GetModuleHandle 系列与资源查询、本进程退出与子进程入口不登记 HOOK，其请求的结果与错误值沿 Windows/CRT 原调用返回。

显式具名签名引用的未声明符号或静态绑定的 ABI 类型不符属于编译期错误；这不同于运行期函数项允许 signature 为空，后者不阻止调用执行，也不取消已绑定 handler 的既定干预。模块登记及初始化的实际失败边界归 [api](../api.md#注册与填表)。

## handler 指令 ABI 入口模板

`HANDLER_INSTRUCTION_ENTRY` 只在各具体 handler 的实现单元编译期展开；它不建立运行期公共 ABI 接口。`parameters` 是实际主体的完整形参表，`x86_slots` 是实际 x86 机器参数字数，64 位按值参数须计两个 4 字节字；`x64_stack_slots` 是前四个实际参数位置之后的固定栈槽数。每项布局由具体 API 原型明确给出，不从日志签名推导。汇编 `.rept` 在汇编期展开固定的取参与栈参数指令，不是执行期解释器。

x86 展开按 `runtime_host_tls_t`、`runtime_thread_record_t` 与 `uc_engine` 的本机布局读取本次指令事件，`offsetof` 为该入口汇编的立即数。AMD64 展开直接使用 RCX 交付的原续行。真实 CALL/RET、原 SP 与 flags 恢复及 Windows 展开规则见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。宏定义归 `api.h`。

```c
/* A concrete NT instruction entry, expanded at compile time in its handler TU.
 * parameters is the exact business prototype; x86_slots counts machine words,
 * and x64_stack_slots counts the fixed stack arguments after R10/RDX/R8/R9.
 * Only the current instruction fact is read.  The ordinary return slot and all
 * ABI argument storage belong to this GUEST frame, not to an execution queue.
 * AMD64 takes the original SYSCALL continuation from RCX.
 * x86 reads the original continuation and gate from the runtime/Uc layout. */
#define HANDLER_ASM_STRING_INNER(value) #value
#define HANDLER_ASM_STRING(value) HANDLER_ASM_STRING_INNER(value)
#if defined(_WIN64)
#define HANDLER_INSTRUCTION_ENTRY(name, body, parameters, x86_slots, x64_stack_slots) \
    static __attribute__((used, naked)) NTSTATUS NTAPI name parameters \
    { \
        __asm__ volatile( \
            "pushfq\n" \
            ".seh_proc " #name "_frame\n" #name "_frame:\n" \
            "pushq %%rbp\n.seh_pushreg %%rbp\n" \
            "movq %%rsp, %%rbp\n.seh_setframe %%rbp, 0\n.seh_endprologue\n" \
            "andq $-16, %%rsp\n" \
            "subq $((40 + 8 * " HANDLER_ASM_STRING(x64_stack_slots) " + 15) & -16), %%rsp\n" \
            "movq 8(%%rbp), %%rax\nmovq %%rax, -8(%%rbp)\n" \
            "movq %%rcx, 8(%%rbp)\n" \
            ".set .Lhandler_arg%=, 0\n" \
            ".rept " HANDLER_ASM_STRING(x64_stack_slots) "\n" \
            "movq (56 + 8 * .Lhandler_arg%=)(%%rbp), %%rax\n" \
            "movq %%rax, (32 + 8 * .Lhandler_arg%=)(%%rsp)\n" \
            ".set .Lhandler_arg%=, .Lhandler_arg%= + 1\n.endr\n" \
            "movq %%r10, %%rcx\ncld\n" \
            "call %c[target]\n" \
            "movq 8(%%rbp), %%rcx\nmovq -8(%%rbp), %%r11\n" \
            "leaq 0(%%rbp), %%rsp\npopq %%rbp\n.seh_endproc\n" \
            ".seh_proc " #name "_flags\n" #name "_flags:\n" \
            "pushq %%r11\n.seh_stackalloc 8\n.seh_endprologue\npopfq\n.seh_endproc\nret\n" \
            : : [target] "i"(body)); \
    }
#else
#define HANDLER_INSTRUCTION_ENTRY(name, body, parameters, x86_slots, x64_stack_slots) \
    static __attribute__((used, naked)) NTSTATUS NTAPI name parameters \
    { \
        __asm__ volatile( \
            "pushfl\npushl %%ebp\nmovl %%esp, %%ebp\n" \
            "andl $-16, %%esp\n" \
            "subl $((4 * " HANDLER_ASM_STRING(x86_slots) " + 31) & -16), %%esp\n" \
            "movl %%edx, -4(%%ebp)\nmovl 4(%%ebp), %%eax\nmovl %%eax, -8(%%ebp)\ncld\ncall %c[tls]\n" \
            "movl %c[uc](%%eax), %%eax\n" \
            "movl %c[next](%%eax), %%ecx\nmovl %%ecx, 4(%%ebp)\n" \
            "cmpl $%c[sysenter], %c[gate](%%eax)\nmovl -4(%%ebp), %%eax\n" \
            "jne .Lhandler_area%=\naddl $8, %%eax\n.Lhandler_area%=:\n" \
            ".set .Lhandler_arg%=, 0\n" \
            ".rept " HANDLER_ASM_STRING(x86_slots) "\n" \
            "movl (4 * .Lhandler_arg%=)(%%eax), %%ecx\n" \
            "movl %%ecx, (4 * .Lhandler_arg%=)(%%esp)\n" \
            ".set .Lhandler_arg%=, .Lhandler_arg%= + 1\n.endr\n" \
            "call %c[target]\nmovl -8(%%ebp), %%ecx\nmovl %%ebp, %%esp\npopl %%ebp\npushl %%ecx\npopfl\nretl\n" \
            : : [tls] "i"(common_thread_tls), [target] "i"(body), \
                [uc] "i"(offsetof(runtime_host_tls_t, record.runtime_thread_uc)), \
                [next] "i"(offsetof(uc_engine, win_exit.syscall.next_pc)), \
                [gate] "i"(offsetof(uc_engine, win_exit.syscall.gate)), \
                [sysenter] "i"(RUNTIME_GATE_SYSENTER)); \
    }
#endif
```
