# trace：API 参数与干预日志

本文定义日志目录、故障通道、[签名生成器](signatures.md#签名生成器)、签名查找和线程日志的内部契约。`trace_log` 记录文本，dispatch 的 `call_log_result` 将结果标记为已报告，并写入干预日志；调用方包括 [memory](../handlers/memory/README.md#接管入口)、[time](../handlers/time.md#同原型时间-hook) 等同原型 handler。日志接口和 SDK 元数据均在 C 层内部使用，Python 脚本通过 WinUc 使用 UC 与 Windows API 复用能力。

内部声明位于 `trace.h`。`trace.c` 管理目录、`g_log_calls` 与最小故障通道；`trace_log.c` 按两种 ABI 共源编译，借用本次 runtime 帧提供的 tid 与日志句柄，负责线程日志写入；`sigdb_find` 只编译承载版本，查询同一份生成签名表。

## 阅读导航

| 文档 | 内容 |
|---|---|
| [签名与内容类型](signatures.md) | SDK 元数据结构、ABI 布局、签名查找与构建生成 |
| [日志格式](format.md) | 参数行、结果行、干预行及实际观察失败的表达 |
| [dispatch 待返回记录与范围](../dispatch.md#待返回记录与范围) | 记录建立、消费、放弃及干预结果标记 |

## 职责与输出

trace 负责每线程同步 UTF-8 文本日志。dispatch 按 SDK 生成签名格式化本次调用参数，已识别名称但无签名时只打印绑定名称，具体 handler 在完成实际干预后打印结果；trace 只负责文本格式化与写入。

日志目录是 trace 初始化时进程当前工作目录下的 `trace` 子目录。guest 执行前，`trace_init` 通过 GetCurrentDirectoryW 取得一次当前工作目录，拼成 `<cwd>\trace` 绝对路径，再调用 CreateDirectoryW。返回 `ERROR_ALREADY_EXISTS` 表示目录已存在，不算失败。该路径由 trace 唯一持有，初始化后只读；样本之后改变工作目录不会影响它。runtime 经 [g_trace_dir](#写入接口) 借用该路径来构造线程文件路径，不保存目录副本，也不改变 guest 工作目录。

`trace_init` 读取一次环境变量 `UNICORN_WIN_LOG_CALLS`：值恰为 `0` 时关闭 API 调用名称、参数及结果日志，其余值和未设置时开启；结果存于进程期只读的 `g_log_calls`。干预记录和[DLL 启动入口改写事件](format.md#dll-启动入口改写事件)始终开启。

日志句柄的打开与关闭只在本节定义。每个承载线程首次进入后端时，env 在非 VEH 的资源初始化处直接调用一次 CreateFileW，打开 `<cwd>\trace\<pid>-<tid>.log`；pid、tid 为十进制真实 ID。首次进入的时点包括 `uc_emu_start` 调用、[初始化装载](../loader.md#接口)的调用方、真实 callback 入口，或首次 NX 后负责恢复 HOST 续行的 landing 入口。

CreateFileW 使用 `GENERIC_WRITE`、`FILE_SHARE_READ`、`CREATE_ALWAYS`、`FILE_ATTRIBUTE_NORMAL`，同名旧文件会被截断重写，运行中允许其它进程只读查看。HANDLE 仅存于 [runtime_thread_t.identity.trace_file](../runtime/threads.md#线程状态与交接接口)。在线程存活期间，该承载线程复用句柄并独占写入；env 确认线程句柄 signaled 后，在回收步骤中直接调用 CloseHandle。一次 `uc_emu_start` 返回不会关闭线程日志。日志保留文件内的写入顺序，不建立跨线程全局调用序列；跨线程对齐使用行前缀中的 `t=` 计数。

线程日志的 CreateFileW 失败时，env 在发现处经 common 的[最小致命通道](#写入接口)记录一次 `operation=CreateFileW` 及实际失败码，然后终止。`trace_init` 的 CreateDirectoryW 失败或最小通道自身打开失败，都发生在最小通道可用之前；此时没有记录目的地，直接沿 [common 的致命终止](../common/failure.md#致命终止)路径结束。

## 同步写入与真实调用帧

日志格式化和结果标记各由一份源码生成所需 ABI 的入口。HOST 与原生 AMD64 handler 都调用 `call_log_result`。该函数在报告时重新读取当前日志范围（scope）的待返回数组（pending）及栈顶，将本次结果标为已报告，再交给 `trace_vlog` 写入。scope 和 pending 的完整定义见 [dispatch](../dispatch.md#待返回状态与接口)。后端不另写一套 native64 日志或结果记录实现，不跨 ABI 传递 `va_list`，也不在每个日志函数中判断执行模式。

`trace_vlog` 从当前实际调用帧借用线程 tid 与日志句柄，并调用 `time_counter` 读取一次真实 QPC 计数。它使用本次 ABI 的 `va_copy` 先计算完整行长度，再将文本写入当前调用帧的动态栈缓冲；两次格式化使用同一个前缀计数值。两种编译版本共用 UTF-8 格式化和 `NtWriteFile` 同步写入循环，`IO_STATUS_BLOCK` 则使用所属 ABI 的局部结构。调用方保证格式串和 `%s` 指向的文本在同步调用期间有效；参数标量来自当前调用帧，不保存参数副本，也不另开日志通道。

栈缓冲随真实调用帧正常返回或 Windows 展开失效，不使用私有堆、PE32 CRT、长度预检或备用分配器；真实栈探测和展开交所属 ABI 的系统机制。资源生命周期依据 [栈分配](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/alloca)。

## 写入接口

以下声明是引擎内部接口，生命周期与 [runtime](../runtime/README.md) 的线程登记、终止回收相接：

```c
// trace_init 写一次的 <cwd>\trace 绝对路径（私有堆，NUL 结尾），进程期只读；env 线程登记时借用它拼接日志文件路径。
extern const wchar_t *g_trace_dir;
// trace_init 预开的最小故障通道 <cwd>\trace\runtime-fault.log 句柄；trace 唯一持有，进程期有效。
static HANDLE trace_fault_file;
// guest 执行前一次：取得当前工作目录并建立 <cwd>\trace，预开最小故障通道 <cwd>\trace\runtime-fault.log；
// 失败时没有记录目的地，直接终止（见职责与输出）。
void trace_init(void);
// 当前已登记的真实线程、无项目锁、非 VEH；参数只借用至返回。
// printf 风格 UTF-8 格式串，统一添加 tid/t 前缀和换行；
// 本 ABI 的私有 NtWriteFile 同步写当前线程的 trace_file，不重复打开文件。
// 共源的完整行计长与栈缓冲；本 ABI 的错误值保护，va_list 不跨 ABI。
// 调用处决定打印时点和开关；此处不查询签名或读取 guest 内容。
void trace_log(const char *format, ...);
// 与 trace_log 共用格式化及同步写入，借用 args 至返回；结果标记归 dispatch。
void trace_vlog(const char *format, va_list args);
// 必要的最小故障路径：预开 NT IO；借用 common 已形成的完整 UTF-8 单行文本字节及实际长度（含结尾 \n）。
// 同步写入后结束借用，不生成字段、前缀或换行，不读取 guest，不使用 CRT/通用格式化、堆或项目锁。
void trace_runtime_fault(const void *bytes, size_t size);
// 初始化后借用进程期句柄，无分配、无锁、无所有权转移；用于首次原生 AMD64
// 交接在 HOST32 根建立前发生的实际失败，经真实 NtWriteFile 写同一通道后终止。
HANDLE trace_runtime_fault_handle(void);
```

目录建立、线程日志打开和关闭由资源所有者直接调用 CreateDirectoryW、CreateFileW、CloseHandle；HOST 与原生干预行都使用本 ABI 的私有 NtWriteFile，不增加文件生命周期协议，也不做句柄预检。写入按 ULONG 长度分段，逐段消费实际完成字节；IOSB 与错误处理属于本次真实帧。

`trace_log` 自身的 NtWriteFile 失败时，不再调用 `trace_log`；common 生成 `operation=NtWriteFile` 的固定单行文本，将其交给最小通道后终止（见[致命终止](../common/failure.md#致命终止)）。env 的初始化与回收操作，以及 `trace_log`，都在各自内部边界保留 LastError 和 TEB.LastStatusValue，避免污染 guest。

后端自身失败的固定行格式、字段来源和返回或终止动作统一归 [common](../common/failure.md#致命终止)。trace_runtime_fault 只借用已生成字节并同步写入预开通道；最小通道 IO 失败直接终止，不递归诊断。参数内容的纯观察读取失败只影响该位置的格式化结果。

内部失败复用 common 的固定行格式和共源 trace_runtime_fault。HOST 从 trace_runtime_fault_handle 借用唯一句柄，原生编译版本从只读配置的 fault_file 借用同一句柄；首次原生 AMD64 根建立前也可写入。写入和实际失败终止使用各自 ABI 的私有 NtWriteFile/NtTerminateProcess，IO 循环不在 common 重复实现。句柄的取得与生命周期仍归 trace，不建立另一个日志通道或句柄所有者。

## 状态与所有权

SDK 生成签名及共享内容布局是只读元数据，api 在符号登记时关联，dispatch 借用它们完成本次格式化。参数文本、递归展开链和日志行均是单次调用的局部资源，返回前释放；后端不建立通用 pre/post 参数封送或后台日志线程。跨调用的待返回记录由 [dispatch](../dispatch.md#待返回记录与范围)唯一持有，不保存参数副本。具体干预复用 `trace_log` / `call_log_result`，不为各类动作增加专属事件接口。

每线程日志句柄的打开与关闭见[职责与输出](#职责与输出)，句柄存放于 [runtime 的线程状态](../runtime/threads.md#线程状态与交接接口)；HOST 与原生日志都只借用当前线程已有句柄写入，内部辅助保护两种 TEB 的实际错误值。最小故障通道由 trace_init 预开，进程期有效。不进入后端的辅助线程不登记日志身份、不打开日志文件，也不产生 trace 输出。

干预结果标记的接口与范围归 [dispatch](../dispatch.md#干预结果标记)。TLS callback 不建立专用日志入口或返回采集；普通 API 日志仅在通用边界消费 runtime 已有现场。
