# 线程控制

> 所属：[handler 共同边界](handler.md)。

## 用途

线程 handler 在样本调用方的真实 GUEST 帧中执行。Suspend/Resume 更换已暂停目标线程的真实现场，Get/SetContext 在原调用成功后读写目标唯一 Uc 的 GUEST 逻辑 CPU。VEH 链首维护沿实际注册调用执行。

### 登记 API

| 入口 | 登记 |
|---|---|
| SuspendThread、ResumeThread、GetThreadContext、SetThreadContext | kernel32、kernelbase 同原型 handler |
| NtSuspendThread、NtResumeThread、NtGetContextThread、NtSetContextThread | 承载 ABI 和 PE32 内 AMD64 从同一声明生成各自的普通与 syscall 定义，两种入口调用所在 ABI 的同一主体 |
| RtlAddVectoredExceptionHandler | ntdll 原调用后的 VEH 链首维护；AddVectoredExceptionHandler 不登记，RemoveVectoredExceptionHandler 与 VCH 交 Windows |

完整登记清单见 [api_exports 的内置登记](api_exports.md#内置登记)。

### 主线中的位置

调用方经 [API 分发](handler.md#功能链路图)使用自己的 GUEST 现场、栈及环境。handler 按目标线程句柄借用目标的配对记录，在身份锁外执行 CPU 转换、现场采集和系统安装。 [线程身份索引](../thread.md#线程身份索引)

### 线程职责

目标在 HOST 中执行 Unicorn 时，Windows 暂停该真实线程，目标的样本逻辑 CPU 仍由唯一 Uc 持有。Suspend/Resume 使用 [context 的暂停目标现场交接接口](../context.md#暂停目标的现场交接接口)，Get/Set 只对该 Uc 完成自定义 CPU 任务。原调用次序分别见 [Suspend/Resume 时序](#控制流操作时序)和 [Get/Set 流程](#线程函数控制流交接图)。

样本负责句柄权限、调用次序、线程同步与对象生命周期，包括目标原生调用在途时的 Get/Set。后端按交接时取得的 CPU 状态处理。Windows 负责真实暂停、挂起计数、调度与恢复，原接口要求的暂停和有效现场条件由样本满足。 [GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) · [SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) · [SuspendThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-suspendthread) · [ResumeThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-resumethread)

### 线程范围之外

线程创建、调度、句柄、APC、线程池、计时器、等待和 TLS/FLS 沿 Windows 原流程。公开 `emu_start`、`run` 的停止或返回只影响当前 Uc。远程进程环境、系统调度和远程注入由真实系统承担。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind[Ex]、线程退出及终止沿原帧进入 Windows。 [异常交接](../exception.md) · [TLS 通知](../../L3-loader/image.md#静态-tls-与真实线程通知)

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
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_suspend_thread_instruction(HANDLE thread, PULONG previous_count);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_resume_thread_instruction(HANDLE thread, PULONG previous_count);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_get_context_thread_instruction(HANDLE thread, PCONTEXT context);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_set_context_thread_instruction(HANDLE thread, PCONTEXT context);
```

`thread_api.h` 交付承载 ABI 和 PE32 内 AMD64 共用的 NT 声明。两个实现单元分别展开该声明，交付自己的普通定义、原目标访问函数、指令入口和 syscall 定义。实际 ABI 的主体通过下列原目标访问函数在当前 GUEST 帧调用普通定义绑定的原目标。指令入口的机器槽数由同一声明给出。 [共享登记规则](api_exports.md#同时干预普通-nt-调用和直接-syscall)

```c
#define THREAD_NT_HANDLERS(X) \
    X(SUSPEND_THREAD, NtSuspendThread, hook_ntdll_nt_suspend_thread, \
      (HANDLE thread, PULONG previous_count), 2, 0) \
    X(RESUME_THREAD, NtResumeThread, hook_ntdll_nt_resume_thread, \
      (HANDLE thread, PULONG previous_count), 2, 0) \
    X(GET_CONTEXT_THREAD, NtGetContextThread, hook_ntdll_nt_get_context_thread, \
      (HANDLE thread, PCONTEXT context), 2, 0) \
    X(SET_CONTEXT_THREAD, NtSetContextThread, hook_ntdll_nt_set_context_thread, \
      (HANDLE thread, PCONTEXT context), 2, 0)

API_NT_HANDLERS(THREAD_NT_HANDLERS);
static inline __typeof__(&NtSuspendThread) hook_ntdll_nt_suspend_thread_original(void);
static inline __typeof__(&NtResumeThread) hook_ntdll_nt_resume_thread_original(void);
static inline __typeof__(&NtGetContextThread) hook_ntdll_nt_get_context_thread_original(void);
static inline __typeof__(&NtSetContextThread) hook_ntdll_nt_set_context_thread_original(void);
```

### Get/Set 转换的内部声明

转换在 [Get/Set 流程](#线程函数控制流交接图)的原调用成功分支执行。请求组复制直接使用 CopyContext 或 RtlCopyContext，XSTATE 组件通过 GetXStateFeaturesMask、LocateXStateFeature 和 SetXStateFeaturesMask 消费。FXSAVE 与 FNSAVE 之间的语义转换由 `context_fx_to_fnsave` 和 `context_fnsave_to_fx` 实现。 [x87 系统格式](../context.md#x87-系统格式转换接口) · [结果交付](#失败边界)

```c
/* 原 Get/Set 已成功，定位目标后按 output 选择导出或合入请求组。 */
static NTSTATUS thread_managed_context(HANDLE thread, CONTEXT *context, bool output);
/* 接收原 Win32 结果，只转换本次追加操作的 NT 错误。 */
static BOOL thread_win32_context_result(BOOL result, HANDLE thread, CONTEXT *context, bool output);
/* x86 CONTEXT 的实际访问位于局部 SEH 内，实际 AV/分页失败转为 NTSTATUS。
 * ContextFlags以volatile读取一次，保留该字段访问的异步故障边界；其余请求组由RtlCopyContext复制。
 * 内部Uc访问和系统调用均在外；不要求memcpy独立被调帧或禁止内建展开。 */
static NTSTATUS guest_context_flags(const CONTEXT * context, DWORD * flags);
static NTSTATUS guest_context_copy(CONTEXT * guest, CONTEXT * local,
    DWORD flags, bool output);
```

两条 AMD64 路径共用 `handler/thread_context_amd64.h`。浮点组复制成功后同步处理顶层 `MxCsr`。Get 覆盖请求的六项虚拟调试寄存器，分支记录等其它系统字段沿用原 Get 输出。Set 保留目标 Uc 的 FS、GS 基址。

AMD64 Get 在临时 CONTEXT 中建立基础组，`RtlCopyContext` 只复制这些组。系统输出已有有效 AVX 时，由实际 ABI 的 ntdll 接口定位组件，写入来自 Uc 的 YMM 高半部。未提供有效 AVX 时保留系统初始化状态。XSTATE 布局、有效掩码、压缩掩码和其它组件都沿用原 Get 输出，其中有效掩码反映实际交付的结果。 [GetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getxstatefeaturesmask)

Suspend 安装调试组及 Get/Set 转换请求组时，Uc 内部接口直接读写逻辑 CPU 的 DR0、DR1、DR2、DR3、DR6、DR7。数值在当前帧借用，按实际 CONTEXT 使用 x86 低 32 位或 AMD64 完整宽度。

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

### 原系统函数声明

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

`wow64/handler/thread.c` 按 AMD64 SDK 编译四个 NT 主体及对应指令入口。Suspend 在原调用成功后、Resume 在原调用前，通过固定原型将线程句柄交给 PE32 配对所有者。Get/Set 把原句柄和完整 AMD64 CONTEXT 地址交给本进程的原生 ntdll。原调用成功后借用 PE32 目标 Uc，由该所有者按固定原型读写 CPU 数值和所请求的调试寄存器组。AMD64 handler 在自身调用帧解释完整地址及请求组，沿用上节的 AMD64 转换和样本 CONTEXT 访问边界。 [暂停目标现场接口](../context.md#暂停目标的现场交接接口)

Suspend 和 Resume 的 PE32 汇编落点直接调用承载 handler 共用的 `thread_suspend_guest` 和 `thread_resume_host`。这两个函数在 PE32 上向汇编交付内部符号，在 PE32+ 上为文件私有。

```c
/* wow64/handler/thread.c，原生 AMD64 NT 入口展开本篇共享声明。 */
static NTSTATUS thread_context(void *uc, CONTEXT *guest, bool output);

/* wow64/handler/thread.h，固定 ABI 调用借用当前 GUEST 帧及目标 Uc。
 * uc 是 PE32 所有者的借用指针，仅由该所有者解引用。
 * debug 指向六项 DR0/1/2/3/6/7；空指针表示本次不消费调试组。 */
void wow64_call_x86_thread_suspend(HANDLE thread);
void wow64_call_x86_thread_resume(HANDLE thread);
void *wow64_call_x86_thread_uc(HANDLE thread);
void wow64_call_x86_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug);
void wow64_call_x86_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug);
```

## 执行流程

### 线程函数控制流交接图

```mermaid
flowchart TD
    API["GUEST：Get/Set handler 调用原 Windows 目标"] --> SUCCESS{"原调用成功？"}
    SUCCESS -->|否| ERROR["返回原 BOOL 和错误值，或原 NTSTATUS"]
    SUCCESS -->|是| LOOKUP["runtime_thread_find(handle) 借用目标记录"]
    LOOKUP --> FOUND{"有目标 Uc？"}
    FOUND -->|无| ORIGINAL["返回原调用结果"]
    FOUND -->|有，Get| GET["导出 Uc，按请求组写本次 CONTEXT"]
    FOUND -->|有，Set| SET["以当前 Uc 现场为底，合入请求组<br/>在本帧提交同一 Uc"]
    GET --> RESULT["成功沿用原调用结果，转换错误按接口返回"]
    SET --> RESULT
```

Get 和 Set 均在实际 handler 帧中使用临时 CONTEXT 和 CPU 数值。Get 从 Uc 取得 GPR、PC、EFlags、x87/SSE、AVX 和虚拟调试寄存器，再按请求组交付。Set 从当前 Uc 保留未请求组并提交新的逻辑现场，请求组及中间状态随本次调用结束。

x86 Set 更新所选通用寄存器低 32 位，保留目标 Uc 的高 32 位与 TEB 基址。浮点权威格式是 FXSAVE，Get 的 FLOATING_POINT 请求将其转换为 FNSAVE。Set 仅选 FLOATING_POINT 时将 x87 合入现有 FXSAVE，同时选择 EXTENDED_REGISTERS 时使用后者。虚拟调试寄存器参与请求组复制，硬件安装由原系统 Set 及暂停现场交接承担，仿真执行不触发硬件断点。 [现场合入规则](../context.md#现场导出导入与-host-续行捕获) · [XSTATE 布局](../context.md#系统布局与复制)

### 控制流操作时序

下图以目标正在 HOST 中执行 Unicorn 为例。两次 API 调用及期间的 Get/Set 由样本安排。

```mermaid
sequenceDiagram
    participant S as 样本调用方（GUEST）
    participant H as 同原型 handler
    participant C as context
    participant T as 目标真实线程
    participant W as Windows
    S->>H: SuspendThread / NtSuspendThread
    H->>W: 原 Suspend
    W-->>H: 原结果
    opt 原 Suspend 成功且目标有 Uc
        H->>H: runtime_thread_find → 从目标 Uc 导出 GUEST CPU
        H->>C: context_switch(record, &cpu)
        C->>T: 采集已暂停目标的实际 HOST 现场
        C->>C: 保存至目标唯一 HOST 槽及既有环境字段
        C->>T: 安装 GUEST 现场及环境，保持系统挂起
    end
    H-->>S: 返回原 Suspend 结果
    S->>H: ResumeThread / NtResumeThread
    opt 目标有 Uc
        H->>C: context_switch(record, NULL)
        C->>T: 从同一槽及环境字段恢复 HOST 现场
    end
    H->>W: 原 Resume
    W-->>H: 原结果
    H-->>S: 返回原 Resume 结果
    Note over T,W: Windows 实际恢复后，目标继续 HOST 中的 Unicorn
```

HOST 保存、GUEST 安装与 HOST 恢复覆盖硬件调试组及被中断指令继续执行所需的现场，包含易失寄存器和实际的浮点/XSTATE。普通 HOST 切出按调用 ABI 捕获，两种交接共用目标的唯一 HOST 存储。Resume 消费 Suspend 保存的实际 HOST 现场，目标 Uc 保留期间 Get/Set 的逻辑 CPU 修改。关于 PE32 混合模式的 SDK 选择、兼容 CS 和 TEB64 字段，见[暂停目标的现场交接接口](../context.md#暂停目标的现场交接接口)。

### 线程的原生 x64 后端入口

原生 x64 的四个 NT handler 使用 AMD64 原型，分别沿本节两图完成现场交接和 Get/Set。Get 分别写出基础组及系统已交付的有效 AVX。Set 通过 RtlCopyContext 将请求组并入从 Uc 取得的临时现场，转换后在本次 handler 返回前提交。NtCreateThreadEx 沿原 Windows 入口执行。 [AMD64 转换声明](#getset-转换的内部声明)

### VEH 链首维护

受监控的 `RtlAddVectoredExceptionHandler` 先调用原注册入口。成功且 `First` 非零时，在本次 ABI 的真实调用帧中维护所属 VEH 链首，其余分支直接返回原结果。PE32 的 x86 VEH 由 `context_veh.c` 登记和维护，AMD64 VEH 由 AMD64 context 初始化登记。 [实际监控范围](api_exports.md#内置登记)

Win32 `AddVectoredExceptionHandler` 沿系统调用链执行，实际进入受监控的 ntdll 入口时按上述条件维护链首。`RemoveVectoredExceptionHandler` 和 VCH 沿 Windows 原流程。链首维护内部 Add/Remove 失败在锁外记录并终止。 [VEH 链维护](../context.md#veh-链维护) · [VCH 适用边界](../exception.md#vch-适用边界) · [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) · [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)

## 状态、所有权与期限

### 线程接口

`runtime_thread_find` 返回目标记录的借用指针，停止期间也可定位。Get/Set 转换只借用本次调用帧准备的 CPU 与 CONTEXT，现场应用随本帧完成。Suspend 调用帧持有 GUEST 安装输入。保存的 HOST 现场由目标 context 持有，从捕获到 Resume 安装期间有效，存储跨 Uc 关闭保留至解除配对。挂起计数归 Windows。 [线程身份索引](../thread.md#线程身份索引) · [HOST 现场的唯一存储](../context.md#host-现场的唯一存储)

### 线程入口、回调与生命周期

CreateThread、CreateRemoteThread[Ex]、NtCreateThreadEx 和 CRT 线程创建函数的标志、入口、参数、返回值及错误值沿原 Windows 契约。受管线程首次 NX 接入时取得资源，已有 Uc 的 callback 复用该实例。`_beginthreadex` 的句柄由调用方关闭，`_beginthread` 的句柄由 CRT 自动关闭。 [首次 NX 接入](../thread.md#首次线程接入与资源回收) · [后端身份句柄](../thread.md#线程身份索引) · [CRT 线程入口](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/beginthread-beginthreadex)

## 失败边界

| 路径 | 实际结果 |
|---|---|
| 原 Get/Set 返回失败 | 直接交付原 BOOL 与错误值，或原 NTSTATUS。调用方输出由原调用决定，后续 Uc 转换跳过 |
| 原 Get/Set 成功，无 Uc 或转换成功 | 返回原调用结果，保留当前错误值 |
| Get/Set 的样本 CONTEXT 实际访问违例或分页失败 | 局部 SEH 只包围读取 ContextFlags 和样本缓冲区的 CONTEXT/AVX 复制，实际故障转为 `STATUS_ACCESS_VIOLATION`。NT 入口直接交付该状态，Win32 用 RtlNtStatusToDosError 和 SetLastError 转换 |
| 复制函数返回失败 | NT 入口交付实际 NTSTATUS，Win32 入口转换并设置错误值 |
| 原 Suspend 失败、原 Resume 返回 | Suspend 直接交付原失败。Resume 先向受管目标安装 HOST 现场，再按原接口交付 Windows 实际结果及错误 |
| 受管现场转换的系统布局或目标资源实际失败 | 在发现处沿 [common 致命边界](../../L1-common/trace.md#致命终止)处理 |

原调用及样本指针访问各有真实边界，临时系统布局和 Uc 内部数据访问在局部 SEH 外。转换直接访问本进程 CONTEXT，权限、挂起状态和请求参数由原函数处理。 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)

### 实现中的共享步骤与闭集索引

```c
/* 原系统调用成功后，锁外同步转换唯一Uc；仅外部载荷复制处处理实际访问故障。
 * output为true导出，false合入请求组，不保存临时CONTEXT。 */
static NTSTATUS thread_context(uc_engine * uc, CONTEXT * guest, bool output);
/* 原系统组复制入口；实际调用在样本CONTEXT访问故障边界内。 */
NTSYSAPI NTSTATUS NTAPI RtlCopyContext(PCONTEXT destination, ULONG flags, PCONTEXT source);
/* 本文件静态登记数组的索引，无运行期状态。 */
enum { THREAD_INDEX_SUSPEND, THREAD_INDEX_RESUME, THREAD_INDEX_GET, THREAD_INDEX_SET, THREAD_INDEX_COUNT };
enum { THREAD_ADD_VEH, THREAD_NTDLL_ORDINARY_COUNT };
```

`thread.c` 使用 clang 的 cc1 `-fexceptions` 与 `-fasync-exceptions` 语义生成局部 SEH。C 编译通过 `/clang:-Xclang=-fexceptions` 与 `/clang:-Xclang=-fasync-exceptions` 传入（等价于 `-Xclang -fexceptions -Xclang -fasync-exceptions`）；driver 层的同名选项在 C 模式可能不生效。外部 `ContextFlags` 仅作一次 volatile 字段读取，使 x86 的异步异常作用域覆盖该实际读取；不预查地址、也不要求复制调用成为独立函数帧。其余组复制仍由真实 RtlCopyContext 承担。
