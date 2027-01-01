# trace：日志与后端诊断

承载 ABI 入口在 `src/backend/common/trace.c`，PE32 的原生 AMD64 入口在 `src/backend/runtime/wow64/common.c`。两者使用 `src/backend/common/trace_format.h` 的同一套行格式化和同步写入流程，各自在当前 ABI 发起实际 IO。承载 ABI 入口声明归 `src/backend/common/trace.h`。

## 职责与输出

trace 提供本线程普通日志的同步写入（`trace_log`）以及后端实际失败的记录与终止（`trace_failure_record` / `trace_failure_fatal`）。承载 ABI 的调用日志始终开启。API 参数和返回值由 runtime 在实际返回匹配后交付，干预及事件由各模块按自己的完成点交付；common 不查询 Uc、签名、pending 或读取 guest 内容。使用方法见[阅读日志](../../guide.md#日志与跨进程写入归档)。

<a id="通道与目录接口"></a>

## 类型与接口

### 日志写入声明

```c
/* 当前真实线程使用，无项目锁、非 VEH；同步 IO 可阻塞。
 * printf 风格 UTF-8，添加真实 tid/QPC 前缀和换行；va_list 按当前 ABI 解释。
 * 日志设施按可用前提使用，不提供其自身失败结果。 */
void trace_log(const char * format, ...);
/* PE32 的 AMD64 WoW64 调用点，使用同一线程文件和相同的 UTF-8 格式。 */
void wow64_amd64_trace(const char * format, ...);
```

`trace_log` 通过 `trace.c` 私有的 `trace_vlog` 读取 tid/QPC、格式化和写入。PE32+ 的 `trace_vlog` 在函数序言对齐自身的 AMD64 栈帧，`va_list` 继续引用调用方交付的原有参数槽。日志返回时恢复入口栈位置，handler 沿原 GUEST 调用帧继续。对齐由 clang-cl 生成，允许普通干预日志处理样本以偏移 8 字节的栈进入 handler 的调用。

```c
/* trace.c 私有。args 在本次同 ABI 调用中借用，线程、锁和阻塞条件沿 trace_log。 */
static void trace_vlog(const char *format, va_list args);
```

### 通道与目录声明

```c
/* 初始化 cwd 下 trace 目录的绝对路径；guest 改变 cwd 不改变输出位置。 */
extern const wchar_t * trace_directory;
/* guest 前初始化线程在 HOST 调用一次，无项目锁、非 VEH；目录和文件 IO 可阻塞。
 * 按追加语义打开诊断文件后，从私有堆保存持久目录。 */
void trace_init(void);
```

### 后端失败记录与终止声明

```c
/* 在后端实际失败的发现处调用，可用于 VEH、汇编交接和线程日志建立前。
 * 无项目锁；format 为后端静态格式串，参数只用已有标量或静态文本。
 * 按当前 ABI 同步写诊断文件，可阻塞；不使用堆或 CRT，不读取 guest。 */
void trace_failure_record(const char * format, ...);
/* 与 record 共用调用约束；进程退出状态固定为 STATUS_UNSUCCESSFUL（0xC0000001），
 * 被记录的原错误值只用于诊断。 */
__declspec(noreturn) void trace_failure_fatal(const char * format, ...);
/* PE32 的 AMD64 WoW64 调用点，原生诊断入口绑定后借用已预开的诊断文件。 */
__declspec(noreturn) void wow64_amd64_failure(const char * format, ...);
__declspec(noreturn) void wow64_amd64_failure_status(const char * operation, NTSTATUS status);
```

### 共源写入内部声明

```c
/* trace.c 私有。当前诊断无法继续或已完成致命输出时终止进程。 */
static __declspec(noreturn) void trace_terminate(void);
/* trace.c 及 wow64/common.c 各自私有。对应 WriteFile 或 NtWriteFile，成功才消费 written。 */
static bool trace_write_chunk(HANDLE file, const char *bytes, DWORD size, DWORD *written);
/* trace_format.h 私有共源。bytes 可空以计长，非空时写入本次正文或线程前缀。 */
static uint64_t trace_format_body(char *bytes, const char *format, va_list args);
static uint64_t trace_format_prefix(char *bytes, uint32_t tid, uint64_t counter);
/* 本次同步写入。成功才消费 written。 */
typedef bool (*trace_write_chunk_t)(HANDLE file, const char *bytes, DWORD size, DWORD *written);
/* 在本次实际 ABI 帧格式化完整日志行，按实际完成量写入。文件、变参及文本仅本次借用。 */
static void trace_write_line(HANDLE file, bool with_prefix, uint32_t tid, uint64_t counter,
    const char *format, va_list args, trace_write_chunk_t write_chunk);
```

## 函数控制流交接图

```mermaid
flowchart TD
    COMMON[common_init 完成] --> INIT[trace_init：取得 cwd、建立 trace 目录]
    INIT --> OPEN[以追加方式打开 runtime-fault.log，再保存长期目录]
    OPEN --> THREAD[runtime_thread_open：打开线程日志文件]
    OPEN --> DIAG[诊断通道可用：含线程日志建立前及 VEH]
    THREAD --> LOG[trace_log]
    THREAD --> AMD64[wow64_amd64_trace：PE32 的 AMD64 handler]
    LOG --> PREFIX[读取一次真实 tid/QPC]
    AMD64 --> PREFIX
    PREFIX --> FORMAT[trace_write_line<br/>两遍计长与填写，追加换行]
    DIAG --> FAIL[trace_failure_record / trace_failure_fatal / wow64_amd64_failure]
    FAIL -->|无前缀| FORMAT
    FORMAT --> WRITE[承载 ABI 的 WriteFile 同步写入]
    FORMAT --> WRITE64[WoW64 AMD64 handler 的 NtWriteFile 同步写入]
    WRITE --> DONE[按完成字节数继续，失败或零进度结束当次输出]
    WRITE64 --> DONE
```

<a id="同步写入与真实调用帧"></a>
<a id="写入接口"></a>

共源流程按 DWORD 长度分段，成功时以实际完成的字节数推进，失败或零进度结束当次输出。承载 ABI 的 WriteFile 使用 `lpOverlapped=NULL`。PE32 的 AMD64 handler 经真实 TEB32 的系统 TLS 原表定位后端模块块，借用本线程的日志句柄，在本机调用帧通过 x64 ntdll `NtWriteFile` 同步写入。日志留在调用方当前 HOST/GUEST 环境，错误值随线程上下文切换交接。 [WriteFile 同步语义](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)

### 格式化与文本期限

API 的[调用结果行](../L2-runtime/api.md#调用结果记录)由 runtime 在匹配返回后组成。trace 只在同步写入期间借用正文。写入返回后，runtime 释放本次格式化文本及匹配记录的自有存储。[调用记录释放](../L2-runtime/api.md#调用记录释放)与[线程日志句柄](#线程日志句柄声明)的期限各自独立，关闭 Uc 后同一线程后续写入仍使用原句柄。

普通日志前缀为 `[tid=<真实线程 ID，十进制> t=<真实 QPC 计数>]`。不同线程可用真实 QPC 对齐记录，不建立全局调用序列。诊断日志仅含调用方正文与换行。

共源格式化算法不依赖 CRT，按本构建 Windows C ABI 解释 printf 的整数、浮点、字符、字符串、指针和 `%n`，支持标志、字段宽度、精度及长度修饰符；`%p` 使用本 ABI 固定宽度大写十六进制。窄字符串为 UTF-8；显式 `%ls` / `%lc` 在输出边界编码为 UTF-8，孤立 UTF-16 代理项保留为 `\uXXXX`。浮点十进制从 binary64 实际值生成并按最近偶数舍入，不修改浮点环境。计长遍只计算 `%n` 的输出位置，填写遍才写入目标。API 参数和 handler 的 UTF-16 文本同样在各自输出边界转换。

`src/backend/common/text_format.h` 为 trace 和 API 返回格式化共用的字节生成实现。UTF-16 读取按明确的代码单元数消费，代理对合成 Unicode 码点，孤立代理项由编码函数按调用方所用的十六进制大小写写成 `\uXXXX`。整数转换按调用方提供的进制、最少位数和大小写写入本次缓冲，结果长度按字节计。trace 保持 printf 的宽度、精度和诊断用的栈存储，API 格式由 [返回时统一打印](../L2-runtime/api.md#返回时统一打印) 定义。

```c
/* text_format.h。写入或计量 digits 位起的整数文本，不计 NUL。 */
static inline unsigned text_format_uint(char *bytes, uint64_t value, unsigned base,
    unsigned digits, bool upper);
/* 按索引读一个 UTF-16 码元，或向前消费一个码点。 */
static inline uint16_t text_format_utf16_unit(const void *source, uint64_t index);
static inline uint32_t text_format_utf16_next(const void *source, uint64_t count, uint64_t *index);
/* 写入或计量转义与 UTF-8，返回字节数。 */
static inline unsigned text_format_unicode_escape(char *bytes, uint16_t unit, bool upper);
static inline unsigned text_format_utf8(char *bytes, uint32_t code, bool upper);
```

## 状态、所有权与期限

### 文件句柄

诊断文件 `runtime-fault.log` 以 `FILE_APPEND_DATA / FILE_SHARE_READ / OPEN_ALWAYS / FILE_ATTRIBUTE_NORMAL` 打开。系统在文件末尾写入诊断。同一工作目录的后续进程在前一写入句柄关闭后打开文件并继续追加。承载 ABI 和 PE32 的 AMD64 诊断借用同一句柄。

<a id="线程日志句柄声明"></a>

线程文件名为 `<真实pid>-<真实tid>.log`，CreateFileW 使用 `GENERIC_WRITE / FILE_SHARE_READ / CREATE_ALWAYS / FILE_ATTRIBUTE_NORMAL`；同名旧文件截断，本线程独占写入。完整 TLS 组合布局归 runtime，取得与回收入口见 [线程登记与回收](../L2-runtime/thread.md#线程登记与回收)。

```mermaid
flowchart TD
    INIT[trace_init] --> DIR[trace_directory：初始化 cwd 下的绝对目录]
    INIT --> FAULT[trace_fault_file：进程期诊断文件]
    DIR -->|借用目录| THREAD[runtime_thread_open]
    THREAD --> HANDLE[HOST 后端 TLS 块首<br/>uint64_t thread_log_file]
    HANDLE -->|本位数经 common_thread_tls 借用，WoW64 AMD64 经系统 TLS 原表借用| LOG[本线程同步写入]
    HANDLE -->|停止、返回、callback、Uc 关闭| KEEP[保留同一句柄]
    HANDLE -->|DLL_THREAD_DETACH| CLOSE[线程收尾时关闭句柄]
    DIR --> END[Windows 进程结束时回收]
    FAULT --> END
```

```c
/* trace.c 所有，WoW64 AMD64 诊断写入借用；按 HANDLE 原型消费。 */
extern uint64_t trace_fault_file;
```

## 失败边界

诊断文件建立所需的初始化操作实际失败时沿初始化前终止边界。首次打开线程日志文件时，`runtime_thread_open` 将 `CreateFileW` 的返回值存入线程 TLS。打开失败时线程接入照常继续，TLS 保留 `INVALID_HANDLE_VALUE`，本线程后续写入仍使用该值。写入失败结束当次输出，调用方沿原接口返回或终止。见 [线程接入失败边界](../L2-runtime/thread.md#失败边界)。

### 致命终止

WoW64 的诊断入口使用当前 ABI 写入并终止。PE32 已预开 `runtime-fault.log` 后，在原 AMD64 初始化调用中定位本进程的 AMD64 ntdll，并先绑定 `__chkstk`、`NtWriteFile` 和 `NtTerminateProcess`。定位失败返回 `STATUS_DLL_NOT_FOUND`，绑定失败返回 `STATUS_ENTRYPOINT_NOT_FOUND`，两者均携带操作名，由原 x86 HOST 调用点记录并终止。入口绑定后，`wow64_amd64_failure` 通过 AMD64 `NtWriteFile` 写同一文件，再通过 AMD64 `NtTerminateProcess` 以 `STATUS_UNSUCCESSFUL` 终止。

```mermaid
flowchart TD
    INITFAIL[诊断建立前：私有堆创建或诊断文件打开所需操作失败] --> DIRECT[直接 TerminateProcess<br/>STATUS_UNSUCCESSFUL]
    FAIL[承载 ABI：归诊断处理的后端失败] --> BOUNDARY{原接口能否返回}
    BOUNDARY -->|能| RECORD[trace_failure_record：写 runtime-fault.log]
    RECORD --> RETURN[调用方按原接口清理、返回错误]
    BOUNDARY -->|不能| FATAL[trace_failure_fatal：写 runtime-fault.log]
    FATAL --> DIRECT
    BINDFAIL64[AMD64 诊断入口绑定失败] -->|返回初始化调用方| FATAL
    FAIL64[PE32 的 AMD64 诊断入口已绑定：归诊断处理的致命失败] --> FATAL64[wow64_amd64_failure：写 runtime-fault.log]
    FATAL64 --> DIRECT64[AMD64 NtTerminateProcess<br/>STATUS_UNSUCCESSFUL]
    RAISE64[PE32 的 AMD64：正式 NtRaiseException 实际返回<br/>或候选 NX 页查询失败] --> STATUS64[RtlRaiseStatus 提交原 NTSTATUS]
    GUEST[guest 指令异常或普通 API 错误] --> WINDOWS[按原 Windows / UC 语义处理]
```

诊断消费操作名、状态及必要的地址、长度或现场标量。NTSTATUS 使用原值低 32 位，Win32 扩展错误使用失败处取得的 `GetLastError`。接口只有失败标记时，诊断可使用该操作定义的状态。私有堆分配失败记作 `STATUS_NO_MEMORY`，PE32 的 AMD64 展开表注册失败记作 `STATUS_UNSUCCESSFUL`。下面是创建 GUEST 栈失败的实际输出格式。

```c
trace_failure_record("runtime_failure operation=RtlCreateUserStack status=0x%08x",
    (unsigned)status);
```

自有现场安装的 `NtContinue` 实际返回时，各路径按当前 ABI 记录原 NTSTATUS 并终止。正式故障投递的 `NtRaiseException` 实际返回时，承载 ABI 记录原 NTSTATUS 并终止，PE32 的 AMD64 路径沿原生 GUEST 帧用 `RtlRaiseStatus` 提交系统状态。候选受管 NX 的页查询失败时，承载 ABI 记录原 Win32 错误并终止，PE32 的 AMD64 VEH 用 `RtlRaiseStatus` 提交原 NTSTATUS。相关行为见[异常投递](../L2-runtime/exception.md#仿真指令故障向-windows-投递)及 [context 失败边界](../L2-runtime/context.md#失败边界)。

`UC_CTL_WIN_INIT` 创建 GUEST 栈失败时，记录 `RtlCreateUserStack` 原状态，再返回 `UC_ERR_NOMEM`。其余后端资源和系统调用失败的分支由所属接口决定。诊断建立前的处理见 [core 初始化失败](core.md#初始化失败)。
