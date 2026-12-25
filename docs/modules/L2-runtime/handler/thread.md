# 线程控制

> 所属：[handler 共同边界](handler.md)。

## 用途

本页定义 runtime 内 handler 模块的 thread 主题：Suspend 先调用原 Windows 入口，成功后将目标真实线程的 HOST CONTEXT 保存到目标 context 的唯一 HOST 槽，再安装 Uc 表示的 GUEST 执行上下文；Resume 先从同一槽恢复 HOST 执行上下文，再调用原 Windows 入口。保存、安装及恢复覆盖硬件调试寄存器。GetThreadContext / SetThreadContext 及其 NT 入口按线程对象身份取得目标唯一 Uc，读写其中的 GUEST 逻辑 CPU。两者操作的对象不同。RtlAddVectoredExceptionHandler 在真实注册成功后维护后端 VEH 链首。线程创建、句柄、APC、线程池、计时器、等待和 TLS/FLS 沿 Windows 原 API 执行。

### 登记 API

| 入口 | 登记 |
|---|---|
| SuspendThread、ResumeThread、GetThreadContext、SetThreadContext | kernel32、kernelbase 同原型 handler |
| NtSuspendThread、NtResumeThread、NtGetContextThread、NtSetContextThread | ntdll 同原型 handler 及同名 API_SYSCALL 登记。PE32 的 AMD64 路径使用本进程原生 ntdll 的独立登记，实际函数入口和指令入口调用同一 AMD64 主体 |
| RtlAddVectoredExceptionHandler | ntdll 原调用后的 VEH 链首维护；AddVectoredExceptionHandler 不登记，RemoveVectoredExceptionHandler 与 VCH 交 Windows |

完整登记清单见 [api_exports 的内置登记](api_exports.md#内置登记)。

### 主线中的位置

handler 在 api 分发后的 GUEST 真实调用帧中执行，按[共同功能链路](handler.md#功能链路图)完成本次调用。目标线程与唯一 Uc 的身份关系、线程登记与回收、后端 TLS 定位和首次线程接入归 runtime 线程模块：[线程身份索引](../thread.md#线程身份索引)、[线程登记与回收](../thread.md#线程登记与回收)、[线程资源与身份公共声明](../thread.md#线程资源与身份公共声明)、[后端 TLS 定位](../thread.md#后端-tls-定位)与[首次线程接入与资源回收](../thread.md#首次线程接入与资源回收)。本页消费同一记录及配对环境，不另建线程身份或 Uc。

### 线程职责

依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) 要求先暂停目标才取得有效上下文；[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) 明确运行中 Set 的结果不可预测。

调用时机、同步、上下文的具体使用及对象生命周期属于样本，包括目标正在原生 Windows 调用中时的 Get/Set。后端负责正确保存、安装和恢复交接现场，不承诺让原生在途现场与 Uc 逐指令同步；同条件下真实 Windows 已存在的不确定行为不作为后端缺陷，也不增加预检、等待、协作挂起或补救。调用方先按普通原生调用路径恢复自己的 GUEST 现场、独立栈和环境，再进入 handler；目标句柄关联 Windows 的真实线程对象。目标在仿真时执行的是 HOST 后端及 Unicorn，样本的寄存器则由该目标唯一 Uc 保存。Windows 暂停前者，不会自行把它转换成后者。

下文分开描述调用方执行环境、目标真实线程上下文与目标 Uc 逻辑 CPU。调用方的 GUEST 环境只用于正确执行这次样本 API；目标线程保留自己的配对现场、栈及线程环境。HOST/GUEST 是同一真实线程的两套执行上下文，GUEST 就是该线程 Uc 所仿真的样本线程。目标关联与权限结果的职责见[线程身份索引](../thread.md#线程身份索引)，不把调用方本线程的 TLS 借用当作目标上下文。

目标正在 HOST 中执行 Unicorn 时，Suspend handler 先调用原 Suspend。失败直接返回原结果；成功后从目标唯一 Uc 取得 GUEST 数值现场，交给 `context_switch`。context 将已暂停目标的真实 HOST CONTEXT 写入目标配对的唯一 HOST 槽，并把即时 HOST 非 TLS 环境保存到目标既有 context 字段，再按实际 ABI 安装 GUEST。HOST 保存和 GUEST 安装均覆盖各自实际需要的寄存器组，包括硬件调试寄存器。目标保持系统挂起，handler 完成交接后返回原结果。

Resume handler 以空 CPU 参数调用 `context_switch`，从同一槽恢复暂停前的 HOST CONTEXT（包括硬件调试寄存器）和 HOST 环境，再调用原 Resume。GUEST 的系统安装输入由 Suspend 调用帧持有，Resume 按此次实际安装的 TEB64 字段处理环境并消费原 HOST 槽。Windows 实际恢复线程后，目标继续 HOST 中的后端和 Unicorn 执行，由同一 Uc 推进 GUEST。Get/Set 对 Uc 的修改留在逻辑 CPU 中，由后续样本执行消费；Resume 不将暂停时安装的 GUEST 现场反向导入 Uc，也不把样本 PC 当作 HOST 的恢复 PC。

Suspend/Resume 与普通 HOST/GUEST 交接共用同一[上下文切换](../context.md#线程上下文切换)。普通 HOST 切出按实际 ABI 保存，Suspend 后为恢复被中断指令保存易失寄存器、浮点、XSTATE 及调试组。PE32 目标的 HOST 和待安装的 GUEST 都为 x86 时，使用 PE32 的 `host_context`。任一端采用 AMD64 SDK 安装时，原真实现场保存在同一配对的 AMD64 环境所持的本机槽。原 HOST 以兼容 CS 执行时，Resume 使用原生 SDK 安装实际采集的兼容 CS 现场，恢复被 AMD64 GUEST 替换的真实控制流。同一次暂停与 Resume 消费同一份 HOST 现场。目标的同步、调用顺序及在途原生调用中的使用属于样本。尚无 Uc 的线程沿原 Windows Suspend/Resume 执行。

handler 经 `runtime_thread_find` 借用目标 TLS 内嵌记录。context 由记录地址定位目标配对环境，并使用配对时保存的 TEB 地址和自有身份句柄完成实际 ABI 的现场交接。现场存储由目标 context 按实际 SDK 布局取得，由配对生命周期持有。身份锁保护身份链查询，现场采集、目标环境访问及系统安装均在锁外。见 [暂停目标的现场交接接口](../context.md#暂停目标的现场交接接口)。

挂起计数、调度和实际暂停/恢复结果归 [SuspendThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-suspendthread) 与 [ResumeThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-resumethread)。handler 沿原接口交付结果，不根据次数维护另一套暂停、重装或回收流程。

Get/SetContext handler 保留本次绑定的原函数调用，原请求的句柄权限和参数错误由该调用处理。原函数失败时直接返回其 BOOL/错误值或 NTSTATUS，不执行后续 Uc 读写及输出覆盖；成功后才按目标身份关联唯一 Uc，执行本页的逻辑 CPU 干预。身份匹配的用途是将成功调用关联到样本 CPU，不承担权限判断，也不需要增加权限查询或参数预查。

### 线程范围之外

不模拟系统调度、完整子进程环境或真实远程注入。APC、线程池、计时器、等待和 TLS/FLS 的原始入口、通知、同步及资源继续交 Windows 管理。公开 `emu_start`、`run` 停止或返回只影响当前 Uc，其他真实线程继续运行。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind[Ex]、线程退出及终止沿真实原帧进入 Windows。仿真故障与 TLS 收尾分别见[异常交接](../exception.md)和 [TLS 处理器](../../L3-loader/image.md#静态-tls-与真实线程通知)。

## 类型与接口

### 实际同原型 API 入口

```c
/* src/backend/runtime/handler/thread.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 普通入口从所属静态定义的 function 取得导出函数项，再取其 target；定义项的 function 在模块装载匹配时回填、卸载时清除。
 * Suspend 先调用原入口，成功后采集目标 HOST CONTEXT 存入 context 唯一槽，再安装 GUEST 并保持挂起；
 * Resume 先从同一槽恢复 HOST CONTEXT，再调用原入口；保存、安装及恢复覆盖硬件调试组。
 * 非 CPU 环境使用目标既有 context 字段，与普通交接共用同一 HOST CPU 存储。
 * Get/Set 保留原调用；原调用失败直接返回原错误，成功后再定位 Uc 并执行逻辑 CPU 干预。
 * Get/Set 的 Uc 转换和请求组读写位于索引锁外；不读写目标 HOST 执行上下文。
 * 样本维持线程同步和生命周期；不预检挂起状态、不建协作挂起计数或待应用请求。
 * Get/Set 的自定义任务读写 Uc 虚拟 Dr0–Dr7，不额外安装硬件，不在仿真中触发硬件断点；
 * 原 Set 保留其系统行为；Resume 恢复已保存 HOST 调试现场，不让这次 GUEST 写入遗留到 HOST。
 * 普通 context_switch 的 GUEST 安装不含调试组，NX 导入不覆盖虚拟调试寄存器；
 * Suspend 对已暂停目标的 GUEST 安装包含调试组，不受普通续行安装的范围限制。
 * 外部CONTEXT载荷的实际访问失败按接口返回；内部Uc错误不在该异常边界内。
 */
static PVOID NTAPI hook_ntdll_rtl_add_veh(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);
static DWORD WINAPI hook_kernel32_suspend_thread(HANDLE thread);
static DWORD WINAPI hook_kernel32_resume_thread(HANDLE thread);
static DWORD WINAPI hook_kernelbase_suspend_thread(HANDLE thread);
static DWORD WINAPI hook_kernelbase_resume_thread(HANDLE thread);
static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count);
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count);
static BOOL WINAPI hook_kernel32_get_thread_context(HANDLE thread, CONTEXT *context);
static BOOL WINAPI hook_kernel32_set_thread_context(HANDLE thread, const CONTEXT *context);
static BOOL WINAPI hook_kernelbase_get_thread_context(HANDLE thread, CONTEXT *context);
static BOOL WINAPI hook_kernelbase_set_thread_context(HANDLE thread, const CONTEXT *context);
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context);
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context);
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI thread_nt_suspend_thread_instruction(HANDLE thread, PULONG previous_count);
static __attribute__((used, naked)) NTSTATUS NTAPI thread_nt_resume_thread_instruction(HANDLE thread, PULONG previous_count);
static __attribute__((used, naked)) NTSTATUS NTAPI thread_nt_get_context_thread_instruction(HANDLE thread, PCONTEXT context);
static __attribute__((used, naked)) NTSTATUS NTAPI thread_nt_set_context_thread_instruction(HANDLE thread, PCONTEXT context);
```

本文件的实际模板登记明确给出主体、形参及两个 ABI 的固定机器槽布局：

```c
HANDLER_INSTRUCTION_ENTRY(thread_nt_suspend_thread_instruction,
    hook_ntdll_nt_suspend_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_resume_thread_instruction,
    hook_ntdll_nt_resume_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_get_context_thread_instruction,
    hook_ntdll_nt_get_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)
HANDLER_INSTRUCTION_ENTRY(thread_nt_set_context_thread_instruction,
    hook_ntdll_nt_set_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)
```

上述普通入口与同名 NT 服务监控由 `thread.c` 登记；共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### Get/Set 转换的内部声明

Get/Set handler 先执行本次绑定的原 Windows 目标；原调用失败时按原接口返回，成功后调用一次 runtime_thread_find 定位目标记录，再读取其唯一 Uc 槽。未配对或尚无 Uc 时返回原结果；已有 Uc 时在本次帧内完成请求组转换和提交，不再调用第二次原函数，也不另设“已处理”结果层。GetXStateFeaturesMask、LocateXStateFeature、SetXStateFeaturesMask 和 CopyContext / RtlCopyContext 在实际转换位置直接调用；本次附加转换产生的 NT 结果由 Win32 入口直接用 RtlNtStatusToDosError 和 SetLastError 消费，原函数失败不经过该转换。

FXSAVE 与 x86 FLOATING_SAVE_AREA 的实际语义转换统一归 [context](../context.md#x87-系统格式转换接口) 的 context_fx_to_fnsave / context_fnsave_to_fx，handler 不复制同一算法。这些私有函数只供本次真实 Get/Set handler 调用；请求组选择、NTSTATUS 返回及 Win32 错误转换均遵守本页定义。

```c
/* x86 CONTEXT 的实际访问位于局部 SEH 内，实际 AV/分页失败转为 NTSTATUS。
 * ContextFlags以volatile读取一次，保留该字段访问的异步故障边界；其余请求组由RtlCopyContext复制。
 * 内部Uc访问和系统调用均在外；不要求memcpy独立被调帧或禁止内建展开。 */
static NTSTATUS guest_context_flags(const CONTEXT * context, DWORD * flags);
static NTSTATUS guest_context_copy(CONTEXT * guest, CONTEXT * local,
    DWORD flags, bool output);
```

两条 AMD64 路径使用 `handler/thread_context_amd64.h` 处理样本 CONTEXT 的请求组。浮点组复制成功后显式搬运顶层 `MxCsr`，让导出和合入使用同一实际值。Get 只用 Uc 覆盖六项虚拟调试寄存器，保留原调用交付的分支记录等系统字段。Set 保留目标 Uc 的 FS 和 GS 基址。自定义操作成功时交付原调用结果。外部 CONTEXT 的读取和写入仍在本次 handler 的 SEH 边界内。

AMD64 Get 在原调用成功后建立只含基础组的本次临时现场。`RtlCopyContext` 只复制这些组。样本 CONTEXT 若已由系统交付有效 AVX，使用本 ABI 的 ntdll 接口定位该组件，直接写入 Uc 的 YMM 高半部。样本 CONTEXT 的 XSTATE 布局、有效掩码、压缩掩码和其他扩展组件仍为原 Get 结果。系统返回的有效掩码表示输出状态，输入请求可能已在调用中被覆盖。对于系统未交付有效 AVX 的结果，保留其初始化状态。参考 [GetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getxstatefeaturesmask)。

```c
typedef NTSTATUS (NTAPI *thread_copy_context_t)(PCONTEXT, ULONG, PCONTEXT);
#if !defined(WINUC_WOW64_NATIVE)
struct _CONTEXT_EX;
NTSYSAPI DWORD64 NTAPI RtlGetExtendedFeaturesMask(struct _CONTEXT_EX *context);
NTSYSAPI void * NTAPI RtlLocateExtendedFeature(struct _CONTEXT_EX *context,
    ULONG feature, PULONG length);
#endif
static inline NTSTATUS thread_context_flags_amd64(
    const CONTEXT *context, DWORD *flags);
/* Get 借用 output 的 AVX 数值至返回，Set 的 output 为 NULL。
 * debug 仅在 Get 请求调试组时指向六个寄存器，否则传 NULL。 */
static inline NTSTATUS thread_context_copy_amd64(
    thread_copy_context_t copy_context, CONTEXT *destination, CONTEXT *source,
    DWORD flags, const uint64_t *debug, const runtime_cpu_state_t *output);
```

### 函数指针声明（thread.c）

```c
typedef NTSTATUS(NTAPI *nt_context_t)(HANDLE, CONTEXT *);
```

```c
/* thread_api.h，线程 handler 与签名生成器共同使用的真实系统原型。 */
NTSYSAPI NTSTATUS NTAPI NtSuspendThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtResumeThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtGetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI NTSTATUS NTAPI NtSetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG first,
    PVECTORED_EXCEPTION_HANDLER handler);
```

### PE32 的 AMD64 NT 入口

`wow64/handler/thread.c` 按 AMD64 SDK 编译四个 NT 主体及同名的指令入口。Suspend 在原调用成功后将线程句柄交给 PE32 的配对所有者，Resume 在原调用前交付同一句柄。配对所有者在已有目标 Uc 时，按[暂停目标的现场交接接口](../context.md#暂停目标的现场交接接口)保存或恢复实际 HOST。

Get/Set 先把原线程句柄和原 AMD64 CONTEXT 交给本进程的原生 ntdll。原调用成功后查询目标唯一 Uc，临时数值现场和最多六个虚拟调试寄存器通过固定原型读写。AMD64 handler 直接在本帧解释完整的 AMD64 CONTEXT 地址和 SDK 请求组。Get 按请求覆盖 Uc 现场和虚拟 DR0、DR1、DR2、DR3、DR6、DR7，保留原调用交付的分支记录字段。Set 合入请求组时保留目标 FS 和 GS 的基址。读取 ContextFlags、复制请求组和写入样本调试字段沿本帧的访问异常边界处理。

```c
/* wow64/handler/thread.c，AMD64 原生 ntdll 调用均从普通定义取实际地址。 */
typedef NTSTATUS (NTAPI *nt_suspend_resume_t)(HANDLE, PULONG);
typedef NTSTATUS (NTAPI *nt_context_t)(HANDLE, PCONTEXT);

static NTSTATUS NTAPI hook_ntdll_nt_suspend_thread(HANDLE thread, PULONG previous_count);
static NTSTATUS NTAPI hook_ntdll_nt_resume_thread(HANDLE thread, PULONG previous_count);
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context);
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context);
static NTSTATUS thread_context(void *uc, CONTEXT *guest, bool output);

HANDLER_INSTRUCTION_ENTRY(wow64_nt_suspend_thread_instruction,
    hook_ntdll_nt_suspend_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(wow64_nt_resume_thread_instruction,
    hook_ntdll_nt_resume_thread, (HANDLE thread, PULONG previous_count), 2, 0)
HANDLER_INSTRUCTION_ENTRY(wow64_nt_get_context_thread_instruction,
    hook_ntdll_nt_get_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)
HANDLER_INSTRUCTION_ENTRY(wow64_nt_set_context_thread_instruction,
    hook_ntdll_nt_set_context_thread, (HANDLE thread, PCONTEXT context), 2, 0)

/* wow64/native.h，固定 ABI 调用借用当前 GUEST 帧及目标 Uc。
 * uc 是 PE32 所有者的借用指针，仅由该所有者解引用。
 * debug 指向六项 DR0/1/2/3/6/7；空指针表示本次不消费调试组。 */
void wow64_x86_thread_suspend(HANDLE thread);
void wow64_x86_thread_resume(HANDLE thread);
void *wow64_x86_thread_uc(HANDLE thread);
void wow64_x86_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug);
void wow64_x86_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug);
```

## 执行流程

### 线程函数控制流交接图

Get/Set 在本次 GUEST handler 的真实调用帧中调用原目标。原调用承担本次真实请求的系统行为。其成功返回后，handler 按线程对象身份取得目标唯一 Uc，再读取或提交逻辑寄存器，并转换本次系统 CONTEXT。自定义 CPU 任务在 GUEST 执行。PE32 的 AMD64 入口通过固定 ABI 调用 PE32 所有者访问唯一 Uc，两端的 SDK 现场分别在其实际调用点解释。调用方样本负责目标线程的同步及资源寿命。

```mermaid
flowchart TD
    API["GUEST：真实 Get/Set handler"] --> ORIGINAL["沿实际 ABI 调用本次绑定的原 Windows 目标"]
    ORIGINAL --> SUCCESS{"原调用成功？"}
    SUCCESS -->|否| ERROR["直接返回原 BOOL/错误值或 NTSTATUS<br/>不提交 Uc，不覆盖结果"]
    SUCCESS -->|是| LOOKUP["runtime_thread_find(handle)<br/>借用目标记录，读取唯一 Uc 槽"]
    LOOKUP --> FOUND{"已配对且记录有 Uc？"}
    FOUND -->|否| WINDOWS["沿原接口返回原调用结果"]
    FOUND -->|Get| GET["普通读取 Uc CPU 与虚拟 DR<br/>转换本次 CONTEXT，按请求组输出"]
    FOUND -->|Set| SET["读取本次 Uc 输入，合入 CONTEXT 请求组<br/>直接提交同一 Uc CPU 与虚拟 DR"]
    GET --> RETURN["沿原 GUEST handler 返回实际结果"]
    SET --> RETURN
```

线程创建沿原 Windows 流程执行，显式 Suspend/Resume 由本模块在原调用两侧完成上述目标现场处理；公开 Uc 停止仍不自动挂起其它真实线程。Get/Set 的消费对象始终是目标唯一 Uc 的逻辑 CPU。

### 控制流操作时序

下图以目标在 HOST 中执行 Unicorn 的受管线程为例；各 API 的后续调用由样本安排，挂起计数和真实恢复由 Windows 决定。

```mermaid
sequenceDiagram
    participant S as 样本调用方（GUEST）
    participant H as 同原型 handler
    participant V as 目标 Uc：GUEST 逻辑 CPU
    participant R as 目标 context 唯一 HOST 槽
    participant T as 目标真实线程
    participant W as Windows
    S->>H: SuspendThread / NtSuspendThread
    H->>W: 原 Suspend
    W-->>H: 原始计数或失败
    alt 原 Suspend 失败
        H-->>S: 返回原失败结果，不改写目标上下文
    else 原 Suspend 成功
        H->>T: 采集已暂停目标的真实 HOST CONTEXT
        H->>R: 保存 HOST CONTEXT（含硬件调试组）
        Note over H,T: 非 CPU 环境保存到目标既有 context 字段
        H->>V: 导出 Uc 表示的 GUEST 执行上下文
        H->>T: 安装 GUEST 现场（含调试组）及环境，保持系统挂起
        H-->>S: 返回原结果
    end
    S->>H: GetThreadContext
    H->>W: 本次绑定的原 Get
    W-->>H: 原结果、输出及错误
    alt 原 Get 失败
        H-->>S: 返回原失败结果及错误
    else 原 Get 成功
        H->>V: 读取 GUEST 逻辑寄存器
        H-->>S: 按请求组写出 CONTEXT
    end
    S->>H: SetThreadContext
    H->>W: 本次绑定的原 Set
    W-->>H: 原结果及错误
    alt 原 Set 失败
        H-->>S: 返回原失败结果及错误，不提交 Uc
    else 原 Set 成功
        H->>V: 合入请求组并直接写入逻辑 CPU
        H-->>S: 本次写入结果
    end
    S->>H: ResumeThread / NtResumeThread
    H->>R: 读取保存的 HOST CONTEXT
    H->>T: 恢复 HOST 现场（含硬件调试组）及环境
    Note over H,V: 保留 Set 对 Uc 的修改，不回灌旧 GUEST 安装现场
    H->>W: 原 Resume
    W-->>H: 原始计数或失败
    H-->>S: 返回原结果
    Note over T,W: Windows 实际恢复后，目标继续 HOST 中的 Unicorn 执行
```

以下 Get/Set 自定义任务都以原调用成功为前提。Get 在调用栈上使用临时 CONTEXT，从目标虚拟 CPU 导出 GPR、PC、EFlags、x87/SSE、AVX 和虚拟调试寄存器，再按 guest 请求的寄存器组写出。Set 从同一虚拟 CPU 取得未请求的组，把本次 guest 请求的组复制到临时 CONTEXT，并在本次 handler 返回前直接写回目标 Uc。局部寄存器组选择只用于本次复制，不存入线程或实例；后端不在后台发布现场，也不等到未来执行边界再合并。

x86 Set 依照[系统现场合入规则](../context.md#现场导出导入与-host-续行捕获)更新所选通用寄存器的低 32 位，保留目标 Uc 中对应的高 32 位。x86 的浮点权威格式为 FXSAVE：Get 的 FLOATING_POINT 请求转换为 FNSAVE，Set 仅选择 FLOATING_POINT 时将 x87 合入现有 FXSAVE，同时选择 EXTENDED_REGISTERS 时以后者为准。x64 顶层 MxCsr 随 FP 寄存器组一并处理。AVX 组件定位和复制使用系统 CONTEXT/XSTATE 布局，规则归 [context](../context.md#系统布局与复制)。Get/Set 的自定义任务读写目标 Uc 的虚拟 Dr0/1/2/3/6/7，不另做硬件安装、不触发仿真硬件断点；原 Set 的实际系统行为保留，暂停交接中的调试组保存、安装与恢复按上图执行。

### 线程的原生 x64 后端入口

原生 x64 后端的 NtCreateThreadEx 直接执行原 Windows 调用；NtGetContextThread、NtSetContextThread 的 handler 使用真实 AMD64 原型。原生 x64 后端的 NtSuspendThread / NtResumeThread 使用实际 AMD64 原型，沿相同的先暂停、保存 HOST 再安装 GUEST，先恢复 HOST 后调用 Resume 的时序执行；原型不改变目标上下文交接职责，也不把调用方的 GUEST 环境恢复等同于目标线程转换。受管 Get/Set 通过当前帧固定布局 CPU/虚拟调试寄存器临时值访问唯一 Uc 状态，不缓存 Get/Set 的临时 CONTEXT；Suspend 保存的 HOST 系统现场归目标 context 唯一槽，按实际目标格式采集和恢复。

原生 64 位调用帧先调用对应原目标，失败原样返回。成功后的自定义转换以[系统现场接口](../context.md#系统布局与复制)建立临时 AMD64 系统布局，共用 runtime 的 CPU 字段映射。Get 按[转换入口](#getset-转换的内部声明)分别写出基础组和系统已交付的有效 AVX。Set 先从 Uc 建立完整临时现场，再由 RtlCopyContext 合入请求组，转换后在本次 handler 返回前写回同一 Uc。

### VEH 链首维护

受监控的 RtlAddVectoredExceptionHandler 在真实注册成功且 First 非零后，由本次 ABI 的真实调用帧直接触发[所属链的链首维护](../context.md#veh-链维护)。原注册失败或 First 为零时直接返回原结果。PE32 的 x86 链由 `context_veh.c` 登记和维护，AMD64 VEH 由 AMD64 context 初始化登记。该链的调用监控范围以 [内置登记](api_exports.md#内置登记)为准。

AddVectoredExceptionHandler 的真实登记和我方 NX 链首维护由 runtime 的同原型入口完成，RemoveVectoredExceptionHandler 与 VCH 交 Windows；不改变既定异常认领范围。Windows 对非零 First 及实际返回值的定义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

VCH 专项适配暂不纳入当前设计和审计范围，实际样本触发后的分析条件见 [exception 的 VCH 适用边界](../exception.md#vch-适用边界)。

## 状态、所有权与期限

Suspend 保存的系统现场由目标 context 按实际位数持有，与该位数的普通 HOST 续行共用同一槽。现场从成功捕获到 Resume 安装期间有效，所属存储跨 Uc 关闭保留，解除配对释放。非 CPU 环境使用同一目标的 context 字段，挂起计数归 Windows。Get/Set 的临时 `runtime_cpu_state_t` 和 CONTEXT 由本次调用帧持有，虚拟调试寄存器直接在目标 Uc 与本帧 CONTEXT 之间转换。`runtime_thread_find` 返回目标记录的借用指针，供 handler 消费其中的唯一 Uc。见 [HOST 现场的唯一存储](../context.md#host-现场的唯一存储)。

### 线程接口

| 线程控制目标与阶段 | 行为 |
|---|---|
| 已接入线程 | `runtime_thread_find` 按线程对象身份定位记录；handler 从中读取唯一 Uc，并定位目标 context 的同一 HOST 槽，停止期间仍可查询 |
| 原 Get/Set 请求 | 原目标消费本次请求；失败返回原错误，不执行 Uc 任务 |
| 定位与转换 | 原调用成功后，handler 在索引锁外完成转换和 CPU 读写，不经过执行帧或临时绑定；身份匹配见 [线程身份索引](../thread.md#线程身份索引) |
| 尚未取得 Uc | 返回已经执行的原调用结果，不重复调用原 Windows 入口 |
| Suspend 成功，目标正在 HOST 仿真 | 原 Suspend 暂停真实线程，采集 HOST CONTEXT 存入配对环境的唯一 HOST 槽，再安装 Uc 表示的 GUEST 现场及环境，保持系统挂起；保存与安装包含硬件调试组 |
| Resume | 先从配对环境的唯一槽恢复 HOST CONTEXT（含硬件调试组）及既有 HOST 环境，再调用原 Resume；Windows 实际恢复后继续仿真，不以旧 GUEST 安装现场覆盖 Uc |
| 有效期与同步 | 线程与 Uc 生命周期维持记录及资源有效期，样本负责操作同步；不为错误生命周期使用建立引用或额外拒绝 |

### 线程入口、回调与生命周期

CreateThread、CreateRemoteThread[Ex]、NtCreateThreadEx 和 CRT 线程创建函数沿原 Windows 调用执行。创建标志、入口、参数、返回值和错误值保持系统行为，后端不增加预登记、暂停创建或创建后干预。线程首次受管 NX 接入取得本线程资源和唯一 Uc、已有 Uc 的 callback 复用同一 Uc，以及尚无 Uc 的 Get/Set 仍执行原 Windows 接口，均按 [首次线程接入与资源回收](../thread.md#首次线程接入与资源回收)与[线程登记与回收](../thread.md#线程登记与回收)执行。

线程对象和创建返回句柄的生命周期仍按原 API：_beginthreadex 的句柄由调用方关闭，_beginthread 的返回句柄由 CRT 自动关闭。后端为受管线程取得的自有真实身份句柄及其取得、关闭时机归[线程身份索引](../thread.md#线程身份索引)；停止、执行返回与 callback 保留登记。依据：[CRT 线程入口](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/beginthread-beginthreadex)、[DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle)。

## 失败边界

原 Get/Set 失败时直接返回原 BOOL 及 Windows 错误或原 NTSTATUS，不执行 Uc 读写或输出覆盖。原调用成功后的自定义转换中，读取 ContextFlags 和复制 CONTEXT/AVX 输出均直接访问本进程指针；实际访问违例、分页读失败，在本次 CONTEXT 转换的 SEH 边界内转为访问失败结果。系统布局与本次输入消费直接使用局部 CONTEXT，不经 NtReadVirtualMemory / NtWriteVirtualMemory；handler 不预查参数、权限或挂起状态。附加转换按 NT 状态返回结果，Win32 入口使用 RtlNtStatusToDosError 与 SetLastError 转换，成功时保留当前错误值。尚无 Uc 时返回原调用结果。该结果边界不包围普通原生调用或其它异常。

局部异常处理仅包围样本 CONTEXT 参数的读取或写入，用来按原接口报告实际 AV 或分页失败；它不包围原 Windows 调用，也不捕获内部 Uc 数据访问错误。

原生 64 位调用帧下，原 NTSTATUS 直接作为线程接口结果；实际参数访问 AV / 分页失败只在本次复制边界转为 STATUS_ACCESS_VIOLATION，原 Windows 调用、系统布局建立和 Uc 访问均在该边界之外。依据：[CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)。

样本负责原接口要求的句柄权限和同步，身份匹配不替代或预查权限。样本输入句柄无效、权限不足等实际请求错误继续由原 Windows Get/Set 接口消费，不作为后端自有资源失败处理；后端取得或关闭自有身份句柄的实际失败归 runtime/common，不增加目标挂起、权限查询或错误生命周期保护。

VEH 链首维护中内部 Add/Remove 的实际失败在锁外经 common_failure_fatal 记录并终止，见[VEH 链首维护](#veh-链首维护)。

Suspend 原调用失败时直接返回原结果，不改写目标上下文；Resume 在恢复目标 HOST 上下文后调用原入口，按原接口返回实际结果及错误，handler 不另设暂停恢复状态或失败收尾协议。为完成受管现场转换而使用的目标自有身份句柄和系统布局不是样本权限探测；其实际内部失败沿 runtime/common 的既有致命边界处理，不伪装成原 Suspend/Resume 成功或新增样本错误码。

### 实现中的共享步骤与闭集索引

```c
/* 原系统调用成功后，锁外同步转换唯一Uc；仅外部载荷复制处处理实际访问故障。
 * output为true导出，false合入请求组，不保存临时CONTEXT。 */
static NTSTATUS thread_context(uc_engine * uc, CONTEXT * guest, bool output);
/* 原系统组复制入口；实际调用在样本CONTEXT访问故障边界内。 */
NTSYSAPI NTSTATUS NTAPI RtlCopyContext(PCONTEXT destination, ULONG flags, PCONTEXT source);
/* 本文件静态登记数组的索引，无运行期状态。 */
enum { THREAD_INDEX_SUSPEND, THREAD_INDEX_RESUME, THREAD_INDEX_GET, THREAD_INDEX_SET };
enum { THREAD_NT_SUSPEND, THREAD_NT_RESUME, THREAD_NT_GET, THREAD_NT_SET, THREAD_ADD_VEH };
```

`thread.c` 使用 clang 的 cc1 `-fexceptions` 与 `-fasync-exceptions` 语义生成局部 SEH。C 编译通过 `/clang:-Xclang=-fexceptions` 与 `/clang:-Xclang=-fasync-exceptions` 传入（等价于 `-Xclang -fexceptions -Xclang -fasync-exceptions`）；driver 层的同名选项在 C 模式可能不生效。外部 `ContextFlags` 仅作一次 volatile 字段读取，使 x86 的异步异常作用域覆盖该实际读取；不预查地址、也不要求复制调用成为独立函数帧。其余组复制仍由真实 RtlCopyContext 承担。
