# 进程与反调试

> 所属：[handler 共同边界](handler.md)。

## 用途

本页定义 runtime 内 handler 模块的 process 主题：样本主模块身份与模块路径查询、本进程查询与亲和性掩码应答、反调试改写。process 通过同原型 HOOK 处理这些入口，Windows 管理实际线程、对象及资源；本进程退出、创建子进程和执行策略请求不注册 HOOK，沿 Windows 原流程执行。Win32 处理位于 `process.c`，两种 ABI 共用的 NT 入口位于 `process_policy.h`，登记接口归 `api/api.h`，共享画像接口归 `hardware/hardware.h`。

### 登记 API

| 入口组 | 处理 |
|---|---|
| GetModuleFileNameA/W、K32GetModuleFileNameExA/W、psapi GetModuleFileNameExA/W | 路径 HOOK：请求指向样本模块时返回 `runtime_image_path` 保存的原文件完整路径，其余交原函数，见[初始化样本的主模块身份](#初始化样本的主模块身份) |
| IsDebuggerPresent、CheckRemoteDebuggerPresent、NtQueryInformationProcess | 本进程反调试改写，见[反调试](#反调试) |
| GetProcessAffinityMask | 本进程按硬件画像输出掩码，见[进程查询入口](#进程查询入口) |

完整登记清单见 [api_exports 的内置登记](api_exports.md#内置登记)。

### 主线中的位置

process handler 在 api 分发后的 GUEST 真实调用帧中执行，按[共同功能链路](handler.md#功能链路图)完成本次调用并以原 API 类型返回。样本模块与原文件路径是 loader 发布的只读事实，见[进程状态](#进程状态)；线程、进程与对象的生命周期归 Windows。

### Wine 亲和性兼容

WinUc 初始化时将承载 PEB 的处理器数写为画像的 24。原 NT 亲和性查询及设置请求由固定 Wine 消费该字段，真实对象和调度由 Wine 管理。各信息类的掩码来源及服务端交接见 [PEB 亲和性补丁](../../L0-patches/wine/peb-affinity.md)。

## 类型与接口

### 实际同原型 API 入口

```c
/* src/backend/runtime/handler/process.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 普通入口从所属静态定义的 function 取得导出函数项，再取其 target；定义项的 function 在模块装载匹配时回填、卸载时清除。
 * 模块路径和样本身份来自runtime已发布事实；仅对既定对象范围改写查询。
 * 其它请求沿原Windows入口执行，输出长度、NUL、截断及错误值分别按该API处理。
 */
enum {
    PROCESS_GET_MODULE_FILE_NAME_A,
    PROCESS_GET_MODULE_FILE_NAME_EX_A,
    PROCESS_GET_MODULE_FILE_NAME_W,
    PROCESS_GET_MODULE_FILE_NAME_EX_W,
    PROCESS_IS_DEBUGGER_PRESENT,
    PROCESS_CHECK_REMOTE_DEBUGGER_PRESENT,
    PROCESS_GET_AFFINITY_MASK,
};
enum {
    PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_A,
    PROCESS_PSAPI_GET_MODULE_FILE_NAME_EX_W,
};
/* 各导出入口提供本次绑定，只有转入原调用时读取绑定目标。 */
static DWORD module_name_a(const api_export_define_t *definition, HMODULE module, LPSTR name, DWORD size);
static DWORD module_name_w(const api_export_define_t *definition, HMODULE module, LPWSTR name, DWORD size);
static DWORD module_name_ex_a(const api_export_define_t *definition, const char *entry,
    HANDLE process, HMODULE module, LPSTR name, DWORD size);
static DWORD module_name_ex_w(const api_export_define_t *definition, const char *entry,
    HANDLE process, HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_kernel32_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_kernel32_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_kernel32_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_kernelbase_get_module_file_name_a(HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_kernelbase_get_module_file_name_w(HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_kernelbase_k32_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name, DWORD size);
static DWORD WINAPI hook_psapi_get_module_file_name_ex_a(HANDLE process, HMODULE module, LPSTR name, DWORD size);
static DWORD WINAPI hook_psapi_get_module_file_name_ex_w(HANDLE process, HMODULE module, LPWSTR name, DWORD size);
static BOOL WINAPI hook_kernel32_is_debugger_present(void);
static BOOL WINAPI hook_kernel32_check_remote_debugger_present(HANDLE process, PBOOL present);
static BOOL WINAPI hook_kernelbase_is_debugger_present(void);
static BOOL WINAPI hook_kernelbase_check_remote_debugger_present(HANDLE process, PBOOL present);
static NTSTATUS NTAPI hook_ntdll_nt_query_information_process(HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned);
static BOOL WINAPI hook_kernel32_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                       PDWORD_PTR system_mask);
static BOOL WINAPI hook_kernelbase_get_process_affinity_mask(HANDLE process, PDWORD_PTR process_mask,
                                       PDWORD_PTR system_mask);
```

### 系统调用的本地 ABI 入口

两种 ABI 的实现单元共同使用以下声明。普通 DLL 表按导出名称使用具名项，原调用读取对应 DLL 的绑定地址。原目标访问函数从普通登记读取本 ABI 的函数指针，指令入口消费实际指令的 GUEST 现场并调用同一 handler。调用帧与返回约定见[指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
/* process_policy.h 的共享登记。 */
#define PROCESS_NT_HANDLERS(X) \
    X(QUERY_INFORMATION_PROCESS, NtQueryInformationProcess, hook_ntdll_nt_query_information_process, \
      (HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned), 5, 1)

API_NT_HANDLERS(PROCESS_NT_HANDLERS);

/* 编译期登记生成的本地原目标访问函数和指令入口。 */
static inline __typeof__(&NtQueryInformationProcess) hook_ntdll_nt_query_information_process_original(void);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_information_process_instruction(
    HANDLE process, PROCESSINFOCLASS info_class, PVOID info,
    ULONG length, PULONG returned);
```

### 进程初始化声明

```c
/* loader策略初始化线程，在guest执行前普通调用；无项目锁、非VEH。
 * 清除本ABI的PEB.BeingDebugged/NtGlobalFlag约定调试位，无对象交付或堆分配。 */
void process_init(void);
```

### 进程身份与查询的内部声明

```c
static bool sample_module(gaddr_t module); /* 消费runtime唯一模块事实与实际PEB；不增加模块引用。 */
static DWORD put_name(void * out, uint64_t unit, const void * text,
    uint64_t len, DWORD size, bool ex); /* 共享A/W输出与普通/Ex截断规则，返回写出字符数。 */
static DWORD put_name_w(LPWSTR name, DWORD size, bool ex); /* 借用runtime_image_path。 */
static DWORD put_name_a(LPSTR name, DWORD size, bool ex); /* 本帧ACP转换，临时文本本帧释放。 */
/* process_policy.h：受管进程的调试信息输出，消费原调用的结果。 */
static NTSTATUS process_write_debug_information(PROCESSINFOCLASS info_class, PVOID info,
    PULONG returned, NTSTATUS result);
```

### NT 查询覆盖的信息类

```c
enum { PROCESS_INFO_DEBUG_PORT = 7, PROCESS_INFO_DEBUG_OBJECT_HANDLE = 0x1E, PROCESS_INFO_DEBUG_FLAGS = 0x1F };
```

## 执行流程

主模块身份来自 loader；进程 handler 在自身 GUEST 调用帧内消费查询并返回。进程退出不转成公开执行调用的返回值。

### 进程函数控制流交接图

```mermaid
flowchart TD
    INIT["HOST：process_init"] --> DEBUG["写本进程约定的 PEB 调试初态"]
    NAME["GUEST：process_get_module_file_name_w / a<br/>及 ex 入口"] --> MODULE{"sample_module / 本进程主模块？"}
    MODULE -->|是| PATH["runtime_image_path → put_name_w / put_name_a<br/>按接口长度输出样本原路径"]
    MODULE -->|否| ORIGINAL["原 Windows 查询"]
    QUERY["process_is_debugger_present<br/>process_check_remote_debugger_present<br/>process_nt_query_information_process"] --> SELF{"本章接管的本进程查询？"}
    SELF -->|是| ANSWER["DebugPort / DebugObject / DebugFlags<br/>或 present 输出固定反调试结果"]
    SELF -->|否| ORIGINAL
    AFFINITY["process_get_process_affinity_mask"] --> MASK["本进程：hardware_processor_mask<br/>其它进程：原 API"]
    PATH --> RETURN["实际调用点日志 → 原 API 类型返回"]
    ANSWER --> RETURN
    MASK --> RETURN
    ORIGINAL --> RETURN
    EXIT["ExitProcess / TerminateProcess / 子进程 API"] --> WINDOWS["Windows 原进程调用与终止"]
```

`process_init` 不保存第二份样本身份；loader 持有 PEB 主模块改写及恢复资料。各查询的对象范围、输出与错误值见[进程查询入口](#进程查询入口)和[反调试](#反调试)。

### 初始化样本的主模块身份

主模块身份的改写、恢复及期限归 loader：EXE 构造成功时把承载 ABI 的 PEB.ImageBaseAddress 写为样本基址，关闭该 Uc 时写回原值；DLL、raw 和无映像构造不替换主模块。详见 [loader 状态](../../L3-loader/image.md#状态)。下表定义主模块身份处理与路径 HOOK 的范围：

| 入口 | 当前处理 |
|---|---|
| `GetModuleHandleW(NULL)`、`GetModuleHandleExW(…, NULL, …)` | 不注册 HOOK，由 Windows 消费当前进程的模块身份 |
| `FindResourceW(NULL, …)`、`FindResourceExW(NULL, …)`、`LoadResource(NULL, …)` | 不注册 HOOK，资源查找交 Windows |
| `LoadStringA/W(NULL, …)`、`K32GetModuleBaseNameW(GetCurrentProcess(), NULL, …)` | 不注册 HOOK，使用原 Windows 入口 |
| `LoadIconW(NULL, …)` | 不注册 HOOK；NULL 实例的系统预定义图标语义见 [LoadIconW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-loadiconw) |
| `GetModuleFileNameA/W(NULL, …)` | HOOK：NULL 视同当前 PEB.ImageBaseAddress 所指模块；该模块为样本模块时，按下文样本模块路径处理 |
| `GetModuleFileNameA/W(样本模块, …)` | HOOK：返回 runtime 只读事实 `runtime_image_path` 保存的原文件完整 Win32 路径，不暴露[指定基址](../../L3-loader/image.md#指定基址)副本路径，不受样本是否正在执行影响 |
| `K32GetModuleFileNameExA/W`、psapi 的 `GetModuleFileNameExA/W` | HOOK：进程参数为本进程（本次实际 ABI 的私有 NtCompareObjects，使用原型 HANDLE）且模块按上两行的规则为样本模块时同上；同址别名沿 api 的实际地址匹配 |

直接导出登记见 [api](api_exports.md#内置登记)。

对于样本模块路径，HOOK 写出 `runtime_image_path` 的原文件完整 Win32 路径。相对构造路径由 [loader](../../L3-loader/image.md#装载) 在装载时交 Windows 解析，不能将相对输入原样作为模块路径返回；后续当前目录变化不重算该路径。A 版本先以 `CP_ACP` 整体转换，再按对应接口的字符计数和缓冲区规则输出。

返回长度、NUL 与截断语义分别遵循 [GetModuleFileNameW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulefilenamew) 和 [GetModuleFileNameExW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulefilenameexw)，不将成功时清零 LastError 作为共同约定。其余参数情形，以及 module 为 NULL 但当前 PEB.ImageBaseAddress 不指向样本模块的情形，均按原形参调用原目标。

### 进程查询入口

本模块在实际 handler 调用帧直接按 HANDLE 原型调用本 ABI 的私有 NtCompareObjects，以状态是否为零判断本进程身份，反调试结果见下一节。GetProcessAffinityMask 先执行原 API，保留其进程掩码和 BOOL 返回值；本进程的系统掩码使用 `hardware_processor_mask()`，该字段改写不以原查询成功为前提。其它进程保留原查询输出。[进程掩码是系统掩码子集](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getprocessaffinitymask)属于接口语义；固定 Wine 的掩码来源由[既有平台补丁](#wine-亲和性兼容)处理，handler 不增加掩码比对、拒绝或成功兜底。画像输出与实际线程调度属于各自职责，后端不据此改变样本亲和性或补建调度。策略初始化时，`process_init` 清零 `PEB.BeingDebugged`，并清除 `PEB.NtGlobalFlag` 中掩码为 `0x70` 的位。

### 反调试

IsDebuggerPresent直接返回FALSE。CheckRemoteDebuggerPresent对本进程写FALSE并成功返回；其他进程仍调用原Windows函数。NtQueryInformationProcess仅对本进程的ProcessDebugPort、ProcessDebugObjectHandle和ProcessDebugFlags执行已确认反调试改写，其余信息类、其他进程及参数错误沿原Windows接口返回，不增加自有参数预检或异常兜底。

ProcessDebugPort输出零，ProcessDebugFlags输出非调试值1；ProcessDebugObjectHandle输出NULL，返回STATUS_PORT_NOT_SET，ReturnLength为当前外部ABI的HANDLE宽度。真实输出按本次外部ABI宽度写入；GUEST 地址数值保留完整宽度，内部对象指针使用承载 ABI 宽度。样本查询不触发线程暂停或进程调度。

### 本进程退出

一份样本使用一个承载进程。`exit`、`_exit`、`_Exit`、`quick_exit`、`ExitProcess`、`RtlExitUserProcess`、`TerminateProcess` 和 `NtTerminateProcess` 不注册退出专用 HOOK，沿普通原生调用或 syscall 门交 Windows。调用参数日志保留；CRT 自己调度退出回调、析构和缓冲处理，样本回调取指经 NX，执行后返回原 CRT/Windows 帧。后端不登记替代回调表、不另调 `_cexit`，不把真实进程退出转换为库调用返回。

[ExitProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitprocess) 的退出顺序是先终止其它线程，再发送 DLL_PROCESS_DETACH，最后结束调用线程；[TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess) 不执行 DLL 终止通知。两者保持各自行为，不补统一收尾。退出码由进程外的启动方取得。

| 事件 | 结果 |
|---|---|
| 真正结束承载进程 | `uc_emu_start` 及 Python 调用不返回；不执行其后的同进程清理代码 |
| 脚本调用的样本例程 ret | 进入脚本布置的返回地址，按原执行条件停止 |
| ExitThread 或 Windows 线程根入口返回 | Windows 结束该真实线程，公开调用不会以线程退出码返回 |
| uc_emu_stop | 沿 [runtime 分析停止](../execute.md#执行边界) 返回调用方，不伪造进程退出 |
| 终止其它进程 | 原样调用 Windows，保留返回值及错误值 |

`NtTerminateProcess(NULL)` 同样按原请求交 Windows，不转换为调用线程停放。

### 子进程

样本创建子进程的入口（CreateProcess 系列、ShellExecute(Ex)、WinExec、CRT system / _spawn / _exec 等）不注册 HOOK，交 Windows 原样执行；子进程真实运行、不受仿真，其句柄与生命周期归 Windows。调用参数与结果按 [trace](../api.md#返回时统一打印) 记录。

### 执行策略边界

SetProcessDEPPolicy、SetProcessMitigationPolicy 和 NtSetInformationProcess 的请求均原样转发。x86 后端按 [平台约束](../exception.md#平台约束) 设置实际永久 DEP/NX；x64 使用系统 DEP。参数、权限和不可逆策略的结果由 Windows 决定，后端不建立虚拟策略或重放请求。

### 进程的原生 x64 后端入口

PE32 的 AMD64 NT 入口和独立 PE32+ 后端均以真实 AMD64 原型处理 `NtQueryInformationProcess`，按本机输出槽实施本页既定反调试改写。普通入口与指令入口共用同一 handler 主体，指令参数适配归实际 ABI 调用点。`process_init` 按构建承载 ABI 修改该 ABI 的 PEB 调试初态。

承载入口和 PE32 AMD64 入口共用 `process_policy.h` 中的 `hook_ntdll_nt_query_information_process`。原函数先消费实际参数；失败直接返回原结果，调试对象的既定 `STATUS_PORT_NOT_SET` 结果仍进入本进程身份匹配。身份查询使用本 ABI 的 `NtCompareObjects` 与本进程伪句柄，三个信息类的输出、返回状态和日志由同一实现处理。

## 状态、所有权与期限

### 进程状态

```c
/* handler/process.h：loader 唯一写入并发布原存储；handler 进程期只读借用。 */
extern gaddr_t runtime_image_module;
extern const wchar_t * runtime_image_path;
```

process 不持有运行期可变状态。样本模块和原文件完整路径分别读取 runtime 的只读事实 `runtime_image_module` 与 `runtime_image_path`：前者是 gaddr_t 完整内部地址，后者是只读 普通内部指针，均不因承载 ABI 收窄。loader 是这两项事实的唯一写者，发布原有存储而不复制；handler 不调用 loader 查询函数。路径 HOOK 的 HMODULE 实参在真实 Windows 原型边界扩展为内部地址后参与身份判断；向原 Windows 函数转交参数时再使用其实际 ABI。runtime 沿原 Unicorn 生命周期处理停止与继续。

Win32 定义以 `API_EXPORT` 按实际 DLL 登记，NT 普通与 syscall 定义由[共享声明](#系统调用的本地-abi-入口)生成。普通定义的 `function` 由 api 随实际模块装卸维护。`process_init` 只写本 ABI 的 PEB 调试初态，不交付对象或长期状态。

## 失败边界

进程查询、反调试与路径 HOOK 只对既定对象范围（本进程、样本模块）改写：其它进程、其余信息类、参数错误，以及 module 不是样本模块的 GetModuleFileName 请求，均沿原 Windows 接口按各自返回值、错误值及截断规则处理，不增加自有参数预检或异常兜底。GetProcessAffinityMask 保留原 API 的返回结果，输出改写范围见[进程查询入口](#进程查询入口)。

进程退出、终止其它进程与创建子进程沿 Windows 原流程消费结果，见[本进程退出](#本进程退出)与[子进程](#子进程)；执行策略请求的结果由 Windows 决定，见[执行策略边界](#执行策略边界)。process 不持有自有资源，没有后端自有资源的失败出口。
