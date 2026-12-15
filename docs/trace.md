# trace：API 参数与干预日志

本文定义日志目录、故障通道、[签名生成器](#签名生成器)、签名查找和线程日志的内部契约。`trace_log` 记录文本，dispatch 的 `call_log_result` 将结果标记为已报告，并写入干预日志；调用方包括 [memory](handlers/memory.md#接管入口)、[time](handlers/time.md#同原型时间-hook) 等同原型 handler。日志接口和 SDK 元数据均在 C 层内部使用，Python 脚本通过 WinUc 使用 UC 与 Windows API 复用能力。

内部声明位于 `trace.h`。`trace.c` 管理目录、`g_log_calls` 与最小故障通道；`trace_log.c` 按两种 ABI 共源编译，借用本次 runtime 帧提供的 tid 与日志句柄，负责线程日志写入；`sigdb_find` 只编译承载版本，查询同一份生成签名表。

## 职责与输出

trace 负责每线程同步 UTF-8 文本日志。dispatch 按 SDK 生成签名格式化本次调用参数，具体 handler 在完成实际干预后打印结果；trace 只负责文本格式化与写入。

日志目录是 trace 初始化时进程当前工作目录下的 `trace` 子目录。guest 执行前，`trace_init` 通过 GetCurrentDirectoryW 取得一次当前工作目录，拼成 `<cwd>\trace` 绝对路径，再调用 CreateDirectoryW。返回 `ERROR_ALREADY_EXISTS` 表示目录已存在，不算失败。该路径由 trace 唯一持有，初始化后只读；样本之后改变工作目录不会影响它。runtime 经 [g_trace_dir](#写入接口) 借用该路径来构造线程文件路径，不保存目录副本，也不改变 guest 工作目录。

`trace_init` 读取一次环境变量 `UNICORN_WIN_LOG_CALLS`：值恰为 `0` 时关闭参数及结果日志，其余值和未设置时开启；结果存于进程期只读的 `g_log_calls`。干预记录始终开启。

日志句柄的打开与关闭只在本节定义。每个承载线程首次进入后端时，env 在非 VEH 的资源初始化处直接调用一次 CreateFileW，打开 `<cwd>\trace\<pid>-<tid>.log`；pid、tid 为十进制真实 ID。首次进入的时点包括 `uc_emu_start` 调用、[初始化装载](loader.md#接口)的调用方、真实 callback 入口或首次 NX landing。

CreateFileW 使用 `GENERIC_WRITE`、`FILE_SHARE_READ`、`CREATE_ALWAYS`、`FILE_ATTRIBUTE_NORMAL`，同名旧文件会被截断重写，运行中允许其它进程只读查看。HANDLE 仅存于 [runtime_thread_t.identity.trace_file](runtime.md#线程状态与交接接口)。在线程存活期间，该承载线程复用句柄并独占写入；env 确认线程句柄 signaled 后，在回收步骤中直接调用 CloseHandle。一次 `uc_emu_start` 返回不会关闭线程日志。日志保留文件内的写入顺序，不建立跨线程全局调用序列；跨线程对齐使用行前缀中的 `t=` 计数。

线程日志的 CreateFileW 失败时，env 在发现处经 common 的[最小致命通道](#写入接口)记录一次 `operation=CreateFileW` 及实际失败码，然后终止。`trace_init` 的 CreateDirectoryW 失败或最小通道自身打开失败，都发生在最小通道可用之前；此时没有记录目的地，直接沿 [common 的致命终止](common.md#致命终止)路径结束。

## 签名与内容类型

日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h)和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。有已知内容布局的指针只打印展开内容；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。类型和布局只用于内部解码。

Windows SDK 头文件经 Clang 批量生成日志签名及内容布局，覆盖已声明且 ABI 可解码的 API。每个后端构建同时生成并编入 x86 与 x64 两套只读表；api 登记符号时按所属 ABI 关联，不按后端指针宽度解释样本参数。CMake 调用[签名生成器](#签名生成器)，以 `UC_WIN_LIBCLANG` 指定的 libclang 解析本机 Windows SDK 头文件。libclang 默认路径为仓库 `build/llvm/bin/libclang.dll`；`scripts/build.ps1 -LLVMDir` 同时选择编译器与此库。

生成结果不入库。生成表在进程期内长期只读，参数按声明顺序关联 ABI 宽度和内容布局图；结构体成员名用于内容展示。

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
    size_t size;                   // 目标 ABI 字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t *element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    size_t count;                  // 结构成员数或固定数组长度，其余为 0
    const api_value_field_t *fields; // 结构体/联合体/计数字符串成员；不借用 guest 对象
};
typedef struct api_signature {
    const char *name;
    unsigned count;
    const api_value_type_t *const *args; // count 个只读根布局指针，按声明顺序借用至进程结束
    const api_value_type_t *ret;         // 返回值根布局；void 返回为 NULL，不打印结果行
    const int *text_extents;     // 可解析的字符串长度形参；0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_signature_t;

// 返回生成表的只读借用，进程期有效；未收录返回 NULL，不输出该次 API 日志。
// 生成表按 name 字节序排序，二分查找；无锁、不分配，任意线程可调用。定义在 trace_log.c，表本身在生成源文件中。
const api_signature_t *sigdb_find(const char *name, bool code64);
```

### 签名生成器

生成器为 `scripts/gen-sigdb.ps1`。它在 PowerShell 中通过 `Add-Type` 编译 C#，再经 P/Invoke 调用构建指定的 `libclang.dll` C 接口，包括 `clang_parseTranslationUnit`、游标遍历、`clang_Type_getSizeOf`、`clang_Cursor_getOffsetOfField`、`clang_getFunctionTypeCallingConv` 和 `clang_isFunctionTypeVariadic` 等。生成器统一在 64 位 PowerShell 中加载 x64 libclang，解析参数决定目标位数。若由 32 位进程启动，脚本经 `%SystemRoot%\Sysnative` 以 64 位 PowerShell 重新执行自身。

| 项 | 规则 |
|---|---|
| 输入 | 固定头文件入口 `scripts/sigdb.h` 引入的实际 Windows / NT / COM / DXGI SDK 头文件；扩充头文件覆盖范围时只修改此文件 |
| 解析目标 | `--target=x86_64-pc-windows-msvc` / `i686-pc-windows-msvc`，include 路径取构建环境的 `INCLUDE`（本机 SDK 10.0.26100.0 与 MSVC），布局与后端编译一致 |
| 收录 | 收录 SDK / MSVC 头文件中不带定义的函数声明，不要求 `dllimport`：`winternl.h` 的 `NtClose`、`NtOpenFile` 等只以 `__kernel_entry` 声明（本机 SDK 10.0.26100.0 `um/winternl.h` 第 463–466 行）。排除 builtin（无源位置）、clang 资源目录内的头文件声明（intrinsic）和 inline 定义。函数若包含变参、向量参数、按值聚合参数或聚合返回（隐藏返回参数），也予以排除；调用约定只收录 x64 默认约定，以及 x86 stdcall、cdecl |
| 同名 | 同名声明只收录首个，名称唯一，供二分查找 |
| COM 方法 | 对 SDK 的 `接口名Vtbl` 结构中的函数指针字段，生成器生成 `接口名::方法名` 签名。参数、返回类型与调用约定直接取自该函数指针类型，复用普通函数的分类与排除规则。首项 `This` 表示对象身份地址，不展开内部 vtable；不另写一份 COM 参数表 |
| 根类别 | `HANDLE` 及 `DECLARE_HANDLE` 生成的 `struct X__ *` 为指针宽度 UNSIGNED；typedef 链含 `NTSTATUS` / `HRESULT` 为 STATUS；`char` 目标指针为 ANSI；目标的 typedef 链含 `wchar_t` 为 UTF16（C 模式下 `wchar_t` 是 `unsigned short` 的 typedef，规范类型不能区分，字符数组元素同样按此识别）；`UNICODE_STRING` / `ANSI_STRING`（含 `STRING`）记录为对应计数字符串；函数指针为 FUNCTION_POINTER；`void` 或不完整目标为 UNKNOWN 布局；整数按有无符号取 SIGNED / UNSIGNED，`float` / `double` 为 FLOAT |
| 布局 | 生成器按 libclang 给出的目标位数大小与成员位偏移，生成结构体、联合体、匿名成员、位域、数组与向量的布局，其中向量按数组处理。匿名成员以 `clang_Cursor_isAnonymousRecordDecl` 判定，生成 NULL 成员名；libclang 23 为匿名成员拼写合成名，不返回空串。同一类型只生成一个节点，指针目标与成员共享节点，自引用结构经节点指针成环 |
| 输出 | 构建目录 `sigdb_<arch>.c`：只读 `api_value_type_t` / `api_value_field_t` 节点、各签名参数数组，以及按名称排序的 `api_signature_t` 表；CMake 以 `add_custom_command` 生成，依赖脚本与 `scripts/sigdb.h`，经 `sigdb_generate` 目标排序后编入 `unicorn` / `unicorn_static` 目标 |
| 失败 | libclang 解析出错误级诊断或脚本异常时以非零退出，构建失败；不输出部分表 |

## 调用时记录

一次 API 调用记录由参数行与结果行组成：dispatch 在进入具体 HOOK 或原目标前打印参数行，调用返回样本后打印结果行（见[调用结果记录](#调用结果记录)）。名称识别见 [dispatch 的日志、解析与签名](dispatch.md#日志解析与签名)。syscall在准备实际封装或NT入口后，仍按原始门寄存器与参数视图打印，具体见 [syscall](syscall.md#syscall)。签名只用于日志，不参与参数传递。

运行时按[签名生成器](#签名生成器)给出的根布局解码；未收录的签名跳过该次 API 日志，原调用和业务 HOOK 照常执行。句柄按声明宽度输出（HANDLE 为指针宽度，HFILE 为 int 宽度）；void 或不完整目标只打印地址，不因数值恰好命中函数而改按函数指针格式化。

参数来源由本次 CPU 实际执行 ABI 决定，取值类别与宽度直接使用根布局的 `kind` 和 `size`；带长度关联的字符串参数也按其根布局的 `size` 读取指针。x64 的前四个参数中，FLOAT 从对应 XMM 位置读取；SIGNED、UNSIGNED、STATUS 和各类指针（包括 FUNCTION_POINTER）从对应整数寄存器读取；其余参数从 ABI 栈位置读取。x86 按 `size` 和参数栈布局读取。返回值解码按 `call_return_t.code64` 选择本次实际返回 ABI，不在每条签名中另存架构或指针宽度。

该规则同时适用于普通函数原帧和syscall的原始门参数视图。复杂结构体指针仍按指针 ABI 取值，随后沿目标布局展开内容。未知内容布局只影响值的格式化，不另设参数分类或宽度副本。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`t` 用于跨线程日志的时间对齐：`trace_log` 直接调用真实 QueryPerformanceCounter，取得十进制原生计数值，不经过 guest 时间视图，也不受 [time](handlers/time.md) 的时间改写影响。同一进程各线程日志的 `t` 可直接比较先后。正文由调用处按需要打印。下面是格式示例，不是运行证据：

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

调用返回样本后，同一线程日志打印结果行 `函数名 返回=<值>`，返回值按签名 `ret` 布局使用上表格式（指针、句柄、无符号为十六进制，BOOL 等有符号为十进制，NTSTATUS / HRESULT 为 8 位十六进制）。签名 `ret` 为 NULL（void 返回）时不打印结果行。下面是格式示例，不是运行证据：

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

```mermaid
sequenceDiagram
    participant D as dispatch
    participant P as 本线程待返回调用栈
    participant H as HOOK / 原 Windows 函数
    participant E as env NX landing
    participant T as trace_log
    D->>T: 参数行
    D->>P: 压入 {签名, 返回 PC, 入口 SP}
    D->>H: 进入 HOOK 或原目标
    opt HOOK 在干预日志中已表达结果
        H->>P: call_log_result 标记当前层栈顶已报告
    end
    H-->>E: 按原 ABI 返回样本，受管落点经 NX
    E->>D: call_return：本次实际返回现场
    loop 记录数高于当前层 calls.base，且栈顶入口 SP 低于当前 SP
        D->>P: 弹出栈顶
        opt PC 等于返回 PC、未标记已报告且 ret 非 NULL
            D->>T: 结果行
        end
    end
```

| 项 | 规则 |
|---|---|
| 写入 | g_log_calls 开启时，dispatch 在打印参数行后、进入 HOOK 或原目标前压入一条记录；HOOK 路径即使没有签名也压入（签名为 NULL，只用于标记），使 HOOK 执行期间栈顶就是本次调用 |
| 返回 PC / 入口 SP | 普通调用为入口栈顶返回地址与入口 SP；syscall 为门续行与适配后临时帧的入口 SP |
| 消费 | runtime 在原生交接返回后，以及 TLS 包装的普通返回边界调用 `call_return`，仅消费当前帧 `calls.base` 以上的记录。范围内的记录若入口 SP 不低于当前 SP，表示调用仍在进行（如原 API 内回调），予以保留 |
| 放弃 | 调用帧已弹出但 PC 与返回 PC 不符时，只移除该条记录。到达公开异常完成落点或[实例关闭](runtime.md#实例关闭)完成落点时，记录数退回本范围基线，余项不打印结果。嵌套执行返回和分析暂停均保留在途记录，包括展开期间的暂停 |
| HOOK 结果 | `call_log_result` 只标记当前层范围内的栈顶；已在干预行表达返回值时不再打印结果行，未产生干预、沿原调用返回时照常打印；无活动层或本层没有记录时只写干预行 |
| 回收 | 所属 Uc 实例关闭时释放记录数组 |

每个 Uc 实例拥有一份记录数组，遵循该实例的执行同步前提，不加全局锁。实际 HOST 执行帧借用所属实例的 `call_state`：同实例嵌套以当前计数建立 `calls.base`，另一实例使用自己的数组与基线。层的寿命见 [runtime](runtime.md#执行入口与宿主续行)，记录结构与范围消费见 [dispatch](dispatch.md#日志解析与签名)。同层 Windows 回调继续共用当前范围，数组容量在实例期内复用。

## 干预行为记录

具体 HOOK 完成模拟或参数改写，并消费完本次输出及状态后，打印动作和实际结果。行中包含本次返回值时调用 `call_log_result`，否则调用 `trace_log`。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟返回：0
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"，返回=0x00000000
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值、返回值及有效完成量；参数日志已表达的内容无需重复。数值格式沿用[签名与内容类型](#签名与内容类型)的表格，结构体保留成员名，不输出参数内存地址。没有取得的原值，以及接口未提供的返回值或完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 将本次 HRESULT 与改写内容放在同一干预行中，经 `call_log_result` 打印，此后不再为该调用输出结果行。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。WMI 和 DXGI 的 HRESULT 也使用 `0x` 加八位小写十六进制。

干预日志独立于 SDK 签名和 g_log_calls，在动作实际完成时同步写入；g_log_calls 只控制 API 调用参数行与结果行。g_log_calls 关闭时没有待返回记录，`call_log_result` 只调用 trace_vlog 写入。

日志和结果标记各使用一份源码编译为实际调用 ABI 的入口。HOST 与原生 AMD64 handler 都调用 `call_log_result`，在本次真实报告点重新读取同一 scope 的 pending 根并标记，再交 `trace_vlog`；不保留独立的 native64 日志或结果记录实现，不把 va_list 跨 ABI 传递，也不增加逐函数模式判断。

`trace_vlog` 从当前实际帧借用线程 tid 与日志句柄，调用 time_counter 读取一次真实 QPC。用本次 ABI 的 va_copy 先计算完整行长度，再填充本次帧的动态栈缓冲；前缀时间不因两次格式化刷新。两种编译版本共用同一 UTF-8 格式化与 NtWriteFile 同步写入循环，IO_STATUS_BLOCK 为本次 ABI 的局部结构。格式和 %s 名称在本次同步调用期间保持有效，参数标量来自本帧，不保存参数副本或另开日志通道。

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

SDK 生成签名及共享内容布局是只读元数据，api 在符号登记时关联，dispatch 借用它们完成本次格式化。参数文本、递归展开链和日志行均是单次调用的局部资源，返回前释放；后端不建立通用 pre/post 参数封送或后台日志线程。跨越一次调用的只有[调用结果记录](#调用结果记录)中的待返回记录，即签名指针、返回 PC、入口 SP 和已报告标记，不保存参数副本。具体干预复用 `trace_log` / `call_log_result`，不为各类动作增加专属事件接口。

每线程日志句柄的打开与关闭见[职责与输出](#职责与输出)，句柄存放于 [runtime 的线程状态](runtime.md#线程状态与交接接口)；HOST 与原生日志都只借用当前线程已有句柄写入，内部辅助保护两种 TEB 的实际错误值。最小故障通道由 trace_init 预开，进程期有效。不进入后端的辅助线程不登记日志身份、不打开日志文件，也不产生 trace 输出。

干预结果标记的接口与范围归 [dispatch](dispatch.md#干预结果标记)。TLS callback 的日志返回采集由 loader 的同原型调用桩完成，只提供 call_return_t，不采完整 CPU 或安装现场。
