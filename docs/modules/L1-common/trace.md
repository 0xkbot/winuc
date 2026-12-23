# trace：日志与后端诊断

实现：`src/backend/common/trace.c`；公共声明：`src/backend/common/common.h`。

## 职责与输出

trace 提供本线程普通日志的同步写入（`trace_log` / `trace_vlog`）以及后端实际失败的记录与终止（`common_failure_record` / `common_failure_fatal`）。承载 ABI 的调用日志始终开启。API 参数和返回值由 runtime 在实际返回匹配后交付，干预及事件由各模块按自己的完成点交付；common 不查询 Uc、签名、pending 或读取 guest 内容。使用方法见[阅读日志](../../guide.md#日志与跨进程写入归档)。

<a id="通道与目录接口"></a>

## 类型与接口

### 日志写入声明

```c
/* 当前真实线程使用，无项目锁、非 VEH；同步 IO 可阻塞。
 * printf 风格 UTF-8，添加真实 tid/QPC 前缀和换行；va_list 按当前 ABI 解释。
 * 日志设施按可用前提使用，不提供其自身失败结果。 */
void trace_log(const char * format, ...);
/* 与 trace_log 共用调用约束。 */
void trace_vlog(const char * format, va_list args);
```

### 通道与目录声明

```c
/* 初始化 cwd 下 trace 目录的绝对路径；guest 改变 cwd 不改变输出位置。 */
extern const wchar_t * g_trace_dir;
/* guest 前初始化线程在 HOST 调用一次，无项目锁、非 VEH；目录和文件 IO 可阻塞。 */
void trace_init(void);
```

### 后端失败记录与终止声明

```c
/* 在后端实际失败的发现处调用，可用于 VEH、汇编交接和线程日志建立前。
 * 无项目锁；format 为后端静态格式串，参数只用已有标量或静态文本。
 * 按当前 ABI 同步写诊断文件，可阻塞；不使用堆或 CRT，不读取 guest。 */
void common_failure_record(const char * format, ...);
/* 与 record 共用调用约束；进程退出状态固定为 STATUS_UNSUCCESSFUL（0xC0000001），
 * 被记录的原错误值只用于诊断。 */
__declspec(noreturn) void common_failure_fatal(const char * format, ...);
```

### 共源格式化内部声明

```c
/* trace.c 文件私有；bytes == NULL 计长，否则填写调用方提供的完整空间。
 * 返回字节数，不添加 NUL。 */
static uint64_t trace_format_number(char * bytes, uint64_t value, unsigned base);
/* format/args 按当前真实 ABI 的 printf 规则解释。 */
static uint64_t trace_format_body(char * bytes,
    const char * format, va_list args);
static uint64_t trace_format_prefix(char * bytes, uint32_t tid, uint64_t counter);
```

## 函数控制流交接图

```mermaid
flowchart TD
    COMMON[common_init 完成] --> INIT[trace_init：取得 cwd、建立 trace 目录]
    INIT --> OPEN[预开 runtime-fault.log，再保存长期目录]
    OPEN --> THREAD[runtime_thread_open：建立线程日志]
    OPEN --> DIAG[诊断通道可用：含线程日志建立前及 VEH]
    THREAD --> LOG[trace_log / trace_vlog]
    LOG --> PREFIX[读取一次真实 tid/QPC]
    PREFIX --> FORMAT[trace_format_prefix / trace_format_body<br/>va_copy 两遍计长与填写，追加换行]
    DIAG --> FAIL[common_failure_record / common_failure_fatal]
    FAIL --> BODY[trace_format_body<br/>两遍正文格式化并追加换行，无前缀]
    FORMAT --> WRITE[当前 ABI 的 WriteFile 同步写线程文件]
    BODY --> FAULT[当前 ABI 的 WriteFile 同步写诊断文件]
```

<a id="同步写入与真实调用帧"></a>
<a id="写入接口"></a>

WriteFile 使用 `lpOverlapped=NULL`，按 DWORD 长度分段并以实际完成量推进输出，见 [WriteFile 同步语义](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)。日志留在调用方当前 HOST/GUEST 环境；错误值只随线程上下文切换交接。

### 格式化与文本期限

普通日志前缀为 `[tid=<真实线程 ID，十进制> t=<真实 QPC 计数>]`。不同线程可用真实 QPC 对齐记录，不建立全局调用序列。诊断日志仅含调用方正文与换行。

共源格式化算法不依赖 CRT，按本构建 Windows C ABI 解释 printf 的整数、浮点、字符、字符串、指针和 `%n`，支持标志、字段宽度、精度及长度修饰符；`%p` 使用本 ABI 固定宽度大写十六进制。窄字符串为 UTF-8；显式 `%ls` / `%lc` 在输出边界编码为 UTF-8，孤立 UTF-16 代理项保留为 `\uXXXX`。浮点十进制从 binary64 实际值生成并按最近偶数舍入，不修改浮点环境。计长遍只计算 `%n` 的输出位置，填写遍才写入目标。API 参数和 handler 的 UTF-16 文本同样在各自输出边界转换。

## 状态、所有权与期限

### 线程日志句柄声明

线程文件名为 `<真实pid>-<真实tid>.log`，CreateFileW 使用 `GENERIC_WRITE / FILE_SHARE_READ / CREATE_ALWAYS / FILE_ATTRIBUTE_NORMAL`；同名旧文件截断，本线程独占写入。完整 TLS 组合布局归 runtime，取得与回收入口见 [线程登记与回收](../L2-runtime/thread.md#线程登记与回收)。

```mermaid
flowchart TD
    INIT[trace_init] --> DIR[g_trace_dir：初始化 cwd 下的绝对目录]
    INIT --> FAULT[trace_fault_file：进程期诊断文件]
    DIR -->|借用目录| THREAD[runtime_thread_open]
    THREAD --> HANDLE[HOST 后端 TLS 块首<br/>uint64_t thread_log_file]
    HANDLE -->|HOST/GUEST 经 common_thread_tls 借用| LOG[本线程同步写入]
    HANDLE -->|停止、返回、callback、Uc 关闭| KEEP[保留同一句柄]
    HANDLE -->|DLL_THREAD_DETACH| CLOSE[关闭并清除]
    DIR --> END[Windows 进程结束时回收]
    FAULT --> END
```

```c
/* trace.c 文件私有；调用外部 API 时按 HANDLE 原型取回。 */
uint64_t trace_fault_file; /* PE32所有者定义，native只读借用原句柄。 */
```

## 失败边界

日志设施按可用契约使用，不为其自身建立、格式化、写入或关闭失败设计错误对象、重试、备用输出或递归诊断。

### 致命终止

```mermaid
flowchart TD
    INITFAIL[诊断建立前：common 私有资源初始化失败] --> DIRECT[直接 TerminateProcess<br/>STATUS_UNSUCCESSFUL]
    FAIL[诊断建立后：后端实际失败，发现处记录一次] --> BOUNDARY{原接口能否返回}
    BOUNDARY -->|能| RECORD[common_failure_record：写 runtime-fault.log]
    RECORD --> RETURN[调用方按原接口清理、返回错误]
    BOUNDARY -->|不能| FATAL[common_failure_fatal：写 runtime-fault.log]
    FATAL --> DIRECT
    GUEST[guest 指令异常或普通 API 错误] --> WINDOWS[按原 Windows / UC 语义处理]
```

诊断只消费发现处已有的操作名、原状态及必要地址、长度或现场标量。NTSTATUS 使用原值低 32 位，Win32 扩展错误使用发现处取得的 GetLastError；未定义扩展错误的接口记录实际返回值。例如：

```c
common_failure_record("runtime_failure operation=RtlCreateUserStack status=0x%016llx",
    (unsigned long long)(uint32_t)status);
```

自有现场安装或正式故障投递的 NtContinue / NtRaiseException 实际返回、无法完成既定 NX 交接，均沿不可返回分支；断点初始化测量仍由 exception 消费真实返回。UC_CTL_WIN_INIT 创建 guest 栈失败记录 RtlCreateUserStack 原状态后返回 UC_ERR_NOMEM。其余后端资源和系统调用失败的分支由所属接口决定，日志不承担分类或恢复。诊断建立前的边界见 [core 初始化失败](core.md#初始化失败)。

## WoW64 原生输出与同源格式化

WoW64 的 AMD64 `trace.c` 沿原函数编译，完整复用格式化及 UTF-16 输出转换；`va_list` 只由本 ABI 的真实调用帧消费。线程日志句柄仍借用 PE32 TLS 首字段，`trace_fault_file` 仍由 PE32 `trace_init` 唯一定义并持有，原生端只读同一 64 位句柄值。原生帧用自身 `IO_STATUS_BLOCK` 调用已有 ntdll 的 `NtWriteFile`，QPC 用 `NtQueryPerformanceCounter`，tid 读实际 TEB64，致命终止用 `NtTerminateProcess`。不加载 kernelbase64，不复制格式化算法，不增加输出失败分支或备用输出。

`trace_bind_ntdll` 在进程初始化、原生消费者进入前绑定本模块的三个实际入口。导出定位实际失败返回 `STATUS_ENTRYPOINT_NOT_FOUND`，由已有 PE32 初始化帧诊断；绑定成功后沿原时序直接使用，不添加 ready 状态。原生输出对象只在当前调用帧借用，系统指针不缩为 PE32 指针。
