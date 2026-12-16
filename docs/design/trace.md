# 日志输出、格式与签名

本文定义线程日志与最小故障通道、同步写入接口、可见文本及只读签名图。使用者查看日志和归档的方法见[阅读日志](../guide.md#日志与跨进程写入归档)。

[输出与生命周期](#职责与输出) · [文本格式](#调用时记录) · [签名与生成](#签名结构与查找接口)

`trace_log` 记录文本，dispatch 的 `call_log_result` 将结果标记为已报告，并写入干预日志；调用方包括 memory、time 等同原型 handler。日志接口和 SDK 元数据均在 C 层内部使用。

内部声明位于 `trace.h`。`trace.c` 管理目录、`g_log_calls` 与最小故障通道；`trace_log.c` 按两种 ABI 共源编译，借用本次 runtime 帧提供的 tid 与日志句柄，在本文件内完成 UTF-8 行格式化与线程日志写入；`sigdb_find` 只编译承载版本，查询同一份生成签名表。

## 职责与输出

trace 负责每线程同步 UTF-8 文本日志。dispatch 按 SDK 生成签名格式化本次调用参数，已识别名称但无签名时只打印绑定名称，具体 handler 在完成实际干预后打印结果；trace 只负责文本格式化与写入。

日志目录是 trace 初始化时进程当前工作目录下的 `trace` 子目录。guest 执行前，`trace_init` 通过 GetCurrentDirectoryW 取得一次当前工作目录，拼成 `<cwd>\trace` 绝对路径，再调用 CreateDirectoryW。返回 `ERROR_ALREADY_EXISTS` 表示目录已存在，不算失败。该路径由 trace 唯一持有，初始化后只读；样本之后改变工作目录不会影响它。runtime 经 [g_trace_dir](#写入接口) 借用该路径来构造线程文件路径，不保存目录副本，也不改变 guest 工作目录。

`trace_init` 读取一次环境变量 `UNICORN_WIN_LOG_CALLS`：值恰为 `0` 时关闭 API 调用名称、参数及结果日志，其余值和未设置时开启；结果存于进程期只读的 `g_log_calls`。干预记录和[DLL 启动入口改写事件](#dll-启动入口改写事件)始终开启。

日志句柄的打开与关闭只在本节定义。每个承载线程首次进入后端时，env 在非 VEH 的资源初始化处直接调用一次 CreateFileW，打开 `<cwd>\trace\<pid>-<tid>.log`；pid、tid 为十进制真实 ID。首次进入的时点包括 `uc_emu_start` 调用、[初始化装载](loader.md#接口)的调用方、真实 callback 入口，或首次 NX 后负责恢复 HOST 续行的 landing 入口。

CreateFileW 使用 `GENERIC_WRITE`、`FILE_SHARE_READ`、`CREATE_ALWAYS`、`FILE_ATTRIBUTE_NORMAL`，同名旧文件会被截断重写，运行中允许其它进程只读查看。HANDLE 仅存于 [runtime_thread_t.identity.trace_file](runtime.md#线程状态与交接接口)。在线程存活期间，该承载线程复用句柄并独占写入；env 确认线程句柄 signaled 后，在回收步骤中直接调用 CloseHandle。一次 `uc_emu_start` 返回不会关闭线程日志。日志保留文件内的写入顺序，不建立跨线程全局调用序列；跨线程对齐使用行前缀中的 `t=` 计数。

线程日志的 CreateFileW 失败时，env 在发现处经 common 的[最小致命通道](#写入接口)记录一次 `operation=CreateFileW` 及实际失败码，然后终止。`trace_init` 的 CreateDirectoryW 失败或最小通道自身打开失败，都发生在最小通道可用之前；此时没有记录目的地，直接沿 [common 的致命终止](common.md#致命终止)路径结束。

## 同步写入与真实调用帧

日志格式化和结果标记各由一份源码生成所需 ABI 的入口。HOST 与原生 AMD64 handler 都调用 `call_log_result`。该函数在报告时重新读取当前日志范围（scope）的待返回数组（pending）及栈顶，将本次结果标为已报告，再交给 `trace_vlog` 写入。scope 和 pending 的完整定义见 [dispatch](dispatch.md#待返回状态与接口)。后端不另写一套 native64 日志或结果记录实现，不跨 ABI 传递 `va_list`，也不在每个日志函数中判断执行模式。

`trace_vlog` 从当前实际调用帧借用线程 tid 与日志句柄，并调用 `time_counter` 读取一次真实 QPC 计数。它使用本次 ABI 的 `va_copy` 先计算完整行长度，再将文本写入当前调用帧的动态栈缓冲；两次格式化使用同一个前缀计数值。两种编译版本共用 UTF-8 格式化和 `NtWriteFile` 同步写入循环，`IO_STATUS_BLOCK` 则使用所属 ABI 的局部结构。调用方保证格式串和 `%s` 指向的文本在同步调用期间有效；参数标量来自当前调用帧，不保存参数副本，也不另开日志通道。

栈缓冲随真实调用帧正常返回或 Windows 展开失效，不使用私有堆、PE32 CRT、长度预检或备用分配器；真实栈探测和展开交所属 ABI 的系统机制。资源生命周期依据 [栈分配](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/alloca)。

## 写入接口

以下声明是引擎内部接口，生命周期与 [runtime](runtime.md) 的线程登记、终止回收相接：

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

`trace_log` 自身的 NtWriteFile 失败时，不再调用 `trace_log`；common 生成 `operation=NtWriteFile` 的固定单行文本，将其交给最小通道后终止（见[致命终止](common.md#致命终止)）。env 的初始化与回收操作，以及 `trace_log`，都在各自内部边界保留 LastError 和 TEB.LastStatusValue，避免污染 guest。

后端自身失败的固定行格式、字段来源和返回或终止动作统一归 [common](common.md#致命终止)。trace_runtime_fault 只借用已生成字节并同步写入预开通道；最小通道 IO 失败直接终止，不递归诊断。参数内容的纯观察读取失败只影响该位置的格式化结果。

内部失败复用 common 的固定行格式和共源 trace_runtime_fault。HOST 从 trace_runtime_fault_handle 借用唯一句柄，原生编译版本从只读配置的 fault_file 借用同一句柄；首次原生 AMD64 根建立前也可写入。写入和实际失败终止使用各自 ABI 的私有 NtWriteFile/NtTerminateProcess，IO 循环不在 common 重复实现。句柄的取得与生命周期仍归 trace，不建立另一个日志通道或句柄所有者。

## 状态与所有权

SDK 生成签名及共享内容布局是只读元数据，api 在符号登记时关联，dispatch 借用它们完成本次格式化。参数文本、递归展开链和日志行均是单次调用的局部资源，返回前释放；后端不建立通用 pre/post 参数封送或后台日志线程。跨调用的待返回记录由 [dispatch](dispatch.md#待返回记录与范围)唯一持有，不保存参数副本。具体干预复用 `trace_log` / `call_log_result`，不为各类动作增加专属事件接口。

每线程日志句柄的打开与关闭见[职责与输出](#职责与输出)，句柄存放于 [runtime 的线程状态](runtime.md#线程状态与交接接口)；HOST 与原生日志都只借用当前线程已有句柄写入，内部辅助保护两种 TEB 的实际错误值。最小故障通道由 trace_init 预开，进程期有效。不进入后端的辅助线程不登记日志身份、不打开日志文件，也不产生 trace 输出。

干预结果标记的接口与范围归 [dispatch](dispatch.md#干预结果标记)。TLS callback 不建立专用日志入口或返回采集；普通 API 日志仅在通用边界消费 runtime 已有现场。
## 调用时记录

日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h)和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。有已知内容布局的指针只打印展开内容；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。类型和布局只用于内部解码。

以下示例均为格式说明，不是运行证据。

API 日志包括调用前的参数行，以及满足[结果记录条件](#调用结果记录)时的结果行。dispatch 在进入具体 HOOK 或原目标前打印参数，调用返回样本后再处理结果。名称识别见 [dispatch 的日志、解析与签名](dispatch.md#日志解析与签名)。系统调用虽然已准备好封装或 NT 入口，日志仍按原始门寄存器和参数视图取值，具体见 [syscall](syscall.md#门帧与适配)。签名只用于日志，不参与参数传递。

运行时按[签名生成器](#签名生成器)给出的根布局解码；已识别名称但未收录签名时，调用前只打印绑定名称，不带括号、参数或普通返回值日志，不将未知参数表示为零参数。该名称行与参数行受同一 `g_log_calls` 开关控制，原调用和业务 HOOK 照常执行。句柄按声明宽度输出（HANDLE 为指针宽度，HFILE 为 int 宽度）；void 或不完整目标只打印地址，不因数值恰好命中函数而改按函数指针格式化。

参数来源由本次 CPU 实际执行 ABI 决定，内容图只描述值的类型和内容大小，位置图描述寄存器、栈、分片及间接传递。运行时不按参数序号或结构体大小推算调用约定。带长度关联的字符串参数从同一参数描述取得长度索引，再通过其生成位置读取长度。

普通函数从原调用帧取值；系统调用使用原始门参数视图，AMD64 首参位置映射至 R10。直接返回值从 runtime 已有返回 CPU 现场按位置读取；间接返回值从入口保存的隐藏缓冲区地址观察读取。隐藏指针槽实际读取失败时结果为 `<unreadable>`。生成图与读取规则见 [签名契约](#abi-位置与取值)，签名不参与原生参数传递。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_vlog` 经 `time_counter` 取得所属 ABI 的真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](../handlers.md#时间视图与纯延时) 的时间改写影响。HOST 路径调用 `QueryPerformanceCounter`；PE32 内嵌 AMD64 路径使用配置中的原生 `RtlQueryPerformanceCounter`。

`t` 可用于跨线程时间对齐，但不建立全局调用顺序。不同线程的计数相差至多一个 tick 时，不能据此确定严格先后；一个 tick 等于 `1 / QueryPerformanceFrequency` 秒，见 [Microsoft QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。正文由调用处按需要打印。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL")
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect")
[tid=4812 t=48213377530] GetProcAddress(0x7ffb5a2a0000, #12)
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378950] CreateThread(NULL, 0x0, 0x401530, NULL, 0x0, NULL)
[tid=4812 t=48213379204] SetUnhandledExceptionFilter(0x7ffb5a2c4e10(UnhandledExceptionFilter))
[tid=4812 t=48213379377] SetFilePointer(0x84, -16, NULL, 0x2)
```

| 参数内容 | 格式化文本 |
|---|---|
| 有符号整数 | 按声明宽度解释的十进制数值，保留符号 |
| 无符号整数 / 句柄 | 按声明宽度解释的 `0x` 小写十六进制，不补零 |
| NTSTATUS / HRESULT | `0x` 加 8 位小写十六进制，如 `0xc0000005`、`0x80070005` |
| 浮点 | 实际浮点数值；非有限值为 NaN、Infinity、-Infinity |
| 空指针 | NULL |
| ANSI / UTF-16 字符串指针 | `"内容"` / `L"内容"`；ANSI 经 Windows ACP 转为 UTF-8 |
| 字符串类参数的值非零且小于 0x10000 | `#n`（n 为十进制值），不解引用；覆盖 GetProcAddress 序号、MAKEINTRESOURCE 等整数形式名称 |
| ANSI_STRING / UNICODE_STRING | 保留各成员，Buffer 按本次 Length 展开为字符串，MaximumLength 不充当内容长度 |
| 结构体及其指针 | `{成员=值, ...}`；嵌套结构和指向已知结构的指针继续按布局展开 |
| 联合体 / 位域 | 联合体列出 SDK 声明的重叠成员；位域按 bit_offset / bit_size 提取并按成员有无符号解释数值 |
| 固定字符数组 / 其它固定数组 | 带引号字符串 / `[元素值, ...]`，按声明的实际元素数读取 |
| void 指针 / 不完整类型目标 | `0x` 小写十六进制地址 |
| 函数指针 | `0x` 小写十六进制地址；取得绑定名或所属模块直接导出名时附 `(名称)`，名称来源归 [dispatch](dispatch.md#日志解析与签名) |
| 实际内容读取失败 / 转码失败 | 相应位置打印 `<unreadable>` / `<encoding_error=实际错误码>` |

复杂结构参数可按层级阅读；下例为 x64 NtOpenFile 的对象属性参数，实际日志在同一行打印，字符串内换行转义为 `\n`：

```text
{
  Length=0x30,
  RootDirectory=0x0,
  ObjectName={
    Length=0x18,
    MaximumLength=0x1a,
    Buffer=L"\\??\\C:\\a.txt"
  },
  Attributes=0x40,
  SecurityDescriptor=NULL,
  SecurityQualityOfService=NULL
}
```

成员和数组元素沿 SDK 布局递归格式化；联合体保留各声明视图，匿名成员按实际成员布局展开。结构体指针指回当前展开链中同一地址、同一布局的对象时写为 `<ref>`，表达本次对象关系；地址只用于内部识别，展开链只活在当前参数格式化期间。成员读取失败保留该成员位置并打印实际观察结果，其它成员继续打印。

指针指向的结构体按成员读取，嵌套记录和非字符数组逐项展开。位域只读取覆盖该位域的字节。固定字符数组按一个字符串显示。NUL 结尾的字符串指针按字符宽度读取，到第一个 NUL 结束。计数字符串分别读取 `Length`、`MaximumLength` 和 `Buffer`，非空 `Buffer` 依赖 `Length` 确定内容长度。无法读取所需字段时，相应位置显示 `<unreadable>`。

已收录签名的参数槽实际读取失败时，该参数打印 `<unreadable>`；其余参数仍按本次实际观察继续格式化。单个参数内容观察失败不会投递样本异常或改变 API 结果。

参数的 ABI 解码和格式化在 dispatch 的内部日志步骤中完成。寄存器值取自本承载线程本次实际调用的输入，栈与内容经 common 观察读取。参数内容中的函数指针名称经 [dispatch](dispatch.md#日志解析与签名) 查询 api 的模块符号索引取得。行缓冲随内容增长，结构体层级和字符串不作固定截断；内容在进入 HOOK 前一次性读取和格式化，不保留跨调用的参数副本。

字符串内容中的引号、反斜杠及控制字符生成可读转义，UTF-16 孤立代理项保留为 `\uXXXX`；格式化文本直接打印。普通 API 日志无需专用 handler。

## 调用结果记录

调用返回样本后，同一线程日志打印结果行 `函数名 返回=<值>`，返回值按签名 `ret` 布局使用上表格式（指针、句柄、无符号为十六进制，BOOL 等有符号为十进制，NTSTATUS / HRESULT 为 8 位十六进制）。签名 `ret.type` 为 NULL（void 返回）时不打印结果行。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378122] VirtualAlloc 返回=0x1f0000
[tid=4812 t=48213380410] NtClose(0x9c)
[tid=4812 t=48213380475] NtClose 返回=0xc0000008
[tid=4812 t=48213381230] CloseHandle(0x84)
[tid=4812 t=48213381251] CloseHandle 返回=1
```

结果行只打印返回值。SDK 中可识别的纯输出缓冲区在入口只打印地址，显式容量由其已有形参打印。源声明中可解析的字符串长度用于限制输入观察。依据 Windows SDK 10.0.26100.0 的 `shared/sal.h`，未定义 `_PREFAST_` 时，`_USE_DECLSPECS_FOR_SAL` 被取消，`_Out_` / `_Inout_` 展开为空，Clang 类型中不保留方向，生成器从原 SDK 形参声明取得可识别的直接标记。

返回值从调用返回样本时的现场读取，位置由生成的 ABI 描述决定。普通调用约定下，x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 整数、指针与 STATUS 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。x86 vectorcall 的标量浮点返回取 XMM0；向量与同质聚合按生成描述读取对应的向量寄存器或分片，不套用普通 x86 的 ST0 规则。

待返回记录的建立、真实返回消费、异常或关闭时的放弃，以及干预结果去重，由 [dispatch 的待返回记录与范围](dispatch.md#待返回记录与范围)统一定义。

## 干预行为记录

具体 HOOK 完成模拟或参数改写，并消费完本次输出及状态后，打印动作和实际结果。行中包含本次返回值时调用 `call_log_result`，否则调用 `trace_log`。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟返回：0
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"，返回=0x00000000
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值、返回值及有效完成量；参数日志已表达的内容无需重复。干预行使用具体 handler 的格式串，结构体保留成员名，不输出参数内存地址。time 的时间值、计数与时长使用十进制，NTSTATUS 使用 `0x` 加不补零的小写十六进制；这些干预行不经过普通参数及结果行的类型格式化。没有取得的原值，以及接口未提供的返回值或完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 将本次 HRESULT 与改写内容放在同一干预行中，经 `call_log_result` 打印，此后不再为该调用输出结果行。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。WMI 和 DXGI 的 HRESULT 使用 `0x` 加八位小写十六进制。

干预日志独立于 SDK 签名和 g_log_calls，在动作实际完成时同步写入；g_log_calls 只控制 API 调用参数行与结果行。g_log_calls 关闭时没有待返回记录，`call_log_result` 只调用 trace_vlog 写入。

UI 自动确认的行为归 [ui](../handlers.md#ui-自动确认)。直接确认通过 call_log_result 记录选定按钮和结果；真实模态调用先记录确认请求，实际返回后记录返回结果。两者独立于普通参数日志开关，不把消息已投递表达为调用已完成。

## DLL 启动入口改写事件

runtime 在 RUN 自动准备 CONTEXT 的 DLL 入口成功返回、消费真实 BOOL 后，发现启动入口字段与调用前不同，即通过 trace_log 在当前线程日志同步记录一次事件，再进入自动续行。x86 / WoW64 的字段名为 EAX，x64 为 RCX。事件只包含所属模块基址、字段名、原入口与新入口；CONTEXT 中的原入口与新入口均为实际 VA，不采用公开 RUN entry 的 RVA 表示。地址采用 0x 十六进制，沿用 tid/t 前缀。下面是格式示例：

```text
[tid=4812 t=48213383001] 异常事件：DllMain 改写启动入口，模块=0x76320000，字段=EAX，原入口=0x78e1bf28，新入口=0x4e10000
```

该事件独立于 SDK 签名与 g_log_calls，暂停后继续不重复打印；每次新的 DLL 入口调用可产生自己的事件。它描述样本对启动现场的改写，不投递 Windows exception，不写后端致命故障通道。未改写、DllMain FALSE、手工提供第三参数或纯 emu_start 调用均不补造事件。TLS callback 不产生专用日志。日志写入失败沿 trace 的既有失败边界处理。

## 签名结构与查找接口

Windows SDK 头文件经 Clang 批量生成日志签名及内容布局，覆盖已声明且 ABI 可解码的 API。每个后端构建同时生成并编入 x86 与 x64 两套只读表；api 登记符号时按所属 ABI 关联，不按后端指针宽度解释样本参数。CMake 调用[签名生成器](#签名生成器)，以 `UC_WIN_LIBCLANG` 指定的 libclang 解析本机 Windows SDK 头文件。libclang 默认路径为仓库 `build/llvm/bin/libclang.dll`；`scripts/build.ps1 -LLVMDir` 同时选择编译器与此库。

生成结果不提交到源码仓库。生成表在进程期内只读；每个参数按声明顺序指向自己的根布局节点，节点描述其内容大小、值类别和可展开内容。指针目标、结构体成员和数组元素通过节点之间的引用组成布局图；结构体成员名用于内容展示。

```c
typedef enum api_value_kind {
    API_VALUE_UNKNOWN,
    API_VALUE_SIGNED,
    API_VALUE_UNSIGNED,
    API_VALUE_STATUS,               // SDK 声明为 NTSTATUS / HRESULT 的值，打印为 32 位十六进制状态码
    API_VALUE_FLOAT,
    API_VALUE_POINTER,
    API_VALUE_FUNCTION_POINTER,
    API_VALUE_ANSI,
    API_VALUE_UTF16,
    API_VALUE_ANSI_STRING,
    API_VALUE_UNICODE_STRING,
    API_VALUE_RECORD,
    API_VALUE_ARRAY
} api_value_kind_t;
typedef struct api_value_type api_value_type_t;
typedef struct api_value_field {
    const char *name;               // SDK 成员名，打印为 成员=值；匿名成员为 NULL，直接展开子成员
    const api_value_type_t *type;   // 借用同一生成图中的成员类型
    size_t bit_offset, bit_size;    // 目标 ABI 的实际成员布局，包含位域
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;
    size_t size;                   // 内容字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t *element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    size_t count;                  // 结构成员数或固定数组长度，其余为 0
    const api_value_field_t *fields; // 结构体/联合体/计数字符串成员；不借用 guest 对象
};
typedef enum api_abi_space {
    API_ABI_GPR, API_ABI_VECTOR, API_ABI_X87, API_ABI_STACK,
} api_abi_space_t;
typedef struct api_abi_piece {
    api_abi_space_t space;
    unsigned index;                 // GPR 沿 runtime CPU 编号；向量沿 XMM/YMM 编号
    size_t source_offset;            // 寄存器内偏移或相对栈参数区锚点的偏移
    size_t value_offset, size;       // 在逻辑值中的目标偏移及贡献字节数
} api_abi_piece_t;
typedef enum api_abi_mode {
    API_ABI_DIRECT, API_ABI_INDIRECT,
} api_abi_mode_t;
typedef struct api_abi_location {
    api_abi_mode_t mode;
    unsigned count;
    const api_abi_piece_t *pieces;
} api_abi_location_t;
typedef struct api_value_spec {
    const api_value_type_t *type;
    const api_abi_location_t *location;
} api_value_spec_t;
typedef struct api_parameter {
    api_value_spec_t value;
    int text_extent;                 // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_parameter_t;
typedef struct api_signature {
    const char *name;
    unsigned count;
    const api_parameter_t *args;
    api_value_spec_t ret;            // ret.type == NULL 为 void，不读取 location
} api_signature_t;

// 返回生成表的只读借用，进程期有效；未收录返回 NULL，dispatch 对已识别的调用只打印绑定名称。
// 生成表按 name 字节序排序，二分查找；无锁、不分配，任意线程可调用。定义在 trace_log.c，表本身在生成源文件中。
const api_signature_t *sigdb_find(const char *name, bool code64);
```

## ABI 位置与取值

内容类型与 ABI 位置分离。DIRECT 的片段组成值，INDIRECT 的片段组成指针，再沿 type 读取对象。片段可描述多寄存器、栈和向量来源，运行时不按调用约定或结构体大小重新计算位置。参数的间接地址在入口读取；间接返回的位置描述入口隐藏指针，dispatch 将地址及实际读取结果保存在 pending，到真实返回时读取对象。void 不建立返回取值视图。

普通调用的栈参数区锚点为 x86 入口 SP+4、x64 入口 SP+0x28；系统调用采用原始门参数区，AMD64 的 RCX 参数位置映射至 R10。GPR 编号沿 runtime_cpu_state_t，VECTOR 的前 16 字节取已有 XMM，后 16 字节取已有 YMMH；X87 从已有 FXSAVE 逻辑 ST0 按声明浮点宽度转换，size 表示转换后的字节数，不复制原始 80 位作为 float/double。

调用约定、POD、HVA 和对齐只参与生成期的位置计算，不复制为运行时状态。平台规则依据 [Microsoft x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数与返回](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)、[fastcall](https://learn.microsoft.com/en-us/cpp/cpp/fastcall)、[thiscall](https://learn.microsoft.com/en-us/cpp/cpp/thiscall) 和 [vectorcall](https://learn.microsoft.com/en-us/cpp/cpp/vectorcall)。生成器将 x86 vectorcall 溢出 HVA 的引用分配到空闲整数参数寄存器，再使用栈。

所有类型、位置、参数与签名均由生成表持有，进程期只读；相同位置描述共享，不保存 guest 对象。字段格式化只读取当前成员涉及的片段，间接对象按成员观察，不拼装完整结构体副本。实际内容访问失败沿日志格式打印 `<unreadable>`，不拒绝或改写原 API 调用。

## 签名生成器

生成器为 `scripts/gen-sigdb.ps1`，在 64 位 PowerShell 中通过 Add-Type 编译 C#，经 P/Invoke 使用构建选择的 libclang。32 位启动时经 Sysnative 重新进入 64 位 PowerShell。命令为 `-Arch x86|x64 -Libclang <dll> -Groups <目录> -Out <源文件>`。

| 项 | 规则 |
|---|---|
| 输入 | `scripts/sigdb` 中各 `.c/.cpp` 文件各为一个 SDK 采集组；宏定义写在入口内，扩充采集时增加或修改所属组 |
| 解析 | 同一构建的 MSVC / Windows SDK INCLUDE、所选 LLVM 的资源头；Clang 资源头优先于 MSVC intrinsic 头。目标为 i686 / x86_64-pc-windows-msvc；C/C++ 按入口扩展名选择 |
| 遍历 | 收录无定义的外部函数声明，递归 namespace 与 extern C；排除 builtin、Clang intrinsic 及 inline 定义，不要求 dllimport |
| ABI | 将 x86 cdecl/stdcall/fastcall/thiscall/vectorcall、x64 默认/vectorcall 降为位置描述；覆盖可确定布局的按值聚合、间接参数、隐藏返回指针及 SSE/AVX 分片。不猜测变参尾部或尚无确定 ABI 的声明，它们不生成可解码签名，已识别名称仍打印 |
| 身份 | 类型按目标、声明身份与解析配置区分，不以结构体拼写作为唯一键。各组聚合为同一目标表；每份签名由当前声明生成，C++ 函数按实际修饰名关联，不发布跨重载或命名空间共用的裸名称。C 导出保留裸名称及对应修饰名，两者只关联同一声明生成的签名；同一导出键的重复声明收录首项。当前声明不支持解码时不登记其签名，也不借用其它同名声明。COM 接口方法继续使用接口名与方法名组成的键 |
| COM | 使用 Vtbl 固定方法签名，This 按对象身份地址输出；WMI / DXGI 的实际方法地址由初始化绑定取得，不由签名采集器识别 |
| 内容类别 | 沿原 typedef 规则识别 HANDLE/HFILE、NTSTATUS/HRESULT、ANSI/UTF16、计数字符串和函数指针；void 与不完整目标只打印地址。向量内容沿数组布局，结构体、联合体、匿名成员与位域使用目标布局 |
| 输出 | 所有组完成后统一生成 `sigdb_<arch>.c`，含类型、成员、共享位置、参数和按名称排序的签名表；每次后端构建编入 x86/x64 两套表，表本身使用 HOST 数据布局；入口文件及目录均为生成依赖，编辑、增加或删除组都会重新生成 |
| 失败 | 任一组解析错误或脚本异常使构建非零退出，不跳组或输出部分表；实际分配、日志 IO 与观察读取失败沿所属模块边界处理 |
