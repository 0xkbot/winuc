# 进程与反调试

> 所属：[handler 共同边界](../runtime.md)。

本页连续定义 runtime 内 handler 模块的 process 相关 API 策略、完整声明、状态归属与真实调用帧的执行边界；本主题不另立模块。


## 实际同原型 API 入口

```c
/* src/backend/runtime/handler/process.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 入口读取所属exports[i].binding指针取得原target；api登记时回写、卸载时清除该指针。
 * 同址别名登记同一实际handler，不注入b、不取&exports[i].binding，不猜改后PC或保存active槽。
 * 原调用、全部干预、结果日志和自有资源收尾由同一handler完成；Windows处理正常返回和展开。
 * 模块路径和样本身份来自runtime已发布事实；仅对既定对象范围改写查询。
 * 其它请求沿原Windows入口执行，输出长度、NUL、截断及错误值分别按该API处理。
 */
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
/* runtime_int.h；构建期静态服务槽位直接引用以下参数入口。
 * 当前 GUEST 真实门帧、无项目锁、非 VEH；只解码本次参数并调用同一同原型 handler。
 * 按 UC_ABI 关联实际 ABI 的链接版本，不增加导出地址发布或注册函数。 */
NTSTATUS NTAPI process_syscall_nt_query_information_process(SYSCALL_PARAMETERS) UC_ABI(process_syscall_nt_query_information_process);
```

```c
/* runtime_int.h；由本文件定义，api_exports_init提交静态登记，api回写或清除binding指针。 */
extern api_export_t process_exports[];
extern const uint64_t process_export_count; /* 数组sizeof推导的登记项数。 */
```

## 进程函数控制流交接图

主模块身份来自 loader；进程 handler 在自身 GUEST 调用帧内消费查询并返回。进程退出不转成公开执行调用的返回值。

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

process 通过同原型 HOOK 处理[主模块身份与路径](#初始化样本的主模块身份)、进程查询和反调试，Windows 管理实际线程、对象及资源。[子进程](#子进程)与[执行策略边界](#执行策略边界)不注册 HOOK。共享实现在 `process.c`，内部声明归 `runtime.h`；状态见[进程状态](#进程状态)，导出登记见 [api](api_exports.md#内置登记)。

## 初始化样本的主模块身份

[loader](../../L3-loader/image.md#状态) 在 EXE 构造成功发布时把承载 ABI 的 PEB.ImageBaseAddress 写为样本基址，改写字段地址及原值直接归初始化 Uc 的恢复责任字段；关闭该 Uc 时由 loader_image_detach(owner) 写回原值，不比较当前 PEB 值。没有改写另一 ABI 的 PEB，也不保存 process 侧镜像；DLL、raw 和无映像构造不替换主模块。下表定义主模块身份处理与路径 HOOK 的范围：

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


## 进程状态

process 不持有运行期可变状态。样本模块和原文件完整路径分别读取 runtime 的只读事实 `runtime_image_module` 与 `runtime_image_path`：前者是 gaddr_t 完整内部地址，后者是只读 64 位内部指针，均不因承载 ABI 收窄。loader 是这两项事实的唯一写者，发布原有存储而不复制；handler 不调用 loader 查询函数。路径 HOOK 的 HMODULE 实参在真实 Windows 原型边界扩展为内部地址后参与身份判断；向原 Windows 函数转交参数时再使用其实际 ABI。runtime 沿原 Unicorn 生命周期处理停止与继续。

## 进程查询入口

本模块在实际 handler 调用帧直接按 HANDLE 原型调用本 ABI 的私有 NtCompareObjects，以状态是否为零判断本进程身份，反调试结果见下一节。GetProcessAffinityMask 的进程掩码与系统掩码须共同满足 [Windows 的子集关系](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getprocessaffinitymask)，不能将彼此不一致的宿主结果和画像结果拼接为一次成功查询。画像输出与实际线程调度属于各自职责，后端不据此改变样本亲和性或补建调度。其它进程使用原 Windows 查询。后端画像及策略初始化阶段由 process_init 清零 PEB.BeingDebugged / NtGlobalFlag。


## Wine 亲和性兼容

项目固定的 Wine 12.0-rc2 使用 `wine-peb-affinity.patch`，恢复 Wine 11.0 的进程、线程亲和性掩码来源：这些接口将本进程 `PEB.NumberOfProcessors` 交给 `get_system_affinity_mask(ULONG num_cpus)`，生成指针宽度内的掩码。WinUc 初始化仍按硬件画像设置 PEB32/64 为 24；本进程的亲和性查询和合法位判断因而使用同一画像范围。

依据是 [Wine 11.0 的 virtual.c](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/unix/virtual.c) 与当前固定 Wine 12.0-rc2 的 `ntdll/unix/unix_private.h`、`process.c`、`thread.c`、`env.c` 源码观察。该算法同时服务进程和线程亲和性的查询、设置，不只作用于 `NtSetInformationProcess` 的一次调用。Wine 12 在创建 PEB 前通过 `virtual_get_system_info` 初始化共享页，该函数继续传入 Unix `cpu_count`，保持 Wine 原有的启动及基础系统信息行为；不从尚未创建的 PEB 取值。WinUc 的固定系统信息仍由硬件画像策略应答。

后端仍将原始 NT 请求交给 Wine；兼容补丁不裁剪请求、不在 WinUc 中生成成功结果，也不更改 Wine 的线程创建和调度流程。实际线程继续由 Linux 调度。该兼容只恢复旧版的可见掩码来源，不增加 Linux 在线 CPU，也不提供 24 个独立 vCPU；亲和性投递到 Linux 后的结果沿原平台实现处理。

## 反调试

IsDebuggerPresent直接返回FALSE。CheckRemoteDebuggerPresent对本进程写FALSE并成功返回；其他进程仍调用原Windows函数。NtQueryInformationProcess仅对本进程的ProcessDebugPort、ProcessDebugObjectHandle和ProcessDebugFlags执行已确认反调试改写，其余信息类、其他进程及参数错误沿原Windows接口返回，不增加自有参数预检或异常兜底。

ProcessDebugPort输出零，ProcessDebugFlags输出非调试值1；ProcessDebugObjectHandle输出NULL，返回STATUS_PORT_NOT_SET，ReturnLength为当前外部ABI的HANDLE宽度。真实输出按本次外部ABI宽度写入；内部地址和数据始终使用统一64位表示。样本查询不触发线程暂停或进程调度。

```c
/* loader策略初始化线程，在guest执行前普通调用；无项目锁、非VEH。
 * 清除本ABI的PEB.BeingDebugged/NtGlobalFlag约定调试位，无对象交付或堆分配。 */
void process_init(void) UC_ABI(process_init);
```

## 本进程退出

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

## 子进程

样本创建子进程的入口（CreateProcess 系列、ShellExecute(Ex)、WinExec、CRT system / _spawn / _exec 等）不注册 HOOK，交 Windows 原样执行；子进程真实运行、不受仿真，其句柄与生命周期归 Windows。调用参数与结果按 [trace](../api.md#调用时记录) 记录。

## 执行策略边界

SetProcessDEPPolicy、SetProcessMitigationPolicy 和 NtSetInformationProcess 的请求均原样转发。x86 后端按 [平台约束](../exception.md#平台约束) 设置实际永久 DEP/NX；x64 使用系统 DEP。参数、权限和不可逆策略的结果由 Windows 决定，后端不建立虚拟策略或重放请求。

## 进程的 WoW64 原生入口

AMD64 NtQueryInformationProcess 使用真实 AMD64 原型和输出槽，其实际地址关联共源编译的 x64 handler，不改写原 x86 绑定。process_init 对 PEB32 / PEB64 的内部字段访问使用完整 64 位指针，并按实际外部结构布局读取或写入，不为访问 PEB64 将初始化函数包装成一次跨位数调用。查询入口与系统门入口使用本页唯一完整 hook 主体，系统门仅适配参数。

## 进程身份与查询的内部声明


```c
static bool sample_module(gaddr_t module); /* 消费runtime唯一模块事实与实际PEB；不增加模块引用。 */
static DWORD put_name(void * __ptr64 out, uint64_t unit, const void * __ptr64 text,
    uint64_t len, DWORD size, bool ex); /* 共享A/W输出与普通/Ex截断规则，返回写出字符数。 */
static DWORD put_name_w(LPWSTR name, DWORD size, bool ex); /* 借用runtime_image_path。 */
static DWORD put_name_a(LPSTR name, DWORD size, bool ex); /* 本帧ACP转换，临时文本本帧释放。 */
```

## 局部常量的匿名枚举

```c
enum { PROCESS_INFO_DEBUG_PORT = 7, PROCESS_INFO_DEBUG_OBJECT_HANDLE = 0x1E, PROCESS_INFO_DEBUG_FLAGS = 0x1F };
```
