# 线程控制

> 所属：[handler 共同边界](handler.md)。

## 用途

本页定义 runtime 内 handler 模块的 thread 主题：受管线程上的 GetThreadContext / SetThreadContext 及其 NT 入口按线程对象身份取得目标唯一 Uc，转换本次系统 CONTEXT 并读写虚拟 CPU；RtlAddVectoredExceptionHandler 在真实注册成功后维护后端 VEH 链首。线程创建、Suspend/Resume、句柄、APC、线程池、计时器、等待和 TLS/FLS 沿 Windows 原 API 执行。

### 登记 API

| 入口 | 登记 |
|---|---|
| GetThreadContext、SetThreadContext | kernel32、kernelbase 同原型 handler |
| NtGetContextThread、NtSetContextThread | ntdll 同原型 handler；构建期静态服务槽位另引用同名 syscall 入口 |
| RtlAddVectoredExceptionHandler | ntdll 原调用后的 VEH 链首维护；AddVectoredExceptionHandler 不登记，RemoveVectoredExceptionHandler 与 VCH 交 Windows |

完整登记清单见 [api_exports 的内置登记](api_exports.md#内置登记)。

### 主线中的位置

handler 在 api 分发后的 GUEST 真实调用帧中执行，按[共同功能链路](handler.md#功能链路图)完成本次调用。目标线程与唯一 Uc 的身份关系、线程登记与回收、后端 TLS 定位和首次线程接入归 runtime 线程模块：[线程身份索引](../thread.md#线程身份索引)、[线程登记与回收](../thread.md#线程登记与回收)、[线程状态与交接接口](../thread.md#线程状态与交接接口)、[后端 TLS 定位](../thread.md#后端-tls-定位)与[首次线程接入与资源回收](../thread.md#首次线程接入与资源回收)。本页只消费这些已登记数据，不另建线程状态。

### 线程职责

依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) 要求先暂停目标才取得有效上下文；[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) 明确运行中 Set 的结果不可预测。

这些是样本调用前提，不是后端预检。Suspend/Resume 的真实调用前，runtime 按普通原生调用路径经唯一线程上下文切换恢复 GUEST 的实际现场、独立栈和线程环境，再沿原调用帧执行 Windows 入口，使样本侧调用使用正确环境。挂起计数和实际暂停/恢复结果归 [SuspendThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-suspendthread) 与 [ResumeThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-resumethread)；后端不另建线程调度或协作挂起协议。

### 线程范围之外

不模拟系统调度、完整子进程环境或真实远程注入。APC、线程池、计时器、等待和 TLS/FLS 的原始入口、通知、同步及资源继续交 Windows 管理。公开 `emu_start`、`run` 停止或返回只影响当前 Uc，其他真实线程继续运行。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind[Ex]、线程退出及终止沿真实原帧进入 Windows。仿真故障与 TLS 收尾分别见[异常交接](../exception.md)和 [TLS 处理器](../../L3-loader/image.md#静态-tls-与真实线程通知)。

## 类型与接口

### 实际同原型 API 入口

```c
/* src/backend/runtime/handler/thread.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 入口从所属静态 handler 定义的 function 取得导出函数项，再取其 target；定义项的 function 在模块装载匹配时回填、卸载时清除。
 * 同址别名各登记名称并引用同一 handler，不注入函数项、不取定义项地址，不猜改后 PC 或保存 active 槽。
 * 原调用、全部干预、结果日志和自有资源收尾由同一handler完成；Windows处理正常返回和展开。
 * Get/Set直接定位目标唯一Uc，在索引锁外转换请求组并读写CPU，不运行目标Uc或恢复HOST/JIT暂停点。
 * 样本维持线程同步和生命周期；不预检挂起状态、不建协作挂起计数或待应用请求。
 * Dr0–Dr7 从目标 Uc 虚拟寄存器读写，不安装到硬件，也不在仿真中触发硬件断点；
 * NX 导入不覆盖虚拟调试寄存器，GUEST 现场安装不包含调试组。
 * 外部CONTEXT载荷的实际访问失败按接口返回；内部Uc错误不在该异常边界内。
 */
static PVOID NTAPI hook_ntdll_rtl_add_veh(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);
static BOOL WINAPI hook_kernel32_get_thread_context(HANDLE thread, CONTEXT *context);
static BOOL WINAPI hook_kernel32_set_thread_context(HANDLE thread, const CONTEXT *context);
static BOOL WINAPI hook_kernelbase_get_thread_context(HANDLE thread, CONTEXT *context);
static BOOL WINAPI hook_kernelbase_set_thread_context(HANDLE thread, const CONTEXT *context);
static NTSTATUS NTAPI hook_ntdll_nt_get_context_thread(HANDLE thread, PCONTEXT context);
static NTSTATUS NTAPI hook_ntdll_nt_set_context_thread(HANDLE thread, PCONTEXT context);
/* runtime_int.h；构建期静态服务槽位直接引用以下 syscall handler 入口。
 * 按系统调用入口惯例进入（GUEST、无项目锁、非 VEH）；以 SYSCALL_ARG 读取本次参数并调用同一同原型 handler，完成后回到返回地址。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS SYSCALL_HANDLER(thread_syscall_nt_get_context_thread) UC_ABI(thread_syscall_nt_get_context_thread);
NTSTATUS SYSCALL_HANDLER(thread_syscall_nt_set_context_thread) UC_ABI(thread_syscall_nt_set_context_thread);
```

本页各同原型入口由 `thread.c` 以 [API_EXPORT 与 API_EXPORT_MODULE](../api/api.md#函数项与静态登记接口) 宏直接静态登记：`API_EXPORT_MODULE` 把 DLL 名、项数及本文件由 `API_EXPORT` 生成的 `api_export_define_t` 项放入当前 ABI 注册节；`name` 为导出函数名、`hook` 为对应 handler，生成器按当前 ABI 生成签名对象并在 `API_EXPORT` 中静态引用。装载时 api 按 DLL 名和导出函数名匹配并回填定义项的 `function` 指针，实际卸载时清除；不设运行期导出登记数组或项数。

### Get/Set 转换的内部声明

Get/Set handler 直接调用一次 runtime_thread_cpu 定位目标，未登记时沿原 Windows 入口执行；已登记时在本次帧内完成请求组转换和提交，不另设“已处理”结果层。GetXStateFeaturesMask、LocateXStateFeature、SetXStateFeaturesMask 和 CopyContext / RtlCopyContext 在实际转换位置直接调用；Win32 入口直接用 RtlNtStatusToDosError 和 SetLastError 消费 NT 结果。

FXSAVE 与 x86 FLOATING_SAVE_AREA 的实际语义转换统一归 [context](../context/context.md#x87-系统格式转换接口) 的 context_fx_to_fnsave / context_fnsave_to_fx，handler 不复制同一算法。这些私有函数只供本次真实 Get/Set handler 调用；请求组选择、NTSTATUS 返回及 Win32 错误转换均遵守本页定义。

```c
/* 仅样本外部CONTEXT载荷的实际memcpy位于局部SEH内，实际AV/分页失败转为NTSTATUS。
 * 内部Uc访问和系统调用均在外；不要求memcpy独立被调帧或禁止内建展开。 */
static NTSTATUS guest_context_flags(const CONTEXT * __ptr64 context, DWORD * __ptr64 flags);
static NTSTATUS guest_context_copy(CONTEXT * __ptr64 guest, CONTEXT * __ptr64 local,
    DWORD flags, bool output);
```

### 函数指针声明（thread.c）

```c
typedef NTSTATUS(NTAPI *nt_context_t)(HANDLE, CONTEXT *);
```

## 执行流程

### 线程函数控制流交接图

Get/Set 在本次 GUEST handler 的真实调用帧中，按线程对象身份取得目标唯一 Uc，再读取或提交逻辑寄存器，并转换本次系统 CONTEXT。这里只访问已有数据，不运行 Unicorn、用户 hook 或目标线程，因此不切回 HOST，也不为内部结构访问切换 ABI。调用方样本负责目标线程的同步及资源寿命。

```mermaid
flowchart TD
    API["GUEST：真实 Get/Set handler"] --> LOOKUP["runtime_thread_cpu(handle)<br/>借用目标唯一 Uc"]
    LOOKUP --> FOUND{"已登记？"}
    FOUND -->|否| WINDOWS["按原型调用 Windows"]
    FOUND -->|Get| GET["普通读取 Uc CPU 与虚拟 DR<br/>转换本次 CONTEXT，按请求组输出"]
    FOUND -->|Set| SET["读取本次 Uc 输入，合入 CONTEXT 请求组<br/>直接提交同一 Uc CPU 与虚拟 DR"]
    GET --> RETURN["沿原 GUEST handler 返回实际结果"]
    SET --> RETURN
```

线程创建和显式 Suspend/Resume 均在既有原生调用交接恢复 GUEST 环境后直接由 Windows 执行，后端不为公开 Uc 停止自动挂起其它真实线程。对于受管线程，本模块的 Get/Set 直接操作实际绑定 Uc 的虚拟 CPU。

### 控制流操作时序

```mermaid
sequenceDiagram
    participant S as 样本调用方
    participant H as 同原型 handler
    participant V as 目标 Uc 虚拟 CPU
    participant W as Windows
    Note over S,W: runtime 按普通原生交接恢复 GUEST 实际现场、独立栈和线程环境
    S->>W: SuspendThread / NtSuspendThread
    W-->>S: 原始计数或失败
    S->>H: GetThreadContext
    H->>V: 读取虚拟寄存器
    H-->>S: 按请求组写出 CONTEXT
    S->>H: SetThreadContext
    H->>V: 合入请求组并直接写入
    Note over H,V: PC 写入复用 Unicorn 原有寄存器写入语义
    H-->>S: 本次写入结果
    Note over S,W: runtime 同样先恢复 GUEST 环境，再执行原 Windows 入口
    S->>W: ResumeThread / NtResumeThread
    W-->>S: 原始计数或失败
```

Get 在调用栈上使用临时 CONTEXT，从目标虚拟 CPU 导出 GPR、PC、EFlags、x87/SSE、AVX 和虚拟调试寄存器，再按 guest 请求的寄存器组写出。Set 从同一虚拟 CPU 取得未请求的组，把本次 guest 请求的组复制到临时 CONTEXT，并在本次 handler 返回前直接写回目标。局部寄存器组选择只用于本次复制，不存入线程或实例；后端不在后台发布现场，也不等到未来执行边界再合并。

x86 的浮点权威格式为 FXSAVE：Get 的 FLOATING_POINT 请求转换为 FNSAVE，Set 仅选择 FLOATING_POINT 时将 x87 合入现有 FXSAVE，同时选择 EXTENDED_REGISTERS 时以后者为准。x64 顶层 MxCsr 随 FP 寄存器组一并处理。AVX 组件定位和复制使用系统 CONTEXT/XSTATE 布局，规则归 [context](../context/context.md#系统布局与复制)。Dr0/1/2/3/6/7 读写目标 Uc 的虚拟寄存器，不安装到硬件、不触发仿真硬件断点。

### 线程的 WoW64 原生入口

WoW64 native64 NtCreateThreadEx 直接执行原 Windows 调用；NtGetContextThread、NtSetContextThread 的 handler 使用真实 AMD64 原型。native64 NtSuspendThread / NtResumeThread 经同一线程上下文切换恢复实际 AMD64 GUEST 现场及环境后直接进入 Windows，日志使用普通导出识别，不登记空转发 HOOK。受管 Get/Set 通过当前帧固定布局 CPU/虚拟调试寄存器临时值同步访问唯一 Uc 状态，不缓存线程 CONTEXT。

原生 64 位调用帧以[原生现场接口](../context/context_carrier.md#wow64-原生-amd64-适配契约)建立临时 AMD64 系统布局，共用 runtime 的 CPU 字段映射。Get 从 Uc 导出临时现场，由 RtlCopyContext 按调用方请求复制基础组；AVX 按调用方请求的 XSTATE 特性掩码定位，保留调用方的布局及压缩掩码，按请求处理浮点组。Set 先从 Uc 建立完整临时现场，再由 RtlCopyContext 合入请求组，转换后在本次 handler 返回前写回同一 Uc。

### 线程原生入口声明

WoW64的真实AMD64入口按本页实际hook原型编译；syscall handler按SYSCALL_ARG读取参数后普通调用同一hook。二者只区分真实外部ABI，不保存第二份CPU、导出函数项或策略函数。

### VEH 链首维护

RtlAddVectoredExceptionHandler 在真实注册成功且 First 非零后，由本次 ABI 的真实调用帧直接调用 [runtime_veh_rehead](../context/context.md#veh-链维护)，将所属 Windows 链上的后端 VEH 重新置首。两种 ABI 共用 context_veh.c 的算法，各自持有链句柄和叶锁。原注册失败或 First 为零时直接返回原结果。

AddVectoredExceptionHandler 的真实登记和我方 NX 链首维护由 runtime 的同原型入口完成，RemoveVectoredExceptionHandler 与 VCH 交 Windows；不改变既定异常认领范围。Windows 对非零 First 及实际返回值的定义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

VCH 专项适配暂不纳入当前设计和审计范围，实际样本触发后的分析条件见 [exception 的 VCH 适用边界](../exception.md#vch-适用边界)。

## 状态、所有权与期限

本模块不持有运行期可变状态。临时 CPU 值使用已有 `runtime_cpu_state_t`，虚拟调试寄存器直接在目标 Uc 与本帧 CONTEXT 之间转换；不建立 CPU/debug 中转包、参数包、found 输出槽或 read/write owner 入口。`runtime_thread_cpu` 返回统一 64 位的 Uc 借用指针，直接决定受管/原 Windows 路径；本次消费者不经宿主宽度收窄，不重复定位同一目标，也不保存第二份 CPU。临时 CPU 和 CONTEXT 由本次调用帧持有，系统 CONTEXT 仅作为本次调用栈上的输入输出格式，后端不保存线程期镜像。

### 线程接口

| Get/Set 目标与阶段 | 行为 |
|---|---|
| 已接入线程 | `runtime_thread_cpu` 按线程对象身份定位唯一 Uc；关系在 Uc 生命周期内固定，停止期间仍可查询 |
| 定位与转换 | handler 在索引锁外完成转换和 CPU 读写，不经过执行帧或临时绑定；身份匹配见 [线程身份索引](../thread.md#线程身份索引) |
| 尚未取得 Uc | 调用原 Windows 入口 |
| 有效期与同步 | 线程与 Uc 生命周期维持记录及资源有效期，样本负责操作同步；不为错误生命周期使用建立引用或额外拒绝 |

### 线程入口、回调与生命周期

CreateThread、CreateRemoteThread[Ex]、NtCreateThreadEx 和 CRT 线程创建函数沿原 Windows 调用执行。创建标志、入口、参数、返回值和错误值保持系统行为，后端不增加预登记、暂停创建或创建后干预。线程首次受管 NX 接入取得本线程资源和唯一 Uc、已有 Uc 的 callback 复用同一 Uc，以及尚无 Uc 的 Get/Set 仍执行原 Windows 接口，均按 [首次线程接入与资源回收](../thread.md#首次线程接入与资源回收)与[线程登记与回收](../thread.md#线程登记与回收)执行。

线程对象和创建返回句柄的生命周期仍按原 API：_beginthreadex 的句柄由调用方关闭，_beginthread 的返回句柄由 CRT 自动关闭。后端为受管线程取得的自有真实身份句柄及其取得、关闭时机归[线程身份索引](../thread.md#线程身份索引)；停止、执行返回与 callback 保留登记。依据：[CRT 线程入口](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/beginthread-beginthreadex)、[DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle)。

## 失败边界

读取 ContextFlags 和复制 CONTEXT/AVX 输出均直接访问本进程指针；读取 ContextFlags 或复制 CONTEXT 载荷时发生的实际访问违例、分页读失败，在本次 CONTEXT 转换的 SEH 边界内转为访问失败结果。系统布局与本次输入消费直接使用局部 CONTEXT，不经 NtReadVirtualMemory / NtWriteVirtualMemory；handler 不预查参数、权限或挂起状态。受管 Get/Set 按 NT 状态返回结果，Win32 入口使用 RtlNtStatusToDosError 与 SetLastError 转换，成功时保留当前错误值。未受管入口原样调用 Windows。该结果边界不包围普通原生调用或其它异常。

局部异常处理仅包围样本 CONTEXT 参数的读取或写入，用来按原接口报告实际 AV 或分页失败；它不包围原 Windows 调用，也不捕获内部 Uc 数据访问错误。

原生 64 位调用帧下，原 NTSTATUS 直接作为线程接口结果；实际参数访问 AV / 分页失败只在本次复制边界转为 STATUS_ACCESS_VIOLATION，原 Windows 调用、系统布局建立和 Uc 访问均在该边界之外。依据：[CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)。

样本输入句柄无效等请求错误继续由原 Windows Get/Set 接口消费，不作为后端自有资源失败处理；后端取得或关闭自有身份句柄的实际失败归 runtime/common，不增加目标挂起、权限查询或错误生命周期保护。

VEH 链首维护中内部 Add/Remove 的实际失败在锁外经 common_failure_fatal 记录并终止，见[VEH 链首维护](#veh-链首维护)。
