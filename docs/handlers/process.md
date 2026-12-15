# process

process 的 NT 策略由本模块源码分别编译为承载 ABI 与 PE32 内 AMD64 ABI；策略判定、输出生成和日志使用同一函数体。系统参数及 Windows 输出布局由本次编译 ABI 确定，声明用 UC_ABI 标记内部链接名，不在每个函数检查 CS。原生直接入口只将所属静态 api_binding_t 交给同源策略，不保存 target_address 引用表或另设 native_policy 枚举。

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void process_register_native(void);
```

本文定义[初始化样本的主模块身份](#初始化样本的主模块身份)、反调试与进程退出边界。共享实现在 `process.c`，内部声明归 `process.h`，登记见 [api 内置登记](../api.md#内置登记)。[子进程](#子进程)与[执行策略边界](#执行策略边界)不注册 HOOK。

## 职责

process 通过同原型 HOOK 处理主模块路径、进程查询与反调试；Windows 管理实际线程、对象及资源。状态所有者见[设计入口](../README.md#状态与所有权)。

## 子进程

样本创建子进程的入口（CreateProcess 系列、ShellExecute(Ex)、WinExec、CRT system / _spawn / _exec 等）不注册 HOOK，交 Windows 原样执行；子进程真实运行、不受仿真，其句柄与生命周期归 Windows。调用参数与结果按 [trace](../trace.md#调用时记录) 记录。

## 执行策略边界

SetProcessDEPPolicy、SetProcessMitigationPolicy 和 NtSetInformationProcess 的请求均原样转发。x86 后端按 [平台约束](../exception.md#平台约束) 设置实际永久 DEP/NX；x64 使用系统 DEP。参数、权限和不可逆策略的结果由 Windows 决定，后端不建立虚拟策略或重放请求。

## 本进程退出

一份样本使用一个承载进程。`exit`、`_exit`、`_Exit`、`quick_exit`、`ExitProcess`、`RtlExitUserProcess`、`TerminateProcess` 和 `NtTerminateProcess` 不注册退出专用 HOOK，沿普通原生调用或 syscall 门交 Windows。调用参数日志保留；CRT 自己调度退出回调、析构和缓冲处理，样本回调取指经 NX，执行后返回原 CRT/Windows 帧。后端不登记替代回调表、不另调 `_cexit`，不把真实进程退出转换为库调用返回。

[ExitProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitprocess) 的退出顺序是先终止其它线程，再发送 DLL_PROCESS_DETACH，最后结束调用线程；[TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess) 不执行 DLL 终止通知。两者保持各自行为，不补统一收尾。退出码由进程外的启动方取得。

| 事件 | 结果 |
|---|---|
| 真正结束承载进程 | `uc_emu_start` 及 Python 调用不返回；不执行其后的同进程清理代码 |
| 脚本调用的样本例程 ret | 进入脚本布置的返回地址，按原执行条件停止 |
| ExitThread 或 Windows 线程根入口返回 | Windows 结束该真实线程，公开调用不会以线程退出码返回 |
| uc_emu_stop | 沿 [runtime 分析停止](../runtime.md#执行边界) 返回调用方，不伪造进程退出 |
| 终止其它进程 | 原样调用 Windows，保留返回值及错误值 |

`NtTerminateProcess(NULL)` 同样按原请求交 Windows，不转换为调用线程停放。

## 初始化样本的主模块身份

[loader](../loader.md#职责) 在 EXE 初始化时把 PEB.ImageBaseAddress 写为样本基址，关闭初始化实例时恢复；DLL 初始化不替换主模块。下表定义系统派生的主模块身份与需要 HOOK 的路径入口；系统行为依据 Windows 11 26300 x64 / WoW64 的对应模块：

| 入口 | 系统行为 | 处理 |
|---|---|---|
| `GetModuleHandleW(NULL)`、`GetModuleHandleExW(…, NULL, …)` | 样本基址 | 由 Windows 派生，不注册 HOOK |
| `FindResourceW(NULL, …)`、`FindResourceExW(NULL, …)`、`LoadResource(NULL, …)` | 样本资源 | 同上 |
| `LoadStringA/W(NULL, …)` | 样本字符串 | 同上 |
| `K32GetModuleBaseNameW(GetCurrentProcess(), NULL, …)` | 样本文件名 | 同上 |
| `LoadIconW(NULL, …)` | 按 [LoadIconW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-loadiconw)，`hInstance` 为 NULL 时只加载系统预定义图标，不读当前 EXE | 不注册 HOOK |
| `GetModuleFileNameA/W(NULL, …)` | 仍为宿主 EXE 路径 | HOOK：NULL 视同当前 PEB.ImageBaseAddress 所指模块；该模块为样本模块时，按下文样本模块路径处理 |
| `GetModuleFileNameA/W(样本模块, …)` | 为 LDR 登记的路径；[指定基址](../loader.md#指定基址)请求使用副本装载时是副本的路径 | HOOK：返回 `loader_path()` 的原路径，不受样本是否正在执行影响 |
| `K32GetModuleFileNameExA/W(本进程, NULL, …)`（kernelbase 的 `GetModuleFileNameExA/W` 与 `K32GetModuleFileNameExA/W` 同一导出 RVA；psapi 的 `GetModuleFileNameExA/W` 为 psapi 自有直接导出） | 仍为宿主 EXE 路径 | HOOK：进程参数为本进程（`common_same_object`）且模块按上两行的规则为样本模块时同上 |

直接导出登记见 [api](../api.md#内置登记)。

对于样本模块路径，HOOK 按原 API 的输出规则写出 `loader_path()` 的原路径；A 版本先以 `CP_ACP` 整体转换，再按字节截断。两组入口的输出契约依据 Windows 11 26300 x64 / WoW64 的系统行为：

| 情形（`len` 为不含 NUL 的路径长度） | `GetModuleFileNameA/W` | `K32GetModuleFileNameExA/W` |
|---|---|---|
| `size > len` | 写入路径与 NUL，返回 `len`，LastError 置 0 | 写入路径与 NUL，返回 `len`，LastError 不变 |
| `0 < size <= len` | 截断为 `size - 1` 个字符加 NUL，返回 `size`，LastError 为 `ERROR_INSUFFICIENT_BUFFER` | 截断为 `size - 1` 个字符加 NUL，返回 `size - 1`，LastError 不变 |
| `size == 0` | 不写，返回 0，LastError 为 `ERROR_INSUFFICIENT_BUFFER` | 同左 |

前者与 [GetModuleFileNameW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulefilenamew) 的截断说明一致；[GetModuleFileNameExW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulefilenameexw) 只写“truncated”，本项目按上表的系统行为返回。其余参数情形，以及 module 为 NULL 但当前 PEB.ImageBaseAddress 不指向样本模块的情形，均按原形参调用原目标。

```c
/* 调用方为 api.c 的薄包装：本承载线程、样本环境与原调用帧，Unicorn 已停，无项目锁，非 VEH。 */
DWORD process_get_module_file_name_w(const api_binding_t *b, HMODULE module, LPWSTR name, DWORD size);
DWORD process_get_module_file_name_a(const api_binding_t *b, HMODULE module, LPSTR name, DWORD size);
DWORD process_get_module_file_name_ex_w(const api_binding_t *b, HANDLE process, HMODULE module,
                                        LPWSTR name, DWORD size);
DWORD process_get_module_file_name_ex_a(const api_binding_t *b, HANDLE process, HMODULE module,
                                        LPSTR name, DWORD size);
```

## 模块状态

process 不持有运行期可变状态。样本模块和路径分别借用 [loader](../loader.md#状态) 的 `loader_module()` 与 `loader_path()`；runtime 沿原 Unicorn 生命周期处理停止与继续。

## 进程查询入口

本模块使用 `common_same_object` 判断本进程身份，反调试结果见下表。GetProcessAffinityMask 的 system_mask 使用硬件画像，process_mask 与调用返回值取 Windows 结果。后端初始化第 7 步由 process_init 清零 PEB.BeingDebugged / NtGlobalFlag。

```c
void process_init(void);
BOOL process_is_debugger_present(const api_binding_t *b);
BOOL process_check_remote_debugger_present(const api_binding_t *b, HANDLE process, PBOOL present);
NTSTATUS process_nt_query_information_process(const api_binding_t *b, HANDLE process, PROCESSINFOCLASS info_class,
                                               PVOID info, ULONG length, PULONG returned);
BOOL process_get_process_affinity_mask(const api_binding_t *b, HANDLE process, PDWORD_PTR process_mask,
                                        PDWORD_PTR system_mask);
```

## 反调试

| 入口 | 固定结果 |
|---|---|
| IsDebuggerPresent | FALSE |
| 当前进程 CheckRemoteDebuggerPresent | 输出 FALSE，返回 TRUE |
| 当前进程 ProcessDebugPort / ProcessDebugFlags | 输出 ULONG_PTR 0 / ULONG 1，返回成功 |
| 当前进程 ProcessDebugObjectHandle | 输出 NULL，返回 STATUS_PORT_NOT_SET；ReturnLength 为当前位数 HANDLE 宽度 |
| SystemKernelDebuggerInformation | enabled=FALSE、not_present=TRUE，返回成功 |
| PEB BeingDebugged / NtGlobalFlag | process_init 在 guest 执行前清零；不切换 PEB |
| 非当前进程及表外信息类 | 原查询结果 |

当前进程按真实 Windows 对象身份定位。没有打开再关闭调试对象的步骤；两种位数均直接写上述固定结果。结构长度协商属于输出协议，不增加参数或句柄预检。


## WoW64 原生入口

WoW64 native64 NtQueryInformationProcess 使用完整 64 位句柄判断当前进程，按 AMD64 指针宽度生成 DebugPort/DebugObjectHandle 输出。PEB32 与真实 PEB64 的反调试字段均由初始化清除。
