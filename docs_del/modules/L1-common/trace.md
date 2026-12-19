# trace：日志与后端诊断

对应源文件：`src/backend/common/trace.c`。公共声明归 `common.h`；共源格式化算法在当前 ABI 直接运行，局部文本缓冲由本次调用帧持有。本页定义日志资源、同步输出、后端失败记录及终止。

日志属于按既定契约使用的基础设施，调用日志始终开启。不设计日志自身建立、格式化、写入或关闭失败的处理分支、错误对象、重试、备用输出或递归诊断。`runtime-fault.log` 专门记录后端实际失败，使用与普通日志相同的格式化能力；它不是日志失败的备用通道。

common 不查询 Uc、签名、pending 或具体策略，也不读取 guest 内容。日志内容与记录时点由调用方决定。使用与保存方法见[阅读日志](../../guide.md#日志与跨进程写入归档)。

## 类型与接口

### 线程日志句柄声明

```c
/* 线程首次非 VEH 登记帧取得 <真实pid>-<真实tid>.log，保存到唯一 HOST TLS 槽。
 * CreateFileW 使用 GENERIC_WRITE / FILE_SHARE_READ / CREATE_ALWAYS / FILE_ATTRIBUTE_NORMAL；
 * 同名旧文件截断，本线程独占写入。DLL_THREAD_DETACH 关闭并清除，停止与执行返回保留。
 * HOST/GUEST 两种 ABI 定位同一槽，不各存一份日志句柄。 */
extern __declspec(thread) uint64_t runtime_thread_log_file;
```

### 日志写入声明

```c
/* 当前真实线程的普通日志调用帧使用，不持项目锁，也不在 VEH 中调用。
 * printf 风格 UTF-8，添加真实 tid/QPC 前缀和换行。
 * 使用共源格式化算法在本帧缓冲形成完整文本，按当前外部 ABI 同步写本线程文件，可阻塞。
 * API 参数/返回文本由 runtime 提供，干预文本由具体 handler 提供；trace 不查询签名或读取 guest。
 * va_list 不跨 ABI。
 * 日志设施按可用前提使用，不提供其自身失败结果。 */
void trace_log(const char * __ptr64 format, ...);
/* 与 trace_log 共用线程、ABI、锁、阻塞和借用约束；不保存 args。 */
void trace_vlog(const char * __ptr64 format, va_list args);
```

### 通道与目录声明

```c
/* trace_init 取得初始化 cwd，保存其下 trace 目录的绝对路径。
 * 线程登记帧借用构造文件名；guest 改变当前目录不改变日志输出位置。 */
extern const wchar_t * __ptr64 g_trace_dir;
/* guest 前初始化线程在 HOST 调用一次，无项目锁、非 VEH。
 * 取得 cwd、建立 trace 目录并预开 runtime-fault.log，再保存长期目录。
 * 目录和文件 IO 可阻塞，不执行样本；资源由 trace 持有至进程结束。 */
void trace_init(void);
```

### 后端失败记录与终止声明

```c
/* 在后端实际失败的发现处调用，包含 VEH、汇编交接和线程日志建立前。
 * 调用方不持项目锁；format 为后端静态格式串，参数只使用已取得的标量或静态文本。
 * 在当前 ABI 的真实调用帧中借用参数，复用普通日志的共源格式化算法，
 * 同步写 runtime-fault.log 并添加换行，不添加 tid/QPC 前缀；IO 可阻塞。
 * 不使用堆或 CRT，不执行样本，不读取 guest，不取得业务资源；不跨 ABI 传递变参。
 * 返回后调用方按原接口返回错误；日志设施自身不产生失败结果。 */
void common_failure_record(const char * __ptr64 format, ...);
/* 与 record 的参数、线程、锁、阻塞和借用约束相同。
 * 在同一真实调用帧完成记录，HOST 直接 TerminateProcess，GUEST 原生帧使用实际 ABI 的终止入口，
 * 以 STATUS_UNSUCCESSFUL（0xC0000001）终止，不返回。
 * 被记录的原错误值只用于诊断，不充当进程退出状态。 */
__declspec(noreturn) void common_failure_fatal(const char * __ptr64 format, ...);
```

调用方直接用格式串表达本次失败，不构造错误对象、字段有效位或专用故障行。记录函数只负责写日志，致命函数在记录后终止；可返回与不可返回的选择来自实际失败接口，不能由日志实现改变。

## 函数控制流交接图

```mermaid
flowchart TD
    INIT[trace_init] --> DIR[保存目录并预开 runtime-fault.log]
    THREAD[线程首次登记] --> FILE[取得本线程日志文件]
    LOG[trace_log / trace_vlog] --> PREFIX[真实 tid / QPC 前缀]
    PREFIX --> FORMAT[trace_format_prefix / trace_format_body：计长并填写本帧缓冲]
    FILE --> WRITE[按当前 ABI 同步写本线程日志]
    FORMAT --> WRITE
    WRITE --> RETURN[沿原调用帧返回]
    FAILURE[后端实际失败的发现处] --> REPORT[common_failure_record / common_failure_fatal]
    REPORT --> BODY[复用 trace_format_body]
    DIR --> FAULT[同步写 runtime-fault.log]
    BODY --> FAULT
    FAULT --> RESULT{原接口的失败边界}
    RESULT -->|可返回| ERROR[调用方返回原错误]
    RESULT -->|不可返回| END[当前真实调用帧终止进程]
```

日志调用留在当前线程上下文内，不切换 HOST/GUEST 或安排后台任务。HOST 和 GUEST 使用同一权威日志资源；GUEST 通过[后端 TLS 定位](core.md#tls-定位声明)借用 HOST 保存的线程日志句柄。后端诊断使用进程期诊断文件，因而可在普通线程日志建立前使用，也不需要捕获或查询业务现场。

## 职责与输出

runtime_thread_open 和 DLL_THREAD_DETACH 决定线程文件的取得与回收时点，存储及 IO 归 trace。执行停止、返回和 callback 保留同一文件，不建立执行期日志对象。跨线程可用真实 QPC 对齐记录，不建立全局调用序列。

## 同步写入与真实调用帧

| 步骤 | 动作与期限 |
|---|---|
| 普通前缀 | 本次帧读取一次真实 tid 和 QueryPerformanceCounter；计长与填充使用同一值 |
| 正文格式化 | 本 ABI va_copy 后用 trace_format_body 计长并填写本帧缓冲；普通日志和诊断使用同一共源算法 |
| 同步写入 | HOST 直接调用 WriteFile；GUEST 原生帧使用实际 ABI 的写入入口。按入口长度类型分段，本次完成量只用于推进输出，不形成日志自身失败协议 |
| 返回或系统展开 | 本帧缓冲失效，不保存变参、文本地址或回调，不建立后台队列 |

普通日志添加 `[tid=<真实线程 ID，十进制> t=<真实 QPC 计数>]` 前缀和一个换行。诊断日志使用调用方给出的正文及换行，不读取 tid、QPC 或 Uc。UTF-16 内容由 dispatch 或具体 handler 在输出边界转为 UTF-8，孤立代理项保留为 `\uXXXX`。

栈缓冲及正常展开交所属 ABI 处理，见 [Microsoft 栈分配](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/alloca)。

## 写入接口

公共接口完整原型见[日志写入声明](#日志写入声明)及[后端失败记录与终止声明](#后端失败记录与终止声明)。目录、文件创建和关闭由资源所有者直接使用 Windows API。HOST 对已同步打开的文件直接调用 WriteFile，lpOverlapped=NULL，完成量由本帧 DWORD 接收，不为同步写入切 ABI，见 [WriteFile 同步语义](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-writefile)。GUEST x64 文本在本帧形成和消费，使用其实际 ABI 的写入入口，不把 x64 缓冲或 va_list 转交 x86 HOST，不建立日志专用业务服务或自动回切桥。日志设施的返回状态不驱动诊断、重试、终止或备用输出。

日志在当前执行域完成，不逐次保存恢复错误值；HOST/GUEST 错误值只随环境切换交接。参数内容按真实 ABI 和签名直接读取，后端内部非法读不能转换为格式化结果。

### 格式化与文本期限

普通日志在当前帧读取一次真实 tid/QPC，trace_format_prefix 形成前缀，trace_format_body 格式化调用方正文，末尾追加换行。诊断只格式化正文并追加换行。两遍格式化使用本 ABI 的 va_copy，返回后以 va_end 结束借用；前缀标量只读取一次。

PE32 内嵌 AMD64 代码不能把 C32 CRT 导入当作 AMD64 入口使用。这里保留实际需要的共源 printf 格式化算法，两种 ABI 各自运行同一算法，不增加另一位数 CRT 装载或部署依赖。数字编码是该算法的共用步骤，前缀和正文直接向本帧字节缓冲输出，不另建接收回调、长度状态对象或字符串长度包装。

```c
/* 以下均为 trace.c 文件私有算法。当前调用帧使用，无项目锁，不分配或执行 IO。
 * bytes 为 NULL 时只返回所需字节数；非 NULL 时，调用方提供计长所得的完整空间，
 * 返回实际填写的字节数，不添加 NUL。存储与参数借用仅到本次调用结束。
 * 这里的 NULL 只选择计长动作，不是资源失败或缺省输出。 */
static uint64_t trace_format_number(char * __ptr64 bytes, uint64_t value, unsigned base);
/* format/args 按当前真实 ABI 解释，保持原 printf 风格日志语义；
 * 内部指针固定为 64 位，不将 va_list 或格式化动作转交其它 ABI。 */
static uint64_t trace_format_body(char * __ptr64 bytes,
    const char * __ptr64 format, va_list args);
/* tid/counter 是本次已读取的值；与 body 共用数字编码算法。 */
static uint64_t trace_format_prefix(char * __ptr64 bytes, uint32_t tid, uint64_t counter);
```

缓冲在同步输出后随本次真实调用帧失效。算法不借用 guest、Uc 或 pending，也不为日志自身失败提供额外结果、重试或备用输出。

## 业务日志的消费者

common 只处理调用方交付的文本，不读取 SDK 参数、匹配返回帧或解释异常。调用参数和结果的完整格式、递归展开、字符串转换及结果去重归 runtime 的调用记录功能；本页的[干预行为记录](#干预行为记录)只定义调用方交付文本的格式和示例。系统未处理异常通知的字段、触发条件和 pending 保留归 runtime 的异常通知功能。这些消费者使用本页相同的同步输出，不使日志依赖它们的状态。

DLL 启动入口改写事件由 [loader 的 RUN 初始化流程](../L3-loader/init.md#dll-启动入口改写事件)产生，日志仍使用本页通用前缀、同步写入；common 不解释启动 CONTEXT 或判断事件触发条件。

## 干预行为记录

本节记录日志消费者的输出约定，不给 common 增加运行时状态访问。`call_log_result` 的 pending/reported 处理由 runtime 的 call.c 完成，随后调用本文件的通用日志接口；common 不定位或修改该状态。

具体 HOOK 完成模拟或参数改写，并消费完本次输出及状态后，打印动作和实际结果。行中包含本次返回值时调用 `call_log_result`，否则调用 `trace_log`。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟返回：0
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"，返回=0x00000000
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值、返回值及有效完成量；参数日志已表达的内容无需重复。干预行使用具体 handler 的格式串，结构体保留成员名，不输出参数内存地址。time 的时间值、计数与时长使用十进制，NTSTATUS 使用 `0x` 加不补零的小写十六进制；这些干预行不经过普通参数及结果行的类型格式化。没有取得的原值，以及接口未提供的返回值或完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 将本次 HRESULT 与改写内容放在同一干预行中，经 `call_log_result` 打印，此后不再为该调用输出结果行。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。WMI 和 DXGI 的 HRESULT 使用 `0x` 加八位小写十六进制。

调用与干预日志始终开启；干预日志不依赖 SDK 签名，在动作实际完成时同步写入。是否存在待返回记录以及如何去重由调用方的 call.c 处理，不改变 common 的写入接口。

UI 自动确认的行为归 [ui](../L2-runtime/handler/ui.md#ui-自动确认)。直接确认通过 call_log_result 记录选定按钮和结果；真实模态调用先记录确认请求，实际返回后记录返回结果。两种日志均按真实完成边界写入，不把消息已投递表达为调用已完成。


## 通道与目录接口

完整声明见[通道与目录声明](#通道与目录声明)。trace_init 在 common 系统入口建立后调用，先形成初始化 cwd 下的 trace 目录并预开诊断文件，再保存长期目录；线程文件建立时直接借用该目录。两种 ABI 的 trace 代码访问同一份目录和句柄，外部文件调用使用当前真实 ABI。

## 致命终止

```mermaid
flowchart LR
    FAIL[后端实际失败] --> BOUNDARY{原接口能否返回}
    BOUNDARY -->|能| RECORD[common_failure_record：格式串与已有错误值]
    RECORD --> RETURN[调用方清理自有资源并返回原 uc_err]
    BOUNDARY -->|不能| FATAL[common_failure_fatal：记录后终止]
    GUEST[guest 指令异常或普通 API 错误] --> WINDOWS[按原 Windows / UC 语义处理]
```

诊断在实际失败的发现处写一次，上层不重复。调用方直接指定操作名、原状态码及已有的地址、长度或现场标量，不为诊断新增现场采集、数据对象或字段协议。格式串中的文本由后端提供，不读取 guest 字符串。普通日志和诊断使用同一共源格式化算法；VEH 中的诊断直接写进程期诊断文件，不借用尚未建立的线程日志，不使用堆、CRT 或项目锁。

| 后端实际失败 | 记录内容及后续行为 |
|---|---|
| 自有现场安装或故障投递的 NtContinue / NtRaiseException 实际返回 | 记录本次操作和原 NTSTATUS；不能完成交接时终止。断点初始化测量仍按 exception 文档消费其真实返回 |
| 无法完成既定我方 NX 交接 | 记录实际失败操作、原状态及已有 PC/SP 或地址，随后终止 |
| UC_CTL_WIN_INIT 创建 guest 栈失败 | 记录 RtlCreateUserStack 的原状态，释放本次已取得资源并返回 UC_ERR_NOMEM |
| 其余后端自身资源或系统调用实际失败 | 按所属接口记录已有错误值及必要定位数据；调用方继续执行该接口既定的返回或终止动作 |

例如，可返回的栈创建失败由发现处直接调用：

```c
common_failure_record("runtime_failure operation=RtlCreateUserStack status=0x%016llx",
    (unsigned long long)(uint32_t)status);
```

该示例只说明调用形式。NTSTATUS 使用原值低 32 位，Win32 扩展错误来自发现处已取得的 GetLastError；未定义扩展错误的接口记录其实际返回值。诊断日志不承担错误分类或恢复，记录之后的资源释放和结果仍由所属调用帧负责。

日志初始化前发生的 common 系统入口或私有资源实际失败，仍沿原初始化终止边界处理；此时不增加备用目的地或日志建立协议。样本显式调用系统接口的错误和普通读取异常沿 Windows 原流程，内部 bug 不包装成样本错误或成功。

## 文件私有状态

```c
/* trace_init 预开 runtime-fault.log，common_failure_record/fatal 同步追加后端诊断。
 * 唯一句柄固定 64 位保存，调用时按外部 HANDLE 原型取回；进程结束时由 Windows 回收。 */
static uint64_t trace_fault_file;
```
