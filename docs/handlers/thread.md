# thread：Windows 线程控制与虚拟 CPU 现场

线程创建 API 成功后，handler 登记真实线程对象；Suspend/Resume 则直接调用 Windows。对于受管线程，本模块的 Get/Set 直接操作实际绑定 Uc 的虚拟 CPU。系统 CONTEXT 仅作为本次调用栈上的输入输出格式，后端不保存线程期镜像。

## 职责

样本负责目标线程的暂停、调用顺序和生命周期。handler 不检查是否已暂停，不处理未同步 Get/Set 的行为，不建立软件计数、协作等待、修改组掩码或待应用请求。

虚拟 CPU 不是承载线程的实时 HOST/JIT 现场。Get/Set 不恢复任意 HOST 暂停点，不额外要求目标先退出仿真。Uc CPU 同时服务公开寄存器接口、hook 和实际执行；本模块不另建权威副本。原生现场交接归 [runtime](../runtime/execution.md#环境切换)。

依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) 要求先暂停目标才取得有效上下文；[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) 明确运行中 Set 的结果不可预测。

这些是样本调用前提，不是后端预检。挂起计数和实际暂停/恢复结果归 [SuspendThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-suspendthread) 与 [ResumeThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-resumethread)。

## 接口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void thread_register_native(void);
```

api.c 的 Suspend/Resume 同原型入口直接调用各自的原 Windows 绑定，不经过空转发。创建与 Get/Set 的共享实现如下。这些实现均在本承载线程、样本栈和样本环境中运行，不持后端数据锁，也不在 VEH 中执行。创建返回的原句柄仍归样本，runtime 只持有自己的副本：

```c
struct _PS_ATTRIBUTE_LIST;
typedef NTSTATUS (NTAPI *thread_start_t)(PVOID parameter);
HANDLE thread_create(const api_binding_t *b, LPSECURITY_ATTRIBUTES security, SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id);
HANDLE thread_create_remote(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id);
HANDLE thread_create_remote_ex(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
    LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id);
NTSTATUS thread_nt_create_ex(const api_binding_t *b, PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES object_attributes, HANDLE process, thread_start_t start, PVOID parameter,
    ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *attributes);
uintptr_t thread_begin_ex(const api_binding_t *b, void *security, unsigned stack_size,
    unsigned (__stdcall *start)(void *), void *parameter, unsigned flags, unsigned *id);
BOOL thread_get_thread_context(const api_binding_t *b, HANDLE thread, CONTEXT *context);
BOOL thread_set_thread_context(const api_binding_t *b, HANDLE thread, const CONTEXT *context);
NTSTATUS thread_nt_get_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context);
NTSTATUS thread_nt_set_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context);
```

handler 通过 `runtime_thread_cpu` 取得按线程对象身份定位的实际绑定 Uc；定位和锁归 runtime，handler 在锁外完成转换和 CPU 读写。没有实际 Uc 绑定的目标调用原 Windows 入口。真实线程与实际执行调用维持记录及执行资源的有效期，样本负责操作时的同步；后端不为错误的生命周期使用建立引用或额外拒绝。

## 控制流操作时序

```mermaid
sequenceDiagram
    participant S as 样本调用方
    participant H as 同原型 handler
    participant V as 目标 Uc 虚拟 CPU
    participant W as Windows
    S->>H: SuspendThread / NtSuspendThread
    H->>W: 原型直接调用
    W-->>S: 原始计数或失败
    S->>H: GetThreadContext
    H->>V: 读取虚拟寄存器
    H-->>S: 按请求组写出 CONTEXT
    S->>H: SetThreadContext
    H->>V: 合入请求组并直接写入
    Note over H,V: PC 写入复用 Unicorn 原有寄存器写入语义
    H-->>S: 本次写入结果
    S->>H: ResumeThread / NtResumeThread
    H->>W: 原型直接调用
    W-->>S: 原始计数或失败
```

Get 在调用栈上使用临时 CONTEXT，从目标虚拟 CPU 导出 GPR、PC、EFlags、x87/SSE、AVX 和虚拟调试寄存器，再按 guest 请求的寄存器组写出。Set 从同一虚拟 CPU 取得未请求的组，把本次 guest 请求的组复制到临时 CONTEXT，并在本次 handler 返回前直接写回目标。局部寄存器组选择只用于本次复制，不存入线程或实例；后端不在后台发布现场，也不等到未来执行边界再合并。

x86 的浮点权威格式为 FXSAVE：Get 的 FLOATING_POINT 请求转换为 FNSAVE，Set 仅选择 FLOATING_POINT 时将 x87 合入现有 FXSAVE，同时选择 EXTENDED_REGISTERS 时以后者为准。x64 顶层 MxCsr 随 FP 寄存器组一并处理。AVX 组件定位和复制使用系统 CONTEXT/XSTATE 布局，规则归 [common](../common/context.md#context-访问)。Dr0/1/2/3/6/7 读写目标 Uc 的虚拟寄存器，不安装到硬件、不触发仿真硬件断点。

读取 ContextFlags 和复制 CONTEXT/AVX 输出均直接访问本进程指针；读取 ContextFlags 或复制 CONTEXT 载荷时发生的实际访问违例、分页读失败，在本次 CONTEXT 转换的 SEH 边界内转为访问失败结果。系统布局与本次输入消费不再经 NtReadVirtualMemory / NtWriteVirtualMemory；handler 不预查参数、权限或挂起状态。受管 Get/Set 按 NT 状态返回结果，Win32 入口使用 RtlNtStatusToDosError 与 SetLastError 转换，成功时保留当前错误值。未受管入口原样调用 Windows。该结果边界不包围普通原生调用或其它异常。

## 线程入口、回调与生命周期

CreateThread、当前进程的 CreateRemoteThread / CreateRemoteThreadEx、NtCreateThreadEx、_beginthreadex 的同原型 handler 以原参数调用 Windows，实际成功后把返回的真实线程对象交 runtime_thread_created。kernel32 / kernelbase 的直接导出、ntdll、ucrtbase / msvcrt 由各自绑定承接。创建标志、入口、参数、返回值和错误值保持原 API 行为，不改写为暂停创建；远程进程的请求仍只由 Windows 执行。

```mermaid
sequenceDiagram
    participant S as 样本
    participant H as 创建 handler
    participant W as Windows
    participant T as runtime 私有样本线程索引
    S->>H: 原创建参数
    H->>W: 真实创建调用
    opt 子线程先运行
        W->>T: 首次样本 NX 登记身份并补本线程资源
    end
    W-->>H: 原句柄 / NT 状态及输出
    H->>T: 成功后按真实对象登记或合并身份
    H-->>S: 原 API 结果
```

runtime_thread_created 借用创建结果，并独立取得身份句柄，后端按真实对象合并，不保留第二份创建线程列表。NtCreateThreadEx 的输出仅在系统调用成功后按既有 guest 读取边界取得。_beginthreadex 的句柄由调用方关闭；_beginthread 的返回句柄会由 CRT 自动关闭，不把它按 _beginthreadex 方式登记，仍保留其原生调用与 runtime 接入路径。依据：[CRT 线程入口](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/beginthread-beginthreadex)。

APC、线程池、计时器、等待和 TLS/FLS 的原始入口、通知和资源均保留，并交 Windows 管理。实际样本 NX 接入与创建成功后的登记共同维护样本暂停索引。Python 公开调用取得承载资源不构成样本登记；同一线程只有一份 runtime 记录，见 [runtime](../runtime/threads.md#线程登记与回收)。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind[Ex]、线程退出及终止沿真实原帧进入 Windows。仿真故障与 TLS 收尾分别见[异常交接](../exception.md)和 [TLS 处理器](../runtime/interfaces.md#tls-处理器收尾)。

AddVectoredExceptionHandler 的真实登记和我方 NX 链首维护仍由 runtime 的同原型入口完成，RemoveVectoredExceptionHandler 与 VCH 交 Windows；不改变既定异常认领范围。

## WoW64 原生入口

两种 ABI 的共源编译、状态归属和同原型入口约束见[设计入口](../README.md#两种执行-abi-的实现归属)。本模块的实际 ABI 差异如下。

WoW64 native64 NtCreateThreadEx、NtGetContextThread、NtSetContextThread 使用真实 AMD64 原型。native64 NtSuspendThread / NtResumeThread 直接进入 Windows，日志使用普通导出识别，不登记空转发 HOOK。受管 Get/Set 通过当前帧固定布局 CPU/虚拟调试寄存器临时值同步访问唯一 Uc 状态，不缓存线程 CONTEXT。

原生 64 位调用帧以[原生现场接口](../common/wow64.md#wow64-原生-amd64-适配契约)建立临时 AMD64 系统布局，共用 runtime 的 CPU 字段映射。Get 从 Uc 导出临时现场，由 RtlCopyContext 按调用方请求复制基础组；AVX 按调用方请求的 XSTATE 特性掩码定位，保留调用方的布局及压缩掩码，并补充顶层 MxCsr。Set 先从 Uc 建立完整临时现场，再由 RtlCopyContext 合入请求组，转换后在本次 handler 返回前写回同一 Uc。

原 NTSTATUS 直接作为线程接口结果；实际参数访问 AV / 分页失败只在本次复制边界转为 STATUS_ACCESS_VIOLATION，原 Windows 调用、系统布局建立和 Uc 访问均在该边界之外。依据：[CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)。

64 位 RtlAddVectoredExceptionHandler 在真实注册成功且 First 非零后，由原 AMD64 帧直接调用 context_native_veh_rehead 将后端 native64 VEH 重新置首；内部 Add/Remove 的实际失败在锁外经 common_failure_fatal 记录并终止，保留原 guest 注册后的两种 TEB 错误值。原注册失败或 First 为零时直接返回原结果；32 位链仍由原 runtime_veh_rehead 维护。

Windows 对非零 First 及实际返回值的定义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

```c
bool thread_cpu_read_owner(uint64_t handle, uint64_t packet);
void thread_cpu_write_owner(uint64_t handle, uint64_t packet, uint32_t flags);
```

thread_int.h 中的 thread_cpu_packet_t 由本次 AMD64 调用帧拥有，固定布局为 `runtime_cpu_state_t cpu; uint64_t debug[6];`，debug 顺序为 DR0/1/2/3/6/7。thread_cpu_read_owner 在目标线程没有绑定 Uc 时返回 false，由调用方使用原 Windows 接口；thread_cpu_write_owner 只在同一调用帧的读取成功后提交本次请求的寄存器组。两函数通过 runtime_thread_cpu 按完整句柄匹配目标线程；样本维持调用时的同步。packet 仅借用至函数返回，调用时不持项目锁，也不在 VEH 中执行。写入接口的 flags 不含当前架构标记，只保留本次请求的寄存器组，用于虚拟调试寄存器与 PC / 段缓存的实际 UC 写入语义。

原生 AMD64 的 Get/Set 与承载 ABI 共用请求组、实际 guest 访存和结果处理算法。调用实际 C32 Unicorn 的 CPU 获取、提交及线程登记仍通过同步实际 ABI 桥完成；局部 CONTEXT 和 XSTATE 操作使用当前真实调用帧的 Windows 布局。CPU/debug packet 是本次借用的固定布局，不建立第二份 CPU 或延迟应用状态。

## 范围之外

不模拟系统调度、完整子进程环境或真实远程注入。
