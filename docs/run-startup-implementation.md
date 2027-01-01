# 目标接管与脚本执行

## 任务目标

在现有 `load` 之外，支持从进程内接管新启动或已经运行的合作目标。`launch` 启动合作目标后在约定调用点接管，`attach` 在已运行的合作目标内接管。三种方式共用原 Unicorn hook 的触发时机和回调接口。 [接管对象和启动方式](#接管对象和启动方式)

目标进程内的 Python 宿主支持一次性脚本与独立交互线程。三种方式复用同一份进程级 hook 登记。 [脚本入口与独立交互线程](#脚本入口与独立交互线程) · [进程级用户 hook](modules/L0-patches/unicorn/hook.md)

## 接管对象和启动方式

初始化确定本次接管的目标模块和启动对象，并默认将主样本纳入监控。附加 DLL 由调用方通过独立的 `monitor_modules_add()` 选择。启动对象及其实际入口由初始化输入和下表的装载场景确定。映像的受管范围在目标进程内发布，实际执行该范围的各线程使用各自的唯一 Uc。 [附加 DLL 名单接口](modules/L0-patches/unicorn/module-monitoring.md#批量名单接口)

| 场景 | 目标进程从哪里来 | 随后的入口 |
|---|---|---|
| `load` | 现有 Python 宿主通过 `Uc(path=...)` 装载样本。 | Python 调用方设置 hooks 或停点，再通过 `run()` 或 `emu_start()` 执行。 |
| `launch` | 发起方主动启动合作目标，Windows 正常创建并初始化进程。 | 进入目标进程内的公共 `attach` 流程。 |
| `attach` | 合作目标进程已运行，发起方从该进程开始接管。 | 进入目标进程内的公共 `attach` 流程。 |

`load` 使用现有 `python-host.exe`。`launch` 和 `attach` 由合作目标提供进程内 Python 宿主和 HOST 调用点，解释器、绑定与后端位数配套。首期使用固定 Wine x64 的合作目标。外部启动环境负责进程创建、工作目录与控制台输入输出。 [现有 Python 宿主](guide.md#winuc-python-宿主)

## `launch` 和 `attach` 的公共接管流程

1. **目标进程内发起接管。** 合作目标在启动对象所属线程的 HOST 调用点通过 `uc_win_attach()` 交付目标模块及宿主入口。该调用在 loader 锁外复用已有进程初始化，随后发布选中的已映射主样本。调用方用独立的名单接口发布附加 DLL。 [初始化顺序](modules/L3-loader/init.md#初始化顺序) · [附加 DLL 名单接口](modules/L0-patches/unicorn/module-monitoring.md#批量名单接口)
2. **从启动对象的实际续行接入。** 已在仿真的线程从后续取指消费新发布的范围。原生线程执行到受管地址时，沿现有 NX 交接导入 Windows 实际交付的 PC、栈和寄存器，建立或复用该线程唯一的 Uc。监控从映像实际发布起生效，发布前已完成的入口、TLS callback 和 `DllMain` 保留其执行结果。发布后的系统回调继续沿 Windows 交付的真实调用帧执行。 [Windows DLL 初始化](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain) · [首次线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收)
3. **在启动对象所属线程的 HOST 交付 Uc。** 原生线程首次接入时，`runtime_thread_entry()` 导入现场后调用宿主入口。调用方已有 Uc 时，在本轮执行返回后的 HOST 调用 `uc_win_attach()`，由该调用直接交付本线程既有的 Uc。宿主用它执行入口脚本，或向独立交互线程交付用于登记的 Uc 引用后返回。其它命中受管范围的线程沿各自既有接入流程执行。 [线程上下文切换](modules/L2-runtime/context.md#线程上下文切换) · [当前内部 Uc 入口](../src/backend/runtime/thread.c#L249)

## 脚本入口与独立交互线程

**一次性脚本。** 宿主调用 `entry(uc)` 一次。脚本可预先登记 hook，并在同一 HOST 线程上从 Uc 的当前 PC 执行、停止、修改现场和继续。一次性脚本的读取和执行错误由本次宿主入口处理。 [Python 执行控制](python.md#emu_start-与-emu_stop)

**独立交互线程。** Python 宿主在目标进程内用独立的 HOST 线程运行交互命令。交互线程等待输入或处理命令期间，以及退出以后，目标线程都沿原路径运行。命令错误交回提示符，已经执行的现场修改按实际结果保留。

交互线程借用宿主交付的受管 Uc，通过 `hook_add()` 和 `hook_del()` 增删 hook。宿主保证该 Uc 的寿命覆盖登记调用。需要随命令结束的登记由该命令撤销。交互线程可读取回调提交的记录。附加 DLL 可通过 `monitor_modules_add()` 批量新增，或经 `monitor_modules_remove()` 批量取消。 [进程级用户 hook](modules/L0-patches/unicorn/hook.md#进程级用户-hook) · [附加 DLL 监控](modules/L0-patches/unicorn/module-monitoring.md)

```mermaid
flowchart TD
    READY["宿主初始化"] --> TARGET["目标线程使用各自的 Uc 执行"]
    READY --> CONSOLE["独立 HOST 交互线程等待命令"]
    CONSOLE -->|增删 hook| REG["进程级用户 hook 接口"]
    REG -->|发布登记变更| TARGET
    TARGET -->|命中| CALLBACK["Unicorn 按原语义派发回调"]
    CALLBACK -->|回调返回| TARGET
    CALLBACK -->|交付记录| CONSOLE
```

## 接口、结构和资源归属草案

### C 入口与完成边界

`load` 通过 `UC_CTL_WIN_INIT` 将 `path`、`base` 和 `info` 直接传给 `loader_init`。`uc_win_attach()` 接管已映射目标，复用同一个 `loader_once`、原生 ABI 以及既有 `uc_win_info`。 [现有 C 控制接口](modules/L0-patches/unicorn/binding.md#c-控制接口)

```c
/* 目标线程 HOST、VEH 和 loader 锁外、无项目锁。uc 借用本线程唯一实例。
 * info 借用至回调返回，内容为当前目标映像的实际基址、PE 入口 VA 和 TLS 数组 VA。 */
typedef void (*uc_win_host_entry_t)(uc_engine *uc, const uc_win_info *info, void *user_data);

/* 由启动对象所属线程在目标进程内调用，位于 loader 锁和 VEH 外，无项目锁。
 * image_path 为完整 Win32 路径，NULL 选择当前 EXE。
 * host_entry 为宿主入口，函数和 user_data 由宿主保留至实际调用结束。
 * UC_ERR_OK 表示映像发布成功。 */
UNICORN_EXPORT uc_err uc_win_attach(const wchar_t *image_path,
    uc_win_host_entry_t host_entry, void *user_data);
```

- 调用线程就是分析入口要接管的真实线程。对于尚未配对的线程，合作目标安排返回后的下一次受管取指进入选定启动对象，由 Windows 交付其实际 PC。对于已有 Uc 的线程，调用方在本轮仿真返回后从 HOST 发起接管。成功发布后，`uc_win_attach()` 在该调用中交付既有 Uc。普通工作线程的 NX 接入只消费本线程自己的 Uc。首期宿主选用与进程同寿命的目标主线程作为脚本调用线程。
- 路径借用至 `uc_win_attach()` 返回。loader 用 `GetModuleHandleW` 定位当前映射，用 `GetModuleFileNameW` 取实际路径。查找或取得路径失败时在发现处记录系统错误，在发布受管范围和待调用入口前返回 `UC_ERR_MAP`。宿主维持主样本进程期映射。进程级初始化与发布中实际遇到的内部失败沿既有诊断终止边界。
- 未配对且指定 `host_entry` 时，`UC_ERR_OK` 返回后仍须等待启动对象的实际受管取指。若目标先退出，本次宿主入口随进程结束。首次 NX 路径在宿主入口返回后从同一 Uc 的当前 PC 进入原受管执行路径。已有 Uc 时，宿主入口正常返回后回到 `uc_win_attach()` 的调用方。

### 内部接口与布局

| 所属对象 | 拟交付的声明和职责 |
|---|---|
| `loader/init.c` | 实现导出的 `uc_win_attach()`，与 `loader_init()` 共享现有初始化。已选样本身份交现有 `runtime_image_module` 和 `runtime_image_path`，带静态 TLS 的主 EXE 使用实际 `AddressOfIndex` 初始化 `runtime_main_tls_index_address`。 |
| `runtime/memory/memory_commit.h` | 调整 `memory_commit_mapping(base, size)` 的发布顺序。按实际页保护逐段先发布 region，再撤真实 X，最后发布缓存失效，使在运行的线程第一次触发 NX 时能被 VEH 认领。 |
| 承载 ABI 的 PE 读取 | 将既有装载和首次接入共同使用的 PE 信息提取为 `WORD common_pe_win_info(uintptr_t module, uc_win_info *info);`。参数为已映射模块的实际基址和调用方输出，返回 PE `FileHeader.Characteristics`。由现有 `image_pe_attach()` 和首次交付 Uc 的 HOST 帧复用。当前模块身份使用已有样本基址字段，已发布的主 EXE TLS 索引沿既有 `runtime_main_tls_index_address` 消费。 |

主样本按其接管路径发布。附加 DLL 走共用的模块登记与受管发布流程。 [附加 DLL 的名单与映像发布](modules/L0-patches/unicorn/module-monitoring.md#驻留映像发布)

宿主入口交付在现有 `runtime_host_tls_t` 中使用两个字段。启动对象的真实线程身份由这块 TLS 自身确定，已取得的 Uc 仍由 `record.uc` 持有。`uc_win_info` 在宿主调用帧临时填写，Python 侧沿用现有 `_UcWinInfo` 布局。

```c
/* runtime_host_tls_t 的新增字段，使用承载 ABI 的原生指针。 */
uc_win_host_entry_t host_entry; /* 仅由所属线程 HOST 写入和消费。 */
void *host_user_data;          /* 宿主所有，后端借用至该次入口调用结束。 */
```

原生线程路径在映像发布前将这两个值写进当前线程的静态 TLS。`runtime_thread_entry()` 沿既有 NX 路径导入现场后取出并清空两字段，再在普通 HOST 帧调用宿主。已有 Uc 路径直接使用当前调用帧中的参数。两条路径都以当时的模块信息填充既有 `win_image_base`、`win_entry` 和 `win_image_kind`，与实际续行 PC 分开使用。进程或线程先退出时，两个借用字段随系统 TLS 结束。

### Python 宿主与借用

宿主通过原生 `host_entry` 调用进程内 Python。在同线程 HOST，绑定通过私有工厂 `Uc._from_win_handle(uch, info)` 把首次接入交付的原生句柄绑定到既有 `Uc` 类型，位数由宿主和后端配套确定。该工厂复用 `Uc` 的架构子类、回调容器和 `win_info` 转换。已有 Python `Uc` 时继续传原对象，并按本次 `info` 更新其 `win_info`。在宿主调用帧内将 C `info` 转为 Python 数值和 TLS 回调地址元组。已有 finalizer 字段表达 Python 的所有权，借用工厂把该字段设为 `None`。借用对象的显式 `close()` 抛出 `UcError(UC_ERR_HANDLE)`，原生 Uc 由实际线程的清理链关闭。

宿主持有借用对象，首期与目标主线程和解释器同寿命。宿主持有对应映射的 MMIO 回调引用至解除映射或 Uc 结束。Python 绑定按进程级 hook 句柄持有用户回调引用至撤销完成。 [Python 回调引用](modules/L0-patches/unicorn/hook.md#python-回调引用)

脚本处理自己发起的 `emu_start` 的正常停止和错误，并在本轮调用结束前移除需要由本轮执行承接停止的 hook。宿主入口返回后，仍有效的回调可继续观察与干预。首次 NX 路径上由 `runtime_thread_entry()` 驱动的后续内部仿真若返回，仍走既有致命边界。 [停止与继续](modules/L2-runtime/execute.md#停止与继续) · [首次线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收)

```mermaid
flowchart LR
    HOST["目标 HOST 持有入口及解释器"] -->|借用至实际调用结束| TLS["启动线程静态 TLS 两字段"]
    TLS -->|首次 NX 后取出并清空| CALL["同线程 HOST 调用入口"]
    HOST -->|已有 Uc 时直接调用| CALL
    UC["线程唯一 Uc 槽"] -->|借用| CALL
    CALL -->|本次调用帧交付| PY["运行入口脚本或向交互线程交付登记引用"]
    PY -->|正常返回| RESUME["归还当前 HOST 调用帧"]
```

### 退出边界

首期要求 WinUc 收到线程退出通知时，所选 DLL 的受管退出回调已经结束，且主 EXE 在该阶段无受管回调。后端沿既有 `runtime_thread_detach()` 回收线程资源。 [系统退出顺序](windows/thread.md#模块索引与数据块的期限) · [线程登记与回收](modules/L2-runtime/thread.md#线程登记与回收)

目标进程退出时，脚本、Uc 和独立交互线程随进程结束。事后分析使用已经写出的日志和保留的脚本输出。 [日志记录与保存](guide.md#日志记录与保存)

## 行为回归

在 `load`、`launch` 和 `attach` 下复用同一个分析回调，观察已登记的 hook 在受管代码中的实际命中。`load` 通过 `Uc(path=...)` 装载后执行。`launch` 由发起方启动合作目标，在目标约定的进程内调用点接管。`attach` 由外部先启动同一合作目标，使选定 DLL 完成初始化并留在目标进程内，再从同一调用点接管。两条进程内接管路径均观察启动对象下一次进入受管代码时的实际 PC，并覆盖发布后发生的系统回调。已执行的初始化结果仍由目标续行消费。

两种启动来源均覆盖一次性脚本和独立交互线程。入口脚本设置停点、执行、修改现场和继续。交互线程等待输入时目标仍执行，由交互命令增删 hook，并读取回调提交的命中记录。另覆盖关闭交互线程后目标继续执行，以及进程在交互线程等待输入期间被实际终止。

以宿主入口输出的线程身份和它收到的 Uc 为依据，覆盖正在执行相同 DLL 的其它线程各自接入，宿主入口由启动线程调用一次。已有 Uc 场景由调用方先完成本轮仿真，再调用接管入口，脚本须收到同一实例和已有 hooks。查找不到主样本时，原调用方消费 `UC_ERR_MAP`，日志记录实际模块查找失败。

原生 Windows 和 WoW64 的回归分别沿各自的启动、分派与退出流程开展。 [平台范围](architecture.md#平台范围)
