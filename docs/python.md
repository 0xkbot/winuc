# Python 接口与示例

本文面向分析脚本作者，完整说明 Windows 接管实例的构造、初始化输出、函数调用、停止继续、状态访问、hooks 与关闭行为。安装步骤见[安装与运行](guide.md#运行环境)，第一次执行机器码可直接跟随 [README 示例](../README.md#运行第一个函数)。

[构造与初始化信息](#构造) · [run](#run) · [手动执行](#emu_start-与-emu_stop) · [内存与 CPU](#内存寄存器与-cpu-context) · [hooks](#用户-hooks) · [关闭](#错误与实例关闭) · [完整示例](#示例停止修改与继续)

## 平台与对象

从 `unicorn` 导入 `Uc`、`UcError` 和 `UC_*`，从 `unicorn.x86_const` 导入寄存器标识。Windows Python（包括通过 Wine 启动的 Windows Python）构造 `UC_ARCH_X86` 实例时自动启用 Windows 接管，x86 与 x64 均使用同一个 `Uc` 类。WinUc 默认通过[专用 Python 宿主](guide.md#winuc-python-宿主)使用系统交付的管理员令牌。其它宿主及架构使用原 Unicorn 实现。

Windows 接管下，每个真实线程只有一个存活的 Uc；在所属线程构造、执行、继续和关闭，真实 Windows callback 复用该线程的 Uc。停止或执行返回保留线程 TLS 中的 Uc 引用，不把对象迁移到另一线程。Windows wheel 包含对应位数的 DLL；非 Windows 使用该平台原始 UC 库。

## 接口范围

需要适配的方法保留 UC 同名接口和鸭子类型调用方式，复用 Unicorn 的寄存器、context、内存、hooks 和控制能力。本页集中说明 Windows 接管行为；普通 UC 实例保持原 Unicorn 契约。`run` 与 `win_info` 供 Windows 接管实例使用，其它环境使用 emu_start 执行。

除 `run(entry=...)` 的非零 entry 外，地址参数均为当前进程的虚拟地址（VA）。非零 entry 表示相对实际 image_base 的偏移（RVA），目标地址为 image_base + entry。长度的单位是字节，timeout 的单位是微秒。字符串、结构体和缓冲区由脚本持有，调用时按函数原型传入它们的地址。

## 构造

```python
class Uc:
    def __init__(self, arch, mode, cpu=None, *, path=None, base=0,
                 monitor_modules=None): ...
```

实际调用例如 `Uc(UC_ARCH_X86, UC_MODE_64, path="sample.dll")`。`path`、`base` 和 `monitor_modules` 只能使用关键字传入。

| 参数 | 含义 |
|---|---|
| `arch` | Windows 接管使用 `UC_ARCH_X86`，同时覆盖 x86 和 x64 |
| `mode` | 创建模式与 Windows Python、后端及样本匹配，x86 用 `UC_MODE_32`，x64 用 `UC_MODE_64` |
| `cpu` | 可选的 Unicorn CPU 型号；省略时使用默认型号，也可在首次 CPU 操作前用 `ctl_set_cpu_model` 设置 |
| `path` | 字符串或 PathLike，可指向 EXE、DLL 或非 PE 原始二进制；相对路径由 Windows 按构造时的当前目录解析为完整路径，PE 的模块路径查询返回该原文件完整路径。省略时只准备实例和栈，由脚本分配并写入代码 |
| `base` | `0` 由 Windows 选址，非零为 PE/raw 首选地址请求。实际地址读取 `uc.win_info.image_base`。Windows 先装载原 PE，首选副本未能采用时沿用系统已装载的原映像。raw 首选地址不能取得时交 Windows 选址，PE32 raw 使用本构建可执行的低地址范围 |
| `monitor_modules` | Windows 接管下可传一个 DLL 名、路径或混用两者的序列。`"plugin.dll"` 匹配任意目录的同名模块。带目录的字符串和 PathLike 作为路径，按构造时的当前目录解析。名称和完整路径均忽略大小写。`None` 和空序列表示不选择附加模块 |

PE32 的 `Uc` 从 x86 开始。默认 GDT 提供真实的 x86 和 AMD64 用户代码段，同一 Uc 可在两种模式下仿真。通过 GDTR 指定外部表时，调用方须在使用期间保留其内存，表地址可以位于 4 GiB 以上。写入 CS 或仿真远转移按目标描述符改变译码，停止、继续和快照恢复均保留当前模式。AMD64 指令与数据可使用 4 GiB 以上的受管内存。已配对的 PE32 线程在普通原生调用期间可从 x86 或 AMD64 的受管 NX 交回同一 Uc，普通 AMD64 NT 调用在实际返回时写入线程日志。仿真故障按故障模式投递 Windows，PE32 的未处理通知沿 x86 回调。见[逻辑执行模式](modules/L2-runtime/execute.md#同一-uc-的逻辑执行模式)、[异常处理范围](modules/L2-runtime/exception.md#异常处理范围)和[仿真示例](../tests/test_uc_state.py)。

构造装载文件和准备环境。目标映像本身的入口、初始 TLS callback 和 DllMain 由后续执行接口调用。依赖 DLL 的装载初始化由 Windows 处理，选中的依赖可在构造期间进入仿真。文件以 MZ 开头时交 PE 装载路径，其余按原始字节装载；PE 装载失败不会退回 raw。见[装载职责](modules/L3-loader/image.md#执行职责边界)。

在同一进程关闭 Uc 后重新构造同一 PE，复用已装载的映像、实际基址和现行页面权限。新 Uc 取得自己的启动栈及本次 EXE 主模块身份恢复责任。

### 监控加载的 DLL

```python
uc = Uc(UC_ARCH_X86, UC_MODE_64, path=r"C:\sample\app.exe",
        monitor_modules=["plugin.dll", r"C:\sample\helper.dll"])
uc.run()
```

要限定当前目录中的文件，可以传入 `r".\plugin.dll"` 或 `Path("plugin.dll")`。

后端先注册装载通知并发布名单，再装载 `path`。选中的 DLL 在静态导入解析或后续 GUEST 装载中实际装载时，通知在 Windows 调用其 TLS 回调和 DllMain 前登记映射并撤掉真实页面的执行权限。初始化继续由 Windows 按实际帧调用，进入受管代码时由当前线程的 Uc 仿真。名单生效时已驻留的模块沿原映射继续执行。配置名单后，静态导入初始化可能在构造返回前首次使用 CPU，CPU 型号可由构造参数 `cpu` 指定。

DLL 一旦登记，其映射在当前承载进程内保持受管直至 Windows 实际卸载。脚本调用已受管的 DLL 时，使用 Uc 的执行入口。该 DLL 卸载后，同一完整路径的重新装载依照当时的名单处理。见 [系统装载通知](modules/L2-runtime/api.md#系统装载通知)。

带静态 TLS 的主 EXE 持有[固定样本寻址表](modules/L2-runtime/thread.md#静态-tls-寻址视图)。这种情况下，受管 DLL 的仿真代码读取 TEB 的 TLS 根时也沿用该视图，其中只有主 EXE 的 TLS 槽可用。

## win_info

在 Windows/Wine 接管实例上，构造成功后可用 `info = uc.win_info` 取得初始化信息。Python 层提供以下字段：

| 字段 | 类型 | 含义与用法 |
|---|---|---|
| `image_base` | `int` | 样本映像的实际装载基址。目标函数的实际地址可用 `info.image_base + rva` 计算 |
| `entry` | `int` | PE 入口的实际 VA，或原始二进制的实际基址。使用 CRT 的 DLL 通常在 PE 入口完成 CRT 初始化，它不一定是源代码中 DllMain 的地址；PE 没有入口时为 `0` |
| `tls_callbacks` | `tuple[int, ...]` | 构造时读取的初始 TLS 回调函数实际地址，按 PE 数组顺序排列；没有回调时为 `()`。`run(init=True)` 执行初始 TLS，手动调用时须按回调原型准备参数 |

未传入 `path` 时，`image_base`、`entry` 为 `0`，`tls_callbacks` 为 `()`。这些字段只描述构造时的装载结果，不随执行刷新。函数调用由 `run` 自动准备；暂停后通过当前 PC、寄存器和栈继续执行。

### 构造的内部输出布局

绑定仅在本次构造调用中取得 `_UcWinInfo`，由 INIT 写入三个 uint64 字段，随后转换为上表的 `SimpleNamespace`。其中原始 tls_callbacks 是 C 数组地址，构造读取后形成 Python 元组；不把数组指针作为长期 Python 状态。C 布局完整定义见 [loader 控制接口](modules/L3-loader/init.md#c-控制接口)。

```python
class _UcWinInfo(ctypes.Structure):
    _fields_ = tuple((name, ctypes.c_uint64) for name in
                    ('image_base', 'entry', 'tls_callbacks'))
```

## run

```python
def run(self, entry=None, args=None, *, init=True, until=None, timeout=None) -> bool: ...
```

| 参数 | 含义 |
|---|---|
| `entry` | `None` 或 `0` 使用 PE 入口或 raw 基址；非零为相对实际 `image_base` 的 RVA，目标为 `image_base + entry`。没有装载文件时基址为零，非零 `entry` 即目标 VA |
| `args` | 整数或指针参数的序列。`None` 使用入口默认参数：DLL PE 入口为模块、`DLL_PROCESS_ATTACH` 和后端准备的本次临时 CONTEXT，EXE PE 入口为 PEB，raw 和其它目标无参数；`()` 明确表示不传参数 |
| `init` | 默认 `True`，先执行全部初始 TLS，DLL 再调用 PE 入口完成初始化；省略 `entry` 时 DLL 入口不重复调用。显式 `False` 跳过前置初始化。每次 `True` 都会重新初始化，raw 没有前置动作 |
| `until` | 目标执行到该 VA、尚未执行该位置指令时停止；`None` 或 `0` 不限地址 |
| `timeout` | 目标执行与正常完成后的工作线程等待共用的真实时间预算，单位为微秒；`None` 或 `0` 不限时。前置初始化和 DLL 启动入口改写后的自动续行不消耗预算；仅初始化时，等待可使用全部预算 |

每次 `run` 按后端构建的 ABI 建立新启动调用，并为该启动调用选择本构建的代码段。PE32 使用 x86 cdecl/stdcall 栈布局，64 位按值整数须拆为两个栈字，目标地址须能由 x86 调用寻址。PE32+ 使用 Windows x64 的参数寄存器和栈布局。字符串、缓冲区和结构体由脚本持有并传地址，直到目标调用结束。当前逻辑模式下的继续执行、浮点、向量或特殊调用约定用 `emu_start` 操作当前现场。

没有默认入口且未指定非零 `entry` 时，`run` 执行所请求的前置初始化，再进入工作线程等待。

`run` 在目标或初始化正常完成后，等待当前进程已接入仿真的工作线程退出。范围包括持有内部 Uc 的其它线程，以受管 NX 接入为准。Python 启动的线程若以同一方式接入，也在范围内。等待结束返回 `True`。达到地址、主动停止或执行超时时直接返回 `False`，继续在途调用可用 `emu_start`。工作线程等待超时也返回 `False`，此时目标已返回，可读取其实际返回值，仍在运行的线程继续由 Windows 调度。脚本应保留这些线程仍在使用的资源。目标的实际返回值通过 `reg_read` 或 `mem_read` 读取。由后端自动准备参数的 DLL PE 入口返回 FALSE 时抛出 `UcError(UC_ERR_MAP)`。以 `init=False` 且传入显式 `args` 调用同一入口时，函数按普通目标执行，返回零也可正常完成。线程等待的实际范围和句柄期限见[运行结束时等待工作线程](modules/L2-runtime/thread.md#运行结束时等待工作线程)。

调用已知 DLL 函数的例子如下。`target_rva` 和函数原型需要由分析者提供；此处约定它接收一个缓冲区指针和长度：

```python
# 继续使用已装载 DLL 的 uc；buffer 是当前进程可分配的地址。
buffer = 0x30000000
data = b"example"
uc.mem_map(buffer, 0x1000)
uc.mem_write(buffer, data)
completed = uc.run(entry=target_rva, args=(buffer, len(data)),
                   init=True, timeout=5_000_000)
if completed:
    output = uc.mem_read(buffer, len(data))
```

每次 `run` 都重新准备独立调用帧。脚本负责已有调用及其资源的使用期限，不得覆盖仍被真实 Windows 调用或 callback 引用的栈和启动数据；新 `run` 不负责取消、展开或完成旧调用。暂停后继续同一次调用应使用当前 CPU、栈和 `emu_start`。DLL 启动 CONTEXT 与自动入口的行为见下节。

### DLL 启动 CONTEXT 与初始化顺序

PE 的前置初始化按当前回调数组顺序执行全部初始 TLS；DLL 随后执行 PE 入口，EXE 的 PE 入口仍属于目标调用。这些步骤与后续目标沿同一条 GUEST 调用链线性执行，callback 返回后直接继续下一步。TLS 参数为 `(image_base, DLL_PROCESS_ATTACH, NULL)`。DLL PE 入口包含 CRT/DllMain，后端自动准备参数时使用 `(image_base, DLL_PROCESS_ATTACH, context)`。

这里的 context 是本次 GUEST 调用帧中的临时 Windows CONTEXT，从同一 Uc guest CPU 准备，作为 DLL 第三参数。它的启动字段如下：

| ABI | 启动入口（VA） | 启动参数 |
|---|---|---|
| x86 / WoW64 | EAX，默认为本次 GUEST 启动调用的正常续行 | EBX，默认为当前 PEB |
| x64 | RCX，默认为本次 GUEST 启动调用的正常续行 | RDX，默认为当前 PEB |

入口实际返回 FALSE 时抛出 `UcError(UC_ERR_MAP)`，不执行改写后的入口。返回 TRUE 且启动入口字段已改变时，WinUc 先记录一次入口改写事件，再按对应字段调用新入口；自动入口普通返回后，才处理显式目标。它不创建线程，返回值不作为 DllMain BOOL。DLL 返回后消费其中的启动字段，随后临时对象失效；脚本可在入口 hook 中读取第三参数所指内容。暂停保留 GUEST 栈，因此该局部对象在调用仍在途时保持有效。

此行为适用于后端自动准备参数的 DLL 入口，包括默认 `run()` 与 `init=True` 的前置入口。显式 args 覆盖 DLL 目标参数、或直接用 emu_start 手动调用时，第三参数由脚本负责，后端不推断它是 CONTEXT。`init=True` 时显式 args 只属于初始化之后的目标，不改变前置 DLL 参数。

每次 `run` 都从初始栈准备新的目标调用；每次 `init=True` 都重新执行前置初始化，不保存“初始化一次”的状态。DLL 在初始化中已经执行默认 PE 入口时，省略 entry 不会再次执行它；显式非零 entry 表示初始化后的另一次调用。用户 hook 可停止执行；until、timeout 的含义见本节参数说明。

暂停保留当前 CPU 和栈。继续同一次调用时，从当前 PC 用 `emu_start` 执行，不按阶段值重放初始化；hook 对 CPU 或内存的修改按修改后的实际流程生效，后端不恢复旧现场或承诺重建原来的执行顺序。

Windows 的 [DllMain 公开约定](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)只规定 lpvReserved 的 NULL/非 NULL 含义，没有定义该指针所指数据。上述临时启动参数与自动续行属于 WinUc 的分析接口行为。EXE 入口得到默认 PEB 参数，main/WinMain 参数仍由 CRT 处理；样本运行在承载 Python 的同一进程中，不另外建立命令行或样本进程。

## emu_start 与 emu_stop

| 接口 | 行为与返回 |
|---|---|
| `uc.emu_start(begin, until, timeout=0, count=0)` | 从 VA `begin` 执行。`until` 指定停止地址，`timeout` 限制执行时间，`count` 限制仿真指令数。正常停止返回 `None` |
| `uc.emu_stop()` | 请求停止当前执行，常用于 hook 内；返回 `None` |

`run` 自动准备函数调用及所请求的初始化；`emu_start` 保留原 UC 的现场执行方式。继续暂停调用时保留当前寄存器和栈，从当前 PC 恢复；`until_va` 为脚本指定的停止 VA：

```python
from unicorn.x86_const import UC_X86_REG_RIP  # x86 使用 UC_X86_REG_EIP

uc.emu_start(uc.reg_read(UC_X86_REG_RIP), until_va)
```

WinUc 接管实例在到达非零 `until` 指定的 VA 时停止，该地址的指令尚未执行。`until=0` 表示本次执行没有单一停止地址。启用多出口后，地址停止条件由出口列表决定。`count` 只统计该实例的仿真指令。`timeout` 单位为微秒，从本次公开 `emu_start` 调用开始计时，原生 API 执行期间也计时。`count` 和 `timeout` 为 `0` 时，对应维度不限。Windows 调用阻塞时，停止请求保留至控制返回后端后处理，不强行中断原 API。

`emu_start` 的执行限制和 `emu_stop` 只控制当前 Uc 的执行。公开调用返回后仍存活的线程按 Windows 调度运行；继续当前 Uc 不改变其它线程的挂起状态。样本显式调用 SuspendThread/ResumeThread 时，挂起计数、调度和实际结果仍按 Windows 原契约执行，目标上下文的交接顺序见 [thread handler](modules/L2-runtime/handler/thread.md#线程职责)；线程和共享数据的同步由样本及脚本负责，Get/SetContext 的调用时机和具体使用也属于样本；目标在原生 Windows 调用中时同样如此。内部线程 Uc 没有用户 hook，公开实例的 hooks、until 和 count 只覆盖该实例的仿真执行。

## 内存、寄存器与 CPU context

下表中的地址均为真实 VA，长度单位为字节。内存权限用 `UC_PROT_READ`、`UC_PROT_WRITE`、`UC_PROT_EXEC` 按位或组合，默认 `UC_PROT_ALL`。

| 接口 | 行为与返回 |
|---|---|
| `uc.mem_map(address, size, perms=UC_PROT_ALL)` | 在指定真实地址分配并登记样本内存；地址和长度按页对齐。接管实例指定地址 `0` 时抛出 `UcError(UC_ERR_MAP)` |
| `uc.mem_map_ptr(address, size, perms, ptr)` | Windows/Wine 鸭子方法：直接分配真实 Windows 内存，address 只请求首选地址；按 perms 登记，成功返回最终地址整数 |
| `uc.mmio_map(address, size, read_cb=None, read_ud=None, write_cb=None, write_ud=None)` | Windows/Wine 鸭子方法：直接分配真实 Windows 内存，address 只请求首选地址；成功返回最终地址整数 |
| `uc.mem_read(address, size)` | 读取并返回 `bytearray` |
| `uc.mem_write(address, data)` | 将 `bytes` 写入真实内存；已有数据缓冲区无需重复映射 |
| `uc.mem_protect(address, size, perms=UC_PROT_ALL)` | 修改页面权限；地址和长度按页对齐，执行权限按后端样本视图处理 |
| `uc.mem_unmap(address, size)` | 按页撤销提交并移除该段的 `mem_regions()` 登记。实例保留 reservation 并可重新提交 |
| `uc.mem_regions()` | 按地址升序迭代当前 GUEST 逻辑模式可见的已登记样本范围。每项为 `(begin, end, perms)`，含末地址 `end` |
| `uc.query(UC_QUERY_MODE)` / `uc.ctl_get_mode()` | 当前 Windows/Wine 接管实例均返回创建时的模式整数 `UC_MODE_32` 或 `UC_MODE_64` |
| `uc.reg_read(reg_id, aux=None)` | 返回寄存器值；通用寄存器为整数，特殊寄存器采用绑定规定的值格式 |
| `uc.reg_write(reg_id, value)` | 写入寄存器值 |
| `uc.reg_read_batch(reg_data)` | 批量读取，返回值元组；普通项是寄存器 ID，需要辅助参数时使用 `(reg_id, aux)` |
| `uc.reg_write_batch(reg_data)` | 批量写入，输入为 `(reg_id, value)` 序列 |
| `uc.context_save()` | 返回保存当前 CPU 状态的 `UcContext` |
| `uc.context_update(context)` | 用当前 CPU 状态更新已有的 `UcContext` |
| `uc.context_restore(context)` | 将保存的 CPU 状态恢复到实例 |
| `uc.ctl_remove_cache(lbound, ubound)` / `uc.ctl_flush_tb()` | 清除指定范围或全部指令翻译缓存。脚本通过 `mem_write` 写入会自动失效受影响的缓存，通过 HOST 原生指针写入后用这两个 UC 接口同步。样本发起的受监控 Windows 指令缓存刷新也会发布失效，见[代码一致性](modules/L2-runtime/memory/cache.md#代码一致性) |

上表中未列返回值的修改操作成功时返回 `None`。Windows 接管下，`mem_map_ptr` 与 `mmio_map` 的 address=0 表示直接由 Windows 选址；非零只请求首选地址，不能取得该首选范围时改由 Windows 选址，不因地址不同而报错。两者成功返回实际 VA，分配实际失败抛出 `UcError(UC_ERR_MAP)`；调用方以返回值进行后续访问、登记和 `mem_unmap`。该调整不改变 `mem_map` 的指定地址契约，非 Windows 的原始 Uc 继续使用原 Unicorn 行为。

这两个同名 Python 方法共用 `UC_CTL_WIN_ALLOC`，Windows 与 Wine 使用相同的 Windows 分配语义。`mem_map_ptr` 沿用 `perms`，`mmio_map` 分配读写内存。`ptr`、MMIO 回调和用户数据仅保留方法调用形状。返回范围由本 Uc 持有，按脚本 reservation 的既有规则解除映射及关闭回收。公开 C 映射入口保留原有签名。

第一次迭代 `uc.mem_regions()` 时，绑定调用 C 接口取得[本次枚举快照](modules/L2-runtime/memory/uc_memory.md#公开内存枚举)。CPU 尚未初始化时按创建模式选择范围，枚举本身不初始化 CPU。CPU 已初始化时，每个新迭代器在首次取值时按当前 GUEST 逻辑模式选择范围。

同一迭代器始终使用这份快照。每段含首尾地址，字节数为 `end - begin + 1`。若取出第一项后解除另一段映射，旧迭代器仍会列出快照中尚未读到的那一段。要查看最新映射和权限，请重新枚举。迭代结束或关闭时由绑定释放数组。

x86 只列出低于 4 GiB 的登记，最大末地址为 `0xFFFF_FFFF`。AMD64 列出全部登记，包括从 `0x1_0000_0000` 起的范围。PE32 的同一 Uc 每次枚举按当时的逻辑模式选择范围，回到 x86 后高地址登记仍保留。显式 `mem_map`、`mem_read`、`mem_write`、`mem_protect` 和 `mem_unmap` 使用完整地址。

显式传入地址的读写、改权和解除映射始终按请求地址和长度处理，枚举范围不限制这些操作，也不扩大当前构建的寻址能力。脚本 `mem_read` / `mem_write` 可访问受 guest 页保护限制的内容，后端在必要时临时取得权限并归还；样本指令访问仍受实际页面保护约束。CPU context 不包含真实内存、Windows 对象或原生调用栈，不能用于回滚整个任务。内存适配细节见[接管内存接口](modules/L2-runtime/memory/uc_memory.md#接管内存接口)。

### 查询模式与离线读取寄存器

Windows/Wine 接管的 x86 架构实例及其 `UcContext` 均支持 `reg_read`、`reg_write` 和对应的批量方法。即使以 `UC_MODE_32` 创建，也能检查和修改完整虚拟寄存器。寄存器宽度不改变执行位数，`query(UC_QUERY_MODE)` 和 `ctl_get_mode()` 仍返回创建模式。未接管的普通 Unicorn 保留原有行为。

| 寄存器 | Python 值 |
|---|---|
| 64 位通用寄存器、RIP、RFLAGS 及其别名 | 整数。写入宽度取决于所选寄存器 ID |
| XMM0–15、YMM0–15 | 分别为 128 位、256 位整数 |
| FP0–7 | x87 物理槽的二元组 `(mantissa, exponent)`，依次为低 64 位和高 16 位 |
| ST0–7 | 相对 x87 栈顶的寄存器，以整数低 80 位读写 |
| FS_BASE、GS_BASE | 虚拟段基址整数。FS_BASE 随创建模式取 32 或 64 位，GS_BASE 均为 64 位 |

在 `UC_MODE_32` 下写 EAX 或 EIP 会清零 RAX 或 RIP 的高 32 位，写 IP 会将 16 位值零扩展到 RIP。写 AX、AH 或 AL 只改变 RAX 中的相应位。完整宽度及别名规则见[公开虚拟寄存器与快照](modules/L2-runtime/execute.md#公开虚拟寄存器与快照)。

下面按创建模式选择读取宽度。混合位数仿真中需要保留完整指针时，直接读取 RIP 和 RSP。

```python
from unicorn import UC_MODE_64, UC_QUERY_MODE
from unicorn.x86_const import UC_X86_REG_EIP, UC_X86_REG_ESP
from unicorn.x86_const import UC_X86_REG_RIP, UC_X86_REG_RSP

mode = uc.query(UC_QUERY_MODE)
if mode == UC_MODE_64:
    regs = (UC_X86_REG_RIP, UC_X86_REG_RSP)
else:
    regs = (UC_X86_REG_EIP, UC_X86_REG_ESP)
ctx = uc.context_save()
pc, sp = ctx.reg_read_batch(regs)
```

`ctx.reg_read_batch(regs)` 按输入顺序返回元组。上例在 x86 下读取 32 位 EIP 和 ESP，在 AMD64 下读取 64 位 RIP 和 RSP。两种模式下都可直接用 `ctx.reg_read(UC_X86_REG_RIP)` 查看完整的 64 位虚拟寄存器。

在 CODE hook 中，若恢复快照改变了 PC 或代码段的译码模式，返回后从恢复的位置重新取指。相同地址的 hook 可能再次触发，只有实际执行的指令占用 `count`。仅恢复普通寄存器时，原指令继续使用恢复后的值。

实例继续执行不会更新快照。写入 `ctx` 只修改副本，`uc.context_restore(ctx)` 将快照恢复到实例，`uc.context_update(ctx)` 则用实例当前状态覆盖快照。快照包含完整虚拟寄存器与自有段表副本，源 Uc 关闭后仍可离线读写。自有 GDTR 随副本位置重定位，样本自设 GDTR/LDT 指向的外部内存仍由脚本或样本持有。

`bytes(ctx)` 和 pickle 保留[快照的内部布局](modules/L2-runtime/execute.md#自有段描述符表与-context)，仅适用于项目版本、构建位数、CPU 架构和创建模式均相同的环境。旧版原始快照不保证兼容。pickle 重建的 `UcContext` 可直接离线读写，绑定负责分配、持有和释放按 16 字节对齐的存储。

## 用户 hooks

Windows 接管实例不支持在 Unicorn 用户 hook 回调中直接或间接再次调用 `emu_start`，也不支持在 hook 内通过 `run` 启动另一轮执行；同一真实线程上同步启动其它 Uc 也属于此限制。hook 可以按既定接口观察或修改状态、请求 `emu_stop`，但必须等 hook 返回且本次执行调用结束后，才能再次启动执行。

`emu_stop` 只是停止请求，不使尚未返回的 hook 成为可重入执行入口。Windows API 的真实 callback 仍由同一执行循环处理，保持其正常调用和返回。

`uc.hook_add(htype, callback, user_data=None, begin=1, end=0, aux1=0, aux2=0)` 返回 hook 句柄，使用 `uc.hook_del(handle)` 删除。`htype` 使用 `UC_HOOK_*` 常量；默认范围覆盖全部地址，指定范围时包含 `begin` 和 `end`。`aux1` / `aux2` 用于特定 hook 类型的附加选择，例如指令标识。

CODE 回调在指令执行前接收 `(uc, address, size, user_data)`。接管实例遇到非法或未知编码时，`size` 是译码已消费的字节数。译码因指令超长而结束时，`size` 为 `0`。普通 MEM 回调接收 `(uc, access, address, size, value, user_data)`，无效内存及指令类 hook 的返回语义遵循原 Unicorn 接口。下面以 x64 为例，约定脚本已准备调用现场，`begin_va` 为执行起点，`stop_va` 为途中暂停位置，`until_va` 为最终停止 VA。

```python
from unicorn import UC_HOOK_CODE
from unicorn.x86_const import UC_X86_REG_RIP

def stop_here(uc, address, size, user_data):
    uc.emu_stop()

hook = uc.hook_add(UC_HOOK_CODE, stop_here, begin=stop_va, end=stop_va)
uc.emu_start(begin_va, until_va)
# 命中 stop_va 时，该条指令尚未执行；此处读取或修改寄存器、内存。
# 先删除 hook，避免从当前 PC 继续时在同一位置再次停止。
uc.hook_del(hook)
uc.emu_start(uc.reg_read(UC_X86_REG_RIP), until_va)
```

hook 可以读取和修改同一实例的寄存器与内存。Windows API 内实际原生执行的代码不触发 CODE/MEM hook；其回调进入样本仿真后仍触发。停止、修改与继续执行的完整示例见下文。

## 错误与实例关闭

执行或内存等接口失败通常抛出 `UcError`，其 `errno` 对应 `UC_ERR_*`；Python hook 中抛出的异常会重新抛回脚本。

仿真故障先按 Unicorn 的 hook 规则处理。未被 hook 消费的故障由 WinUc 投递给 Windows/Wine。PE32 按故障发生时的 GUEST 逻辑模式选择 x86 或 AMD64 投递，PE32+ 使用 AMD64 投递。样本处理器处理成功后，执行沿系统恢复的现场继续。见[异常处理范围](modules/L2-runtime/exception.md#异常处理范围)。

PE32 的[系统未处理异常通知](modules/L2-runtime/exception.md#未处理异常通知)沿 x86 回调，PE32+ 沿 AMD64 回调。Windows/Wine 实际调用后端登记的回调、原应用过滤器未要求继续执行，且故障线程仍有可恢复的 HOST 执行现场时，WinUc 将故障现场交回同一 Uc，当前 Python 执行调用抛出 `UcError(UC_ERR_EXCEPTION)`。

这是让脚本获知、记录或尝试介入的通知：可用原寄存器、context 和内存接口读取故障现场，系统异常码、地址与参数见[线程通知日志](modules/L2-runtime/exception.md#未处理异常通知日志)。它不表示 Windows 调用已经结束或完成展开，不自动丢弃在途日志，也不保证修改后能够可靠继续。系统未进入通知回调而实际终止时，不承诺返回脚本；其它 UC 错误和 hook 自身的 Python 异常沿原绑定处理。

样本真正退出进程或线程时，Windows 仍结束相应承载对象，Python 执行调用不以退出码返回。

### 实例关闭

使用 `uc.close()` 显式关闭实例，成功返回 `None`，对象随后不能继续执行；实际关闭失败抛出 `UcError`。脚本负责在资源不再被真实 Windows 调用、callback 或其它线程引用后释放实例。停止保留实例；关闭只释放实例自有资源，不取消或展开 Windows 调用。进程级后端持续至 Python 进程结束。完整资源边界见[实例关闭](modules/L3-loader/init.md#整体关闭)。

## 示例：停止、修改与继续

保存为 `app/basic.py`。同一份代码按当前 Windows Python 的指针宽度选择 x64 或 x86 模式。

```python
import struct
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import UC_X86_REG_EAX, UC_X86_REG_EIP, UC_X86_REG_RIP

is64 = struct.calcsize("P") == 8
pc = UC_X86_REG_RIP if is64 else UC_X86_REG_EIP
u = Uc(UC_ARCH_X86, UC_MODE_64 if is64 else UC_MODE_32)

address = 0x30000000
code = b"\xb8\x01\x00\x00\x00\x83\xc0\x02"  # mov eax,1; add eax,2
end = address + len(code)
u.mem_map(address, 0x1000)
u.mem_write(address, code)

u.emu_start(address, end, count=1)
print(u.reg_read(UC_X86_REG_EAX))            # 1：mov 已完成
saved = u.context_save()

u.reg_write(UC_X86_REG_EAX, 10)
u.emu_start(u.reg_read(pc), end)
print(u.reg_read(UC_X86_REG_EAX))            # 12

u.context_restore(saved)
u.emu_start(u.reg_read(pc), end)
print(u.reg_read(UC_X86_REG_EAX))            # 3

def stop_at_add(uc, address, size, user_data):
    uc.emu_stop()

hook = u.hook_add(UC_HOOK_CODE, stop_at_add,
                  begin=address + 5, end=address + 5)
u.reg_write(UC_X86_REG_EAX, 20)
u.emu_start(address + 5, end)
print(u.reg_read(UC_X86_REG_EAX))            # 20：add 尚未执行
u.hook_del(hook)
u.emu_start(u.reg_read(pc), end)
print(u.reg_read(UC_X86_REG_EAX))            # 22
u.close()
```

从当前现场继续时，保留当前寄存器和栈，用 `reg_read(pc)` 取得 `begin`；不重新准备调用。

## 示例：TLS 与 DLL 初始化

将以下代码保存为 `app/dll_init.py`，运行时传入与 Python 同位数的 DLL 路径。

```python
import struct
import sys
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64

mode = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
u = Uc(UC_ARCH_X86, mode, path=sys.argv[1])
print("completed:", u.run(init=True))
# u.run(init=False)            # 跳过前置初始化，目标仍为 PE 入口
# u.run(entry=target_rva, args=(pointer, 123), init=False,
#       until=stop_address, timeout=5_000_000)  # 目标和线程等待共用 5 秒
u.close()
```

在部署目录中运行：

```powershell
.\python-x64\python-host.exe app/dll_init.py app/sample.dll
```

Wine 环境用项目 Wine 启动同一 Windows Python，完整命令见[安装与运行](guide.md#wine-构建与运行)。

## 非 Windows 原生 Python

Linux/macOS 原生 Python 使用同一套修改后的 Python 绑定，并加载该平台的原始 Unicorn 动态库；不尝试加载 Windows DLL 或启动 Wine。Windows wheel 仍只用于 Windows Python。使用源码绑定时，从仓库根目录通过原有库查找参数指定原始 UC 库目录：

```sh
PYTHONPATH="$PWD/src/third_party/unicorn/bindings/python" \
LIBUNICORN_PATH=/path/to/native/unicorn/lib python3 analysis.py
```

在此环境中，构造仍接受 `path` / `base`，但不使用它们装载映像。执行、内存、寄存器和 hooks 均采用原 UC 行为。`run()` 只适用于 Windows/Wine 接管实例；普通 UC 实例使用 `emu_start` 执行。
