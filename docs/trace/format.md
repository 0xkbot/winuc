# API 参数、结果与干预日志格式

日志目录、句柄和写入失败归 [trace](README.md)，签名数据归[签名与内容类型](signatures.md)。本页定义可见文本；示例均为格式说明，不是运行证据。

日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h)和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。有已知内容布局的指针只打印展开内容；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。类型和布局只用于内部解码。

## 调用时记录

API 日志包括调用前的参数行，以及满足[结果记录条件](#调用结果记录)时的结果行。dispatch 在进入具体 HOOK 或原目标前打印参数，调用返回样本后再处理结果。名称识别见 [dispatch 的日志、解析与签名](../dispatch.md#日志解析与签名)。系统调用虽然已准备好封装或 NT 入口，日志仍按原始门寄存器和参数视图取值，具体见 [syscall](../syscall.md#syscall)。签名只用于日志，不参与参数传递。

运行时按[签名生成器](signatures.md#签名生成器)给出的根布局解码；已识别名称但未收录签名时，调用前只打印绑定名称，不带括号、参数或普通返回值日志，不将未知参数表示为零参数。该名称行与参数行受同一 `g_log_calls` 开关控制，原调用和业务 HOOK 照常执行。句柄按声明宽度输出（HANDLE 为指针宽度，HFILE 为 int 宽度）；void 或不完整目标只打印地址，不因数值恰好命中函数而改按函数指针格式化。

参数来源由本次 CPU 实际执行 ABI 决定，内容图只描述值的类型和内容大小，位置图描述寄存器、栈、分片及间接传递。运行时不再按参数序号或结构体大小推算调用约定。带长度关联的字符串参数从同一参数描述取得长度索引，再通过其生成位置读取长度。

普通函数从原调用帧取值；系统调用使用原始门参数视图，AMD64 首参位置映射至 R10。直接返回值从 runtime 已有返回 CPU 现场按位置读取；间接返回值从入口保存的隐藏缓冲区地址观察读取。隐藏指针槽实际读取失败时结果为 `<unreadable>`。生成图与读取规则见 [签名契约](signatures.md#abi-位置与取值)，签名不参与原生参数传递。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_vlog` 经 `time_counter` 取得所属 ABI 的真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](../handlers/time.md) 的时间改写影响。HOST 路径调用 `QueryPerformanceCounter`；PE32 内嵌 AMD64 路径使用配置中的原生 `RtlQueryPerformanceCounter`。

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
| 函数指针 | `0x` 小写十六进制地址；取得绑定名或所属模块直接导出名时附 `(名称)`，名称来源归 [dispatch](../dispatch.md#日志解析与签名) |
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

参数的 ABI 解码和格式化在 dispatch 的内部日志步骤中完成。寄存器值取自本承载线程本次实际调用的输入，栈与内容经 common 观察读取。参数内容中的函数指针名称经 [dispatch](../dispatch.md#日志解析与签名) 查询 api 的模块符号索引取得。行缓冲随内容增长，结构体层级和字符串不作固定截断；内容在进入 HOOK 前一次性读取和格式化，不保留跨调用的参数副本。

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

返回值从调用返回样本时的现场读取：x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。

待返回记录的建立、真实返回消费、异常或关闭时的放弃，以及干预结果去重，由 [dispatch 的待返回记录与范围](../dispatch.md#待返回记录与范围)统一定义。


## 干预行为记录

具体 HOOK 完成模拟或参数改写，并消费完本次输出及状态后，打印动作和实际结果。行中包含本次返回值时调用 `call_log_result`，否则调用 `trace_log`。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟返回：0
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"，返回=0x00000000
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值、返回值及有效完成量；参数日志已表达的内容无需重复。数值格式沿用[调用时记录](#调用时记录)的表格，结构体保留成员名，不输出参数内存地址。没有取得的原值，以及接口未提供的返回值或完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 将本次 HRESULT 与改写内容放在同一干预行中，经 `call_log_result` 打印，此后不再为该调用输出结果行。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。WMI 和 DXGI 的 HRESULT 也使用 `0x` 加八位小写十六进制。

干预日志独立于 SDK 签名和 g_log_calls，在动作实际完成时同步写入；g_log_calls 只控制 API 调用参数行与结果行。g_log_calls 关闭时没有待返回记录，`call_log_result` 只调用 trace_vlog 写入。

UI 自动确认的行为归 [ui](../handlers/ui.md)。直接确认通过 call_log_result 记录选定按钮和结果；真实模态调用先记录确认请求，实际返回后记录返回结果。两者独立于普通参数日志开关，不把消息已投递表达为调用已完成。

## DLL 启动入口改写事件

runtime 在 RUN 自动准备 CONTEXT 的 DLL 入口成功返回、消费真实 BOOL 后，发现启动入口字段与调用前不同，即通过 trace_log 在当前线程日志同步记录一次事件，再进入自动续行。x86 / WoW64 的字段名为 EAX，x64 为 RCX。事件只包含所属模块基址、字段名、原入口与新入口；CONTEXT 中的原入口与新入口均为实际 VA，不采用公开 RUN entry 的 RVA 表示。地址采用 0x 十六进制，沿用 tid/t 前缀。下面是格式示例：

```text
[tid=4812 t=48213383001] 异常事件：DllMain 改写启动入口，模块=0x76320000，字段=EAX，原入口=0x78e1bf28，新入口=0x4e10000
```

该事件独立于 SDK 签名与 g_log_calls，暂停后继续不重复打印；每次新的 DLL 入口调用可产生自己的事件。它描述样本对启动现场的改写，不投递 Windows exception，不写后端致命故障通道。未改写、DllMain FALSE、手工提供第三参数或纯 emu_start 调用均不补造事件。TLS callback 不产生专用日志。日志写入失败沿 trace 的既有失败边界处理。
