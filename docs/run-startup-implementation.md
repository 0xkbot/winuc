# 目标接管与脚本执行

## 任务目标

本次扩充多线程分析和接管方式。三种接管方式共用原 Unicorn hook 的触发时机和回调接口。

- **多线程分析。** 将原有针对单个 Uc 的分析流程扩展到同一目标进程的多个受管线程。脚本通过原 `hook_add()` 登记一次，WinUc 将登记应用到已有和后来接入的各线程 Uc。任一受管线程到达指定指令或发生匹配的访存时，原 Unicorn hook 在该时机触发。分析流程在命中线程的回调内，使用该线程的原 Uc 读取或修改现场，回调返回后由该线程继续执行。 [现有线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收) · [进程级用户 hook](#进程级用户-hook)
- **接管方式。** 在现有 `load` 之外，支持从进程内接管新启动或已经运行的合作目标。三种方式分别是 `load` 装载样本、`launch` 启动合作目标后在约定调用点接管、`attach` 在已运行的合作目标内接管。各受管线程沿既有流程接入，应用同一份进程级 hook 登记。 [接管对象和启动方式](#接管对象和启动方式)

脚本可以预先登记 hook，独立交互线程也可以在目标运行期间用原 `hook_add()`、`hook_del()` 修改登记。接管和宿主入口提供初始执行条件与登记引用。目标执行时的分析由实际 hook 命中触发。 [脚本入口与独立交互线程](#脚本入口与独立交互线程)

分析脚本在目标承载进程内运行。真实进程终止时，进程内的 Python、Uc 和后端线程一并结束，事后以已经写出的日志分析。 [Python 执行与关闭](python.md#错误与实例关闭)

## 接管对象和启动方式

Uc 初始化确定本次接管的目标模块和启动对象。目标模块是本次选择的样本映像，附加 DLL 范围由 `monitor_modules` 指定。启动对象及其实际入口由初始化输入和下表的装载场景确定。映像的受管范围在目标进程内发布，实际执行该范围的各线程使用各自的唯一 Uc。一次性脚本可以预先登记 hook，运行中的交互命令可以修改同一份进程级登记。

| 场景 | 目标进程从哪里来 | 随后的入口 |
|---|---|---|
| `load` | 现有 Python 宿主通过 `Uc(path=...)` 装载样本。 | Python 调用方设置 hooks 或停点，再通过 `run()` 或 `emu_start()` 执行。 |
| `launch` | 发起方主动启动合作目标，Windows 正常创建并初始化进程。 | 进入目标进程内的公共 `attach` 流程。 |
| `attach` | 合作目标进程已运行，发起方从该进程开始接管。 | 进入目标进程内的公共 `attach` 流程。 |

`load` 使用现有 `python-host.exe`。`launch` 和 `attach` 均由合作目标提供进程内 Python 宿主及实际 HOST 调用点，解释器、绑定和后端位数配套。首期使用固定 Wine x64 的合作目标。进程创建、工作目录及控制台输入输出由外部启动环境提供，`CreateProcessA` 或 `CreateProcessW` 由实际启动器选用。 [现有 Python 宿主](guide.md#winuc-python-宿主) · [嵌入 Python](https://docs.python.org/3/extending/embedding.html) · [CreateProcessA](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessa) · [CreateProcessW](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessw)

## `launch` 和 `attach` 的公共接管流程

1. **目标进程内发起接管。** 合作目标在启动对象所属线程的实际 HOST 调用点交付目标模块、附加监控名单及宿主入口。两种启动来源均在 loader 锁外调用 `uc_win_attach()`。它复用已有进程初始化，随后发布选中的已映射目标及 DLL。现有 `api_init()` 在释放 loader 锁后取得 WMI 和 DXGI 方法。 [当前 API 初始化](../src/backend/runtime/api/api.c#L792)
2. **从启动对象的实际续行接入。** 已在仿真的线程从后续取指消费新发布的范围。原生线程执行到受管地址时，沿现有 NX 交接导入 Windows 实际交付的 PC、栈和寄存器，建立或复用该线程唯一的 Uc。监控从映像实际发布起生效，发布前已完成的入口、TLS callback 和 `DllMain` 保留其执行结果。发布后的系统回调继续沿 Windows 交付的真实调用帧执行。 [Windows DLL 初始化](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain) · [首次线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收)
3. **在启动对象所属线程的 HOST 交付 Uc。** 原生线程首次接入时，`runtime_thread_entry()` 导入现场后调用宿主入口。调用方已有 Uc 时，在本轮执行返回后的 HOST 调用 `uc_win_attach()`，由该调用直接交付本线程既有的 Uc。宿主用它执行入口脚本，或向独立交互线程交付用于登记的 Uc 引用后返回。其它命中受管范围的线程沿各自既有接入流程执行。 [线程上下文切换](modules/L2-runtime/context.md#线程上下文切换) · [当前内部 Uc 入口](../src/backend/runtime/thread.c#L249)

## 脚本入口与独立交互线程

**一次性脚本。** 调用分析宿主时提供一个入口脚本。宿主在目标进程内执行该脚本一次。脚本可设置 hooks 或执行限制、启动目标、在某轮执行返回后检查或修改现场，再继续同一 Uc。入口脚本返回后将控制权交给原 HOST 调用方。`load` 的 Python 入口按解释器自己的生命周期收尾，`launch` 和 `attach` 的目标宿主按其实际调用流程续行。整个过程可由入口脚本编排完成。

**独立交互线程。** Python 宿主在目标进程内使用一个独立的 HOST 线程运行类控制台。交互线程等待命令、增删 hook、追加监控模块并查看回调产出的记录。目标在交互线程等待输入、处理命令或退出后仍沿各自线程的执行路径运行。需要随命令结束的 hook 登记由命令通过 `hook_del()` 撤销。 [运行期追加监控模块](#运行期追加监控模块)

交互线程借用宿主交付的一个仍存活的受管 Uc，调用原 `hook_add()` 和 `hook_del()` 发布进程级 hook 变更。宿主保证该 Uc 的寿命覆盖这些调用。各目标线程在自己的 HOST 边界操作各自的 hook 列表和翻译缓存。模块监控通过进程级 `monitor_module_add()` 配置。命中时，函数或数据流分析在命中线程的回调内直接使用该线程的原 Uc。 [进程级用户 hook](#进程级用户-hook) · [运行期追加监控模块](#运行期追加监控模块)

```mermaid
flowchart TD
    READY["宿主初始化"] --> TARGET["目标线程使用各自的 Uc 执行"]
    READY --> CONSOLE["独立 HOST 交互线程等待命令"]
    CONSOLE -->|增删 hook| REG["WinUc 发布进程级登记变更"]
    REG -->|各自的 HOST 边界应用| TARGET
    TARGET -->|命中| CALLBACK["同线程回调用原 Uc 分析与干预"]
    CALLBACK -->|回调返回| TARGET
    CALLBACK -->|交付记录| CONSOLE
```

## 目标线程的暂停与继续

- 驱动 Uc 本轮执行的脚本可用 `until` 指定 VA，或在 CODE hook 中通过 `emu_stop` 请求停止。hook 和本轮 Unicorn 调用结束后，执行返回发起本轮的 HOST 调用方。GUEST 的 PC、寄存器、栈、TLS 与在途 Windows 调用仍归原线程。
- 原生 Windows 调用期间，停止请求须等该线程实际交回后端。其它线程继续沿 Windows 调度。同一进程内共享内存可能继续变化。首期需要稳定的全局现场时，由合作目标选择尚未启动工作线程或已按自身契约同步的位置。
- 现有公开 `load` 已有可接收执行返回的 Python 帧。`launch` 和 `attach` 的内部 Uc 目前在 `runtime_thread_entry()` 返回时走致命边界。交互模式下，具体分析和干预在命中回调内完成，回调返回后本轮执行继续。 [原 UC 停止与继续](modules/L2-runtime/execute.md#停止与继续) · [当前内部 Uc 入口](../src/backend/runtime/thread.c#L249)

`load` 的脚本通过公开接口持有 Uc。`launch` 和 `attach` 的宿主借用启动线程的 Uc，关闭由原所有者负责。Python 用户 hook 的引用沿进程级登记的期限管理，MMIO 回调引用随对应映射解除或 Uc 结束而释放。一次性脚本的读取和执行错误由当次 Python 宿主入口消费，交互命令错误交回交互线程的提示符，已执行的现场修改按实际结果保留。 [进程级用户 hook](#进程级用户-hook) · [实例状态](modules/L2-runtime/execute.md#实例状态)

继续由同一 HOST 线程从当前 PC 执行 `emu_start`，使用下一轮指定的停止条件。原启动入口、TLS 和 `DllMain` 沿实际 Windows 帧续行。脚本在 hook 内处理当前事件，本轮执行返回后才可启动下一轮。 [Python 执行控制](python.md#emu_start-与-emu_stop)

首次 NX 的宿主入口返回后，从同一 Uc 的当前 PC 进入原受管执行路径。已有 Uc 的宿主入口返回后，回到 `uc_win_attach()` 的实际 HOST 调用帧。

## 接口、结构和资源归属草案

### C 入口与完成边界

`load` 通过 `UC_CTL_WIN_INIT` 将原生参数直接传给 `loader_init`。`uc_win_attach()` 接管已映射目标，复用同一个 `loader_once`、原生 ABI 以及既有 `uc_win_info`。 [现有 C 控制接口](modules/L3-loader/init.md#c-控制接口)

```c
/* 目标线程 HOST、VEH 和 loader 锁外、无项目锁。uc 借用本线程唯一实例。
 * info 借用至回调返回，内容为当前目标映像的实际基址、PE 入口 VA 和 TLS 数组 VA。 */
typedef void (*uc_win_host_entry_t)(uc_engine *uc, const uc_win_info *info, void *user_data);

/* 由启动对象所属线程在目标进程内调用，位于 loader 锁和 VEH 外，无项目锁。
 * image_path 为完整 Win32 路径，NULL 选择当前 EXE。模块名单由 API 在调用中复制。
 * host_entry 为宿主入口，函数和 user_data 由宿主保留至实际调用结束。
 * UC_ERR_OK 表示映像发布成功。 */
UNICORN_EXPORT uc_err uc_win_attach(const wchar_t *image_path,
    const wchar_t *const *modules, size_t module_count,
    uc_win_host_entry_t host_entry, void *user_data);
```

- 调用线程就是分析入口要接管的真实线程。对于尚未配对的线程，合作目标安排返回后的下一次受管取指进入选定启动对象，由 Windows 交付其实际 PC。对于已有 Uc 的线程，调用方在本轮仿真返回后从 HOST 发起接管。成功发布后，`uc_win_attach()` 在该调用中交付既有 Uc。普通工作线程的 NX 接入只消费本线程自己的 Uc。首期宿主选用与进程同寿命的目标主线程作为脚本调用线程。
- 路径和字符串数组借用至 `uc_win_attach()` 返回。loader 用 `GetModuleHandleW` 定位当前映射，用 `GetModuleFileNameW` 取实际路径。查找或取得路径失败时在发现处记录系统错误并返回 `UC_ERR_MAP`，此时本次名单、受管范围和待调用入口尚未发布。宿主维持主样本进程期映射，附加 DLL 沿实际系统装卸期限。进程级初始化与发布中实际遇到的内部失败沿既有诊断终止边界。
- 未配对且指定 `host_entry` 时，`UC_ERR_OK` 返回后仍须等待启动对象的实际受管取指。若目标先退出，入口调用随进程一起结束。已有 Uc 时，回调正常返回才回到 `uc_win_attach()` 的调用方。C 回调在本地 HOST 帧内消费脚本错误，进程退出后的材料是已输出的日志。

### 内部接口与布局

| 所属对象 | 拟交付的声明和职责 |
|---|---|
| `loader/init.c` | 实现导出的 `uc_win_attach()`，直接消费公开原生参数。与 `loader_init()` 共享现有初始化。WMI、DXGI 发现随现有 `api_init()` 执行。已选样本身份交现有 `runtime_image_module` 和 `runtime_image_path`，带静态 TLS 的主 EXE 使用实际 `AddressOfIndex` 初始化 `runtime_main_tls_index_address`。 |
| `runtime/api/api.c` | 将 DLL 名单匹配和受管发布收敛为共同逻辑。`api_monitor_modules()` 用于批量替换名单，进程级导出 `uc_win_monitor_module_add()` 用于追加单项。两者在系统 loader lock 下应用名单并发布已驻留的匹配 DLL，后续装载通知复用同一套匹配和发布。按实际基址取得既有模块记录，卸载继续依据 `api_module_t.monitored` 回收受管范围。主样本按其接管路径发布。 |
| `runtime/memory/memory_commit.h` | 调整 `memory_commit_mapping(base, size)` 的发布顺序。按实际页保护逐段先发布 region，再撤真实 X，最后发布缓存失效，使在运行的线程第一次触发 NX 时能被 VEH 认领。 |
| 承载 ABI 的 PE 读取 | 将既有装载和首次接入共同使用的 PE 信息提取为 `WORD common_pe_win_info(uintptr_t module, uc_win_info *info);`。参数为已映射模块的实际基址和调用方输出，返回 PE `FileHeader.Characteristics`。由现有 `image_pe_attach()` 和首次交付 Uc 的 HOST 帧复用。当前模块身份使用已有样本基址字段，已发布的主 EXE TLS 索引沿既有 `runtime_main_tls_index_address` 消费。 |

多线程用户 hook 的增删和分派由 Unicorn 接口及各 Uc 的 HOST 执行边界交付。已驻留 DLL 的受管发布为 `load`、`launch` 和 `attach` 共用。对已经由模块登记持有的受管映像，复用已发布范围，实际卸载仍消费原记录。 [运行期追加监控模块](#运行期追加监控模块) · [现有视图提交实现](../src/backend/runtime/memory/memory_commit.h#L84)

宿主入口交付在现有 `runtime_host_tls_t` 中使用两个字段。启动对象的真实线程身份由这块 TLS 自身确定，已取得的 Uc 仍由 `record.uc` 持有。`uc_win_info` 在宿主调用帧临时填写，Python 侧沿用现有 `_UcWinInfo` 布局。

```c
/* runtime_host_tls_t 的新增字段，使用承载 ABI 的原生指针。 */
uc_win_host_entry_t host_entry; /* 仅由所属线程 HOST 写入和消费。 */
void *host_user_data;          /* 宿主所有，后端借用至该次入口调用结束。 */
```

原生线程路径在映像发布前将这两个值写进当前线程的静态 TLS，既有 NX 首次接入仍负责配对、建栈及建立 Uc。`runtime_thread_entry()` 导入系统现场后取出并清空两字段，再调用宿主。已有 Uc 路径使用当前调用帧中的参数。两条路径都以当时的模块信息填充既有 `win_image_base`、`win_entry` 和 `win_image_kind`，与实际续行 PC 分开使用。回调在普通 HOST 帧中调用。交互模式的输入等待由独立线程承担。跨过首次接入所需的持续状态只有入口函数与借用的用户数据。进程或线程先退出时，这两个非拥有字段随系统 TLS 结束。

### Python 宿主与借用

宿主通过原生 `host_entry` 调用进程内 Python。在同线程 HOST，绑定通过私有工厂 `Uc._from_win_handle(uch, info)` 把首次接入交付的原生句柄绑定到既有 `Uc` 类型，位数由宿主和后端配套确定。该工厂复用 `Uc` 的架构子类、回调容器和 `win_info` 转换。已有 Python `Uc` 时继续传原对象，并按本次 `info` 更新其 `win_info`。在宿主调用帧内将 C `info` 转为 Python 数值和 TLS 回调地址元组。已有 finalizer 字段表达 Python 的所有权，借用工厂把该字段设为 `None`。借用对象的显式 `close()` 抛出 `UcError(UC_ERR_HANDLE)`，原生 Uc 由实际线程的清理链关闭。

宿主调用 `entry(uc)` 执行一次性入口脚本，或把用于登记的 Uc 引用交给独立交互线程。接管后的第一次执行使用实际 PC。宿主持有借用对象和对应映射的 MMIO 回调引用，首期与目标主线程和解释器同寿命。通过任一受管 Uc 登记的 Python 用户 hook 由进程级登记持有，实际命中线程沿自己的 Uc 调用。主线程回收其原生 Uc 由现有退出链负责。随进程终止的 Python 对象及解释器资源由进程回收。 [进程级用户 hook](#进程级用户-hook)

脚本处理由自己发起的 `emu_start` 的正常停止和错误。宿主入口返回后，仍有效的回调可继续观察与干预。后续内部仿真若返回，沿既有 `runtime_thread_entry()` 终止边界。需要由本轮脚本执行承接停止的 hook，由脚本在结束该调用前移除。

```mermaid
flowchart LR
    HOST["目标 HOST 持有入口及解释器"] -->|借用至实际调用结束| TLS["启动线程静态 TLS 两字段"]
    TLS -->|首次 NX 后取出并清空| CALL["同线程 HOST 调用入口"]
    HOST -->|已有 Uc 时直接调用| CALL
    UC["线程唯一 Uc 槽"] -->|借用| CALL
    CALL -->|本次调用帧交付| PY["运行入口脚本或向交互线程交付登记引用"]
    PY -->|正常返回| RESUME["归还当前 HOST 调用帧"]
```

### 进程级用户 hook

受管 Uc 的 `hook_add()` 和 `hook_del()` 沿用原 Unicorn 的签名和句柄。通过这两个接口管理的所有用户 hook 共用当前目标进程的一份登记，覆盖已有和随后接入的受管 Uc，也包括本方案新增的 `UC_HOOK_WIN_MODULE_LOAD`。各类回调在原事件边界派发，收到实际触发事件的线程 Uc。`UC_HOOK_CODE` 以 `begin=address, end=address` 指定受管 VA，在该指令执行前调用。 [原 UC 用户 hooks](python.md#用户-hooks)

**函数和数据流的同步处理。** 脚本在受管函数入口或数据处理指令上登记 CODE hook，也可以用 MEM hook 观察指定数据地址的读写。实际命中线程在自己的 HOST 上调用回调，脚本通过原 Uc 读取或修改寄存器、内存，回调返回后该线程沿原执行路径继续。函数入口可按实际 ABI 修改参数，调用返回后的消费点可修改返回值。要改变一次写入的数据，可在写指令前的 CODE hook 中按实际指令修改生成写入值的寄存器或输入。普通 MEM 写回调的 `value` 是本次写入值的观察参数。各线程在自己的回调中处理命中，其他线程仍沿 Windows 调度。 [原 UC 寄存器与内存接口](python.md#内存寄存器与-cpu-context) · [写入回调的实际调用点](../patches/unicorn/win-integration/qemu/accel/tcg/cputlb.c.patch#L743)

例如，目标是 Windows x64 下参数为 `(buffer, length)` 的受管函数，在入口限制第二个整数参数。处理在一次回调内完成。

```python
from unicorn import UC_HOOK_CODE
from unicorn.x86_const import UC_X86_REG_RDX

def limit_length(uc, address, size, maximum):
    length = uc.reg_read(UC_X86_REG_RDX)
    if length > maximum:
        uc.reg_write(UC_X86_REG_RDX, maximum)

handle = uc.hook_add(UC_HOOK_CODE, limit_length, 4096,
                     begin=target_va, end=target_va)
```

1. **登记与撤销。** `hook_add()` 返回进程级句柄。登记持有原 hook 类型、地址范围、回调、用户数据及类型专用参数。`hook_del(handle)` 撤销同一条进程登记。接口成功返回表示变更已发布，各 Uc 在其 HOST 更新边界应用。关闭单个 Uc 时归还它的本地安装，其他线程仍可命中未撤销的登记。已开始的回调可以正常返回，回调引用与用户数据须存活至最后一个本地安装及在途回调结束。 [原 C hook 接口](../src/third_party/unicorn/include/unicorn/unicorn.h#L1068)
2. **安装与缓存。** 已有 Uc 在所属 HOST 的执行边界应用变更，正在仿真的线程沿既有内层退出机制到达该边界，原生调用中的线程在实际交回后应用。新 Uc 在运行第一条受管指令前应用当前登记。各 Uc 使用自己的 hook 列表和本地句柄完成安装与移除。CODE hook 在翻译时决定是否生成回调，运行期新增登记须在本地安装后使涉及的旧翻译块失效，再继续取指。内部指令计数的 hook 由本轮执行的 Uc 自己登记和移除。 [缓存同步](modules/L2-runtime/memory/cache.md#缓存同步控制流) · [首次线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收) · [CODE hook 的翻译入口](../patches/unicorn/win-integration/qemu/target/i386/translate.c.patch#L507)
3. **派发与续行。** Unicorn 按原 hook 类型、范围和返回语义调用回调。Python 绑定根据 C 回调实际传入的句柄交付命中线程的原 Uc，并在进程级登记中持有 Python 回调引用。需要停止时由回调调用 `emu_stop()`，本轮执行返回后，原调用者可从同一 Uc 的当前 PC 继续。 [Python 回调封装](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L352) · [停止与继续](modules/L2-runtime/execute.md#停止与继续)

```mermaid
flowchart LR
    API["任一受管 Uc 调用 hook_add 或 hook_del"] -->|发布或撤销| REG["WinUc 持有进程级登记"]
    REG -->|HOST 更新边界应用| EXISTING["已有 Uc 持有本地 hook"]
    REG -->|首次受管执行前应用| NEW["新 Uc 持有本地 hook"]
    EXISTING -->|命中时交付本线程 Uc| CALLBACK["原 Unicorn 回调"]
    NEW -->|命中时交付本线程 Uc| CALLBACK
```

#### 原有回调覆盖与当前缺口

以现有 C 事件分派和 Python 绑定为依据。进程级登记覆盖各类用户 hook，以下各路径仍按实际事件和所属 Uc 消费。

| 回调类型 | 多线程交付要点 |
|---|---|
| `UC_HOOK_CODE`、`UC_HOOK_BLOCK` | 保留指令前和翻译块入口的范围、长度及停止边界。运行中新增登记后，各 Uc 先使受影响的旧 TB 失效再继续取指。 |
| `UC_HOOK_MEM_READ`、`UC_HOOK_MEM_WRITE`、`UC_HOOK_MEM_READ_AFTER` | 匹配的是数据访问地址。首次加入普通访存 hook 时，已有 TB 可能直接访问内存，须重译这些 TB 后才能进入访存 helper。读后回调沿已完成读取的提交边界。C 已支持 `READ_AFTER`，Python 公共 `hook_add()` 需接入同一访存回调签名。 |
| `UC_HOOK_MEM_*_UNMAPPED`、`UC_HOOK_MEM_*_PROT` | 六类无效访问沿原 `bool` 结果决定重试或继续故障交付，保持同签名类型的组合登记。 |
| `UC_HOOK_MEM_FETCH` | 目前有常量和登记入口，成功取指路径缺少对应分派点。普通取指命中可通过 CODE hook 观察指令执行，无效取指由相应的 `UNMAPPED` 和 `PROT` hook 处理。 |
| `UC_HOOK_INTR`、`UC_HOOK_INSN_INVALID` | 沿原中断或非法指令路径消费，保留回调是否处理事件对后续 Windows 异常投递的影响。 |
| `UC_HOOK_INSN` | 保留指令 ID 和各指令的实际签名，包括端口输入返回值、CPUID 是否由回调接手及 SYSCALL／SYSENTER 的处理边界。C 已有 RDTSC／RDTSCP 回调，Python 公共入口目前未登记这两项。 |
| `UC_HOOK_EDGE_GENERATED`、`UC_HOOK_TCG_OPCODE` | 边生成事件由各 Uc 的真实翻译过程触发。TCG opcode 按 PC、opcode 和 flags 生成回调，增删时使涉及的旧 TB 失效。Python 的 opcode 和 flags 按 C 可变参数实际读取的 `int` 传递，PE32 下两个参数仍各占一个栈字。 |
| `UC_HOOK_TLB_FILL` | 保留原虚拟 TLB 路径的填充回调和返回值。是否触发取决于命中 Uc 的 TLB 模式及实际缓存未命中，变更涉及的旧 TLB 项由该 Uc 处理。WinUc 的真实地址和页保护仍沿自身访存契约。 |

Python 公共绑定当前捕获登记时的 `Uc`。改为按 C 回调传入的实际句柄取对象后，现场读写、回调异常及停止请求都交给命中线程的 Uc。公开执行调用沿原绑定交付回调异常。首次 NX 自建的内部 Uc 目前没有接收该异常的 Python 执行帧，其回调异常的诊断沿所属线程的 HOST 边界处理。 [Python 回调封装](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L352) · [内部 Uc 返回边界](../src/backend/runtime/thread.c#L274)

原版 Unicorn 2.1.4 的最小复现中，普通读取同时触发读前回调和 C 读后回调，登记的 `MEM_FETCH` 在同次正常执行中无命中。RDTSC／RDTSCP 可通过 C 登记并命中，Python 公共 `hook_add()` 返回 `UC_ERR_ARG`。`UC_HOOK_MEM_VALID` 的 C 宏使用 `UC_MEM_*` 事件值，Python 常量使用 hook 位掩码，组合登记需按对应回调类型的位掩码交付。 [C hook 类型与组合声明](../src/third_party/unicorn/include/unicorn/unicorn.h#L362) · [Python hook 表](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/unicorn.py#L1162) · [x86 绑定的指令选择](../src/third_party/unicorn/bindings/python/unicorn/unicorn_py3/arch/intel.py#L116)

### 运行期追加监控模块

模块监控名单属于目标进程。WinUc 进程初始化完成后，交互线程可通过顶层函数 `monitor_module_add(name_or_path)` 追加一个 DLL 短名或完整路径，作用范围覆盖当前进程的所有受管线程。接口在 HOST 调用，可等待系统 loader lock。匹配与构造参数 `monitor_modules` 使用同一规则。短名匹配所有目录下的同名模块，完整路径匹配对应路径，两者均忽略大小写。

```python
from unicorn import monitor_module_add

monitor_module_add("plugin.dll")
```

```c
UNICORN_EXPORT uc_err uc_win_monitor_module_add(const wchar_t *name_or_path);
```

Python 返回 `None`，C 函数返回 `UC_ERR_OK`，表示本项已追加且本次匹配的已驻留映像已发布。DLL 尚未装入时保留该项，后续实际装载时匹配。C 输入为 NUL 结尾的 UTF-16 字符串，调用内复制。WinUc 的模块登记持有名单，批量替换和单项追加共用现有名单与映像索引。

1. **处理当前映射。** 持有系统 loader lock 更新名单，并遍历进程的当前 DLL 映射。匹配后按实际基址取得已登记的模块，对尚未发布的范围逐段登记原执行分类、撤真实 X 并发布缓存失效。线程在后续取指消费变化，原生取指沿既有 NX 交回各自的 Uc。已完成的 TLS callback 和 `DllMain` 保留其结果。 [已有模块枚举](../src/backend/runtime/api/api.c#L809) · [NX 交接](modules/L2-runtime/context.md#nx-交接)
2. **处理后续装卸。** 实际装载通知使用更新后的名单，复用同一受管发布逻辑。需要受管的映射由模块匹配结果决定，同步交付 Python 装载回调则取决于加载线程是否有可接收该通知的 HOST 帧。实际卸载按模块记录撤销本次映射的 region 并发布缓存失效，名单中的名字供下一次装载匹配。已驻留 DLL 转为受管是名单变更的结果，`UC_HOOK_WIN_MODULE_LOAD` 由后续实际装载通知触发。 [已有卸载路径](../src/backend/runtime/api/api.c#L701)

### DLL 装载通知与 TLS 监控

事件源是现有 `api_dll_notification()` 收到 `LDR_DLL_NOTIFICATION_REASON_LOADED` 的时点。系统交付实际映射基址与范围。匹配进程级模块名单后，原生通知登记模块并发布受管范围。进程中登记了 `UC_HOOK_WIN_MODULE_LOAD` 且实际加载线程有可接收通知的 HOST 帧时，在同一次原生通知内同步调用回调。系统随后继续该 DLL 的初始化，包括 TLS callback 和 `DllMain`。 [现有系统装载通知](modules/L2-runtime/api.md#系统装载通知) · [Windows 通知契约](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)

`UC_HOOK_WIN_MODULE_LOAD` 通过现有 `hook_add()` 加入进程级登记，由 `hook_del()` 撤销。`load` 若要覆盖构造期间产生的静态依赖装载，可用构造关键字 `on_module_load` 提前发布同一种进程级登记。Python 绑定通过 `UC_CTL_WIN_INIT` 直接交付回调与用户数据，`loader_init` 在 `runtime_thread_register()` 之后、`loader_image_init()` 之前登记，保持既有延迟 CPU 初始化。C 控制入口在已有五个参数后追加 `uc_cb_win_module_load_t callback` 和 `void *user_data`。启动与接管来源共用这一登记。 [现有接管构造](modules/L3-loader/init.md#接管构造) · [进程级用户 hook](#进程级用户-hook)

```c
/* 同线程 HOST 在原 DLL 通知返回前同步调用。
 * path 借用至回调返回，path_length 为 UTF-16 代码单元数。 */
typedef void (*uc_cb_win_module_load_t)(uc_engine *uc, const wchar_t *path,
    size_t path_length, uint64_t base, uint64_t size, void *user_data);
```

```python
import ntpath
from unicorn import UC_HOOK_CODE, UC_HOOK_WIN_MODULE_LOAD

def on_module_load(uc, path, base, size, user_data):
    if ntpath.basename(path).casefold() == "plugin.dll":
        entry = base + 0x1230
        uc.hook_add(UC_HOOK_CODE, on_function, begin=entry, end=entry)

load_hook = uc.hook_add(UC_HOOK_WIN_MODULE_LOAD, on_module_load)
```

1. 原生 DLL 装载通知在 GUEST 帧中完成 `api_module_t` 和 region 发布。命中进程级装载 hook 且实际加载线程有可用的 HOST 消费者时，在通知帧上保留实际 GUEST 返回现场，借用 Windows 此次通知的路径、映射基址和大小，释放项目叶锁后经现有 HOST/GUEST 切换恢复该线程的 HOST 帧。其余通知在完成映像发布后按原调用帧返回。 [现有系统装载通知](modules/L2-runtime/api.md#系统装载通知) · [线程上下文切换](modules/L2-runtime/context.md#线程上下文切换)
2. `runtime_execute()` 在原生往返的恢复点识别装载通知，在同线程 HOST 调用当前 Uc 的 `UC_HOOK_WIN_MODULE_LOAD`。脚本可用 `base + RVA` 登记 TLS callback 或其调用目标的 CODE hook。C 路径按系统提供的长度借用，Python 绑定在回调前将它转换成 `str`。回调结束后，`context_run_guest()` 恢复同一个原生通知帧的实际续行，通知回到 Windows，系统随后进入 TLS 或 `DllMain`。后续真实 NX 照常导入 GUEST 现场和执行第一条指令。 [当前执行循环](../src/backend/runtime/execute.c#L18) · [现有 GUEST 恢复入口](../src/backend/runtime/context/context.h)
3. 回调期间原 GUEST 通知帧和 loader 锁仍然存活。回调用于匹配路径、计算地址、登记 hook 和采集信息，返回后由系统继续完成初始化。绑定保存 Python 异常，先恢复实际通知帧，再由外层构造或执行调用返回时交付。首期在固定 Wine x64 的合作宿主中评价。微软对原生 Windows 的通知帧内跨模块调用有明确限制，同线程切回 HOST 仍处于这次通知期间，原生 Windows 的 Python 同步回调可行性需单独确定。 [固定 Wine 装载源码](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L1793) · [Windows 通知回调限制](https://learn.microsoft.com/en-us/windows/win32/devnotes/ldrdllnotification)

交接借用本次系统通知帧。现有 `runtime_exit_input_t` 的联合增加 `module_load` 分支，类别为 `RUNTIME_EXIT_MODULE_LOAD`，载荷含通知帧借用的 `const UNICODE_STRING *path`、映射实际 `gaddr_t base`、`uint64_t size` 及实际 GUEST 续行的 `CONTEXT *resume`。它仅在本次同步往返有效，HOST 取出后清回 `RUNTIME_EXIT_NONE`。`api_module_t` 仍持有已登记模块及其卸载责任。每次装载通知在自己的调用帧内交付，由通知回调登记的 CODE hook 沿进程级登记的期限管理。 [进程级用户 hook](#进程级用户-hook)

## 映像、线程和日志的期限

- **映像发布。** 初始枚举与装卸通知在现有 Windows loader lock 下按实际映射基址复用同一模块记录。新 DLL 的装载通知在系统调用 TLS 和 DllMain 前完成既有映像发布。接管正在使用的映像时，先逐段发布 region，再撤真实 X，最后发布缓存失效。已配对 Uc 在后续取指消费新分类，原生线程从实际 NX 接入。已装载 EXE/DLL 沿系统模块身份和静态 TLS 表寻址。实际卸载撤销该映射的模块记录和范围。 [模块装卸](modules/L2-runtime/api.md#系统装载通知) · [映像发布](modules/L2-runtime/memory/memory.md#映像撤-x-与发布)
- **线程退出。** 最后一个受管退出回调结束后，后端沿 `runtime_thread_detach()` 回收 Uc、HOST 栈及身份资源，系统回收真实栈和静态 TLS。固定 Wine 在 DLL 线程退出通知之后调用主 EXE 的 TLS 回调。首期要求 WinUc 的退出通知晚于所选 DLL 的受管回调，主 EXE 在该阶段无受管回调。需要更晚清理的场景应在最后一个系统回调与静态 TLS 释放之间交付既有回收函数。 [真实系统顺序](windows/thread.md#模块索引与数据块的期限) · [线程登记与回收](modules/L2-runtime/thread.md#线程登记与回收)
- **进程退出和事后分析。** 目标实际退出时，等待输入和正在运行的 Python 都随进程结束。调用返回行仍在 API 真正返回后记录，进程终止前在途且未返回的调用保留其真实语义。事后可读的材料是已经提交的 WinUc 线程日志、按 PID 区分的目标故障日志，以及脚本已写出并由实际输出路径保留下来的记录。Windows 实际交付的未处理异常通知沿原过滤器边界继续。 [日志记录与保存](guide.md#日志记录与保存) · [未处理异常通知](modules/L2-runtime/exception.md#未处理异常通知)

## 行为回归

在 `load`、`launch` 和 `attach` 下复用同一个分析回调，观察命中时交付的线程 Uc 和目标实际消费的修改。`load` 通过 `Uc(path=...)` 装载后执行。`launch` 由发起方启动合作目标，在目标约定的进程内调用点接管。`attach` 由外部先启动同一合作目标，使选定 DLL 完成初始化并留在目标进程内，再从同一调用点接管。两条进程内接管路径均观察启动对象下一次进入受管代码时的实际 PC，并覆盖发布后发生的系统回调。已执行的初始化结果仍由目标续行消费。

两种启动来源均覆盖一次性脚本和独立交互线程。入口脚本设置停点、执行、修改现场和继续。交互线程等待输入时目标仍执行，由交互命令增删 hook，命中时在目标线程的回调中修改现场，目标续行实际消费修改后的值。另覆盖关闭交互线程后目标继续执行、原生调用期间延迟应用登记、工作线程退出，以及进程在交互线程等待输入期间被实际终止。原生 Windows 和 WoW64 按各自真实启动、分派与退出流程分别评价。 [平台范围](architecture.md#平台范围)

以宿主入口输出的线程身份和它收到的 Uc 为依据，覆盖正在执行相同 DLL 的其它线程各自接入，宿主入口由启动线程调用一次。已有 Uc 场景由调用方先完成本轮仿真，再调用接管入口，脚本须收到同一实例和已有 hooks。查找不到主样本时，原调用方消费 `UC_ERR_MAP`，日志记录实际模块查找失败。

用同一个回调先覆盖单线程，再由同一脚本在一个受管 Uc 上登记一次，让登记前已执行过指定 VA 的线程和登记后才接入的线程都到达该地址。回调在各自的命中时机收到该线程的原 Uc，每个线程随后实际消费回调对自身现场的修改。撤销同一登记后，已应用变更的线程再次执行该地址时不再调用该回调。让其中一个 Uc 带 `count` 执行，其他线程继续按自己的执行条件运行。

由没有 Uc 的 HOST 交互线程分别追加已驻留 DLL 和尚未加载的 DLL。已驻留 DLL 的后续受管取指触发已登记的 CODE hook，先前初始化的结果继续被目标消费。尚未加载的 DLL 在实际装载时进入受管范围。再卸载并重载匹配 DLL，使用新映射的实际基址观察后续执行。

模块加载回调用带真实 TLS callback 的合作 DLL 覆盖。TLS callback 的第一条指令及它首次调用的 DLL 函数各设一个已知 RVA。分别由 `Uc(path=...)` 绑定静态依赖和由不同受管线程动态装载 DLL，观察同一进程级装载登记收到实际加载线程的 Uc。脚本用本次同步通知的实际基址装上 CODE hook，两处均在首次执行时命中。另覆盖连续加载无 TLS callback 和 DLL 入口的受管依赖，每条通知在自身返回前各调用一次对应的 hook。
