# Python 接口与示例

本文面向分析脚本作者，完整说明 Windows 接管实例的构造、初始化输出、函数调用、停止继续、状态访问、hooks 与关闭行为。安装步骤见[安装与运行](guide.md#运行环境)，第一次执行机器码可直接跟随 [README 示例](../README.md#运行第一个函数)。

[构造与初始化信息](#构造) · [run](#run) · [手动执行](#emu_start-与-emu_stop) · [内存与 CPU](#内存寄存器与-cpu-context) · [hooks](#用户-hooks) · [关闭](#错误与实例关闭) · [完整示例](#示例停止修改与继续)

## 平台与对象

从 `unicorn` 导入 `Uc`、`UcError` 和 `UC_*`，从 `unicorn.x86_const` 导入寄存器标识。Windows Python（包括通过 Wine 启动的 Windows Python）构造 `UC_ARCH_X86` 实例时自动启用 Windows 接管，x86 与 x64 均使用同一个 `Uc` 类。其它宿主及架构使用原 Unicorn 实现。

构造、执行、停止和状态访问始终使用同一个 Uc，Python 不另存 CPU 或页面状态，不实现 Windows handler。Windows wheel 包含对应位数的 DLL；非 Windows 使用该平台原始 UC 库。

## 接口范围

需要适配的方法保留 UC 同名接口和鸭子类型调用方式，复用 Unicorn 的寄存器、context、内存、hooks 和控制能力。本页集中说明 Windows 接管行为；普通 UC 实例保持原 Unicorn 契约。`run` 与 `win_info` 供 Windows 接管实例使用，其它环境使用 emu_start 执行。

所有内存地址都是当前进程 VA；只有 `run(entry=...)` 的非零 entry 使用相对 image_base 的 RVA。长度为字节，timeout 为微秒。字符串、结构体和缓冲区由脚本持有，并按函数原型传入地址。

## 构造

```python
class Uc:
    def __init__(self, arch, mode, cpu=None, *, path=None, base=0): ...
```

实际调用例如 `Uc(UC_ARCH_X86, UC_MODE_64, path="sample.dll")`。签名中 `*` 后的 `path`、`base` 只能使用关键字传入。

| 参数 | 含义 |
|---|---|
| `arch` | Windows 接管使用 `UC_ARCH_X86`，同时覆盖 x86 和 x64 |
| `mode` | 与承载 Windows Python 的位数匹配：x86 用 `UC_MODE_32`，x64 用 `UC_MODE_64` |
| `cpu` | 可选的 Unicorn CPU 型号；省略时使用默认型号，也可在首次 CPU 操作前用 `ctl_set_cpu_model` 设置 |
| `path` | 字符串或 PathLike，可指向 EXE、DLL 或非 PE 原始二进制；省略时只准备实例和栈，由脚本分配并写入代码 |
| `base` | `0` 由 Windows 选址；非零请求 PE 首选地址或原始二进制的分配地址，实际地址读取 `uc.win_info.image_base`。PE 请求失败可按原文件装载，raw 分配失败直接报错 |

构造只装载文件、准备环境，不执行样本。文件以 MZ 开头时交 PE 装载路径，其余按原始字节装载；PE 装载失败不会退回 raw。初始化输出见下节 win_info。

## win_info

在 Windows/Wine 接管实例上，构造成功后可用 `info = uc.win_info` 取得初始化信息。Python 层提供以下字段：

| 字段 | 类型 | 含义与用法 |
|---|---|---|
| `image_base` | `int` | 样本映像的实际装载基址。目标函数的实际地址可用 `info.image_base + rva` 计算 |
| `entry` | `int` | PE 入口的实际 VA，或原始二进制的实际基址。使用 CRT 的 DLL 通常在 PE 入口完成 CRT 初始化，它不一定是源代码中 DllMain 的地址；PE 没有入口时为 `0` |
| `tls_callbacks` | `tuple[int, ...]` | 构造时读取的初始 TLS 回调函数实际地址，按 PE 数组顺序排列；没有回调时为 `()`。`run(init=True)` 执行初始 TLS，手动调用时须按回调原型准备参数 |
| `sp` | `int` | 后端为新的独立函数调用准备的初始栈指针。脚本准备新调用时，可将它写入 `RSP` / `ESP` |
| `return_address` | `int` | 后端准备的返回边界地址。脚本将它放入函数调用帧，并作为 `emu_start` 的 `until`，即可在函数返回到此地址时停止 |

未传入 `path` 时，`image_base`、`entry` 为 `0`，`tls_callbacks` 为 `()`，但 `sp` 和 `return_address` 仍可用于执行脚本写入的机器码。所有字段都是构造时的初始化结果，不会随样本执行刷新。停止后继续同一次调用时，应保留当前寄存器和栈，通过 `reg_read` 取得当前指令地址，不要把栈重置为 `info.sp`。

## run

```python
def run(self, entry=None, args=None, *, init=True, until=None, timeout=None) -> bool: ...
```

| 参数 | 含义 |
|---|---|
| `entry` | `None` 或 `0` 使用 PE 入口或 raw 基址；非零为相对实际 `image_base` 的 RVA，目标为 `image_base + entry`。没有装载文件时基址为零，非零 `entry` 即目标 VA |
| `args` | 整数或指针参数的序列。`None` 使用入口默认参数：DLL PE 入口为模块、`DLL_PROCESS_ATTACH` 和后端准备的独立 CONTEXT，EXE PE 入口为 PEB，raw 和其它目标无参数；`()` 明确表示不传参数 |
| `init` | 默认 `True`，先执行全部初始 TLS，DLL 再调用 PE 入口完成初始化；省略 `entry` 时 DLL 入口不重复调用。显式 `False` 跳过前置初始化。每次 `True` 都会重新初始化，raw 没有前置动作 |
| `until` | 目标执行到该 VA、尚未执行该位置指令时停止；`None` 或 `0` 不限地址 |
| `timeout` | 目标执行的真实时间上限，单位为微秒；`None` 或 `0` 不限时。前置初始化及 DLL 启动入口改写后的自动续行不受这份地址、时间限制 |

`args` 按当前 CPU 实际执行 ABI 的机器字传值：x86 采用 cdecl/stdcall 栈布局，64 位按值整数须拆为两个栈字；x64 使用 Windows x64 的参数寄存器和栈布局。字符串、缓冲区和结构体由脚本持有并传地址，直到本次目标调用结束。浮点、向量或特殊调用约定用 `emu_start` 手动准备寄存器及栈。

没有默认入口且未指定非零 `entry` 时，`run` 只执行所请求的前置初始化；没有前置动作时直接完成。

`run` 在目标正常返回或无目标的调用正常完成时返回 `True`，达到地址、超时或主动停止时返回 `False`。这个布尔值表示本次调用是否完成，**不是目标函数的返回值**；目标返回值用 `reg_read` 或 `mem_read` 读取。DLL PE 入口返回 FALSE 时抛出 `UcError(UC_ERR_MAP)`。 RUN 内部正常衔接的初始化、目标与自动入口阶段之间不进行分析暂停；因完成、停止或错误实际返回脚本前，仍按公开执行契约暂停其它样本线程。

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

每次 `run` 都重新准备独立调用帧。旧调用仍有在途原生帧时，新 `run` 先沿既有 Windows 展开路径完成旧调用及 handler 的真实收尾，再覆盖启动 CONTEXT、重建栈并开始新调用；旧调用的 finally 可能在此执行。收尾被 hook 停止时返回 `False`，保留实际展开现场，本次新目标及其参数安排取消；用 `emu_start` 继续收尾，完成后再发起新调用。错误线程或 ABI 不匹配抛出 `UcError(UC_ERR_RESOURCE)`，实际执行错误原样传播，尚被原生帧引用的数据不被覆盖。暂停后继续同一次调用应使用 `emu_start`；若暂停发生在前置初始化中，原 `run` 尚未开始的显式目标及参数安排已取消，继续完成初始化后需要另行调用目标。DLL 启动 CONTEXT 与自动阶段的完整行为见下节。

### DLL 启动 CONTEXT 与初始化顺序

PE 的前置初始化按当前回调数组顺序执行全部初始 TLS；DLL 随后执行 PE 入口，EXE 的 PE 入口仍属于目标调用。TLS 参数为 `(image_base, DLL_PROCESS_ATTACH, NULL)`。DLL PE 入口包含 CRT/DllMain，后端自动准备参数时使用 `(image_base, DLL_PROCESS_ATTACH, context)`。

这里的 context 是 WinUc 从同一 Uc guest CPU 准备的独立 Windows CONTEXT，用于本次分析启动，不是 HOST 的调用续行。它的启动字段如下：

| ABI | 启动入口（VA） | 启动参数 |
|---|---|---|
| x86 / WoW64 | EAX，默认为分析返回边界 | EBX，默认为当前 PEB |
| x64 | RCX，默认为分析返回边界 | RDX，默认为当前 PEB |

入口实际返回 FALSE 时抛出 `UcError(UC_ERR_MAP)`，不执行改写后的入口。返回 TRUE 且启动入口字段已改变时，WinUc 先记录一次入口改写事件，再按对应字段调用新入口；自动入口普通返回后，才处理显式目标。它不创建线程，返回值不作为 DllMain BOOL。独立 CONTEXT 的改写保留，下一次自动准备 DLL 参数时覆盖，实例关闭时释放；脚本可在入口 hook 中读取第三参数所指内容。

此行为适用于后端自动准备参数的 DLL 入口，包括默认 `run()` 与 `init=True` 的前置入口。显式 args 覆盖 DLL 目标参数、或直接用 emu_start 手动调用时，第三参数由脚本负责，后端不推断它是 CONTEXT。`init=True` 时显式 args 只属于初始化之后的目标，不改变前置 DLL 参数。

每次 `run` 都从初始栈准备新的目标调用；每次 `init=True` 都重新执行前置初始化，不保存“初始化一次”的状态。DLL 在初始化中已经执行默认 PE 入口时，省略 entry 不会再次执行它；显式非零 entry 表示初始化后的另一次调用。自动续行不受目标 until/timeout 限制，用户 hook 仍可停止它。

暂停时当前 CPU、栈和自动阶段保留。从当前 PC 用 emu_start 继续，不重跑已完成的 TLS/DllMain 或重复入口改写事件。前置阶段暂停并使 run 返回后，尚未开始的显式目标及其 args/until/timeout 安排取消；emu_start 完成当前自动阶段后停在返回边界，需要目标时再调用 run。执行错误结束自动阶段，新的 run 放弃旧阶段并建立新调用。

Windows 的 [DllMain 公开约定](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)只规定 lpvReserved 的 NULL/非 NULL 含义，没有定义该指针所指数据。上述独立启动结构与自动续行属于 WinUc 的分析接口行为。EXE 入口得到默认 PEB 参数，main/WinMain 参数仍由 CRT 处理；样本运行在承载 Python 的同一进程中，不另外建立命令行或样本进程。

## emu_start 与 emu_stop

| 接口 | 行为与返回 |
|---|---|
| `uc.emu_start(begin, until, timeout=0, count=0)` | 从 VA `begin` 执行，到 VA `until` 前停止；`timeout` 单位为微秒，`count` 限制仿真指令数，二者为 `0` 时不限。正常停止返回 `None` |
| `uc.emu_stop()` | 请求停止当前执行，常用于 hook 内；返回 `None` |

`emu_start` 使用当前寄存器和栈，不自动准备函数参数、TLS 或 DLL 初始化。准备新调用时可使用 `win_info.sp` 和 `return_address`；继续暂停调用时保留当前栈，从当前 PC 恢复：

```python
from unicorn.x86_const import UC_X86_REG_RIP  # x86 使用 UC_X86_REG_EIP

uc.emu_start(uc.reg_read(UC_X86_REG_RIP), uc.win_info.return_address)
```

`until` 在仿真到达该地址时停止，`count` 只统计该实例的仿真指令。`timeout` 从本次公开 emu_start 调用开始计时，原生 API 执行期间也计时；Windows 调用阻塞时，停止请求保留至控制返回后端后处理，不强行中断原 API。

最外层公开执行返回前，后端暂停已登记的其它样本线程；继续执行时恢复本次实际挂起的集合。嵌套执行返回不另行暂停线程，调用 Python 的线程不会仅因使用过 WinUc 就加入样本暂停集合。内部线程 Uc 没有用户 hook，公开实例的 hooks、until 和 count 只覆盖该实例的仿真执行。

## 内存、寄存器与 CPU context

下表中的地址均为真实 VA，长度单位为字节。内存权限用 `UC_PROT_READ`、`UC_PROT_WRITE`、`UC_PROT_EXEC` 按位或组合，默认 `UC_PROT_ALL`。

| 接口 | 行为与返回 |
|---|---|
| `uc.mem_map(address, size, perms=UC_PROT_ALL)` | 在指定真实地址分配并登记样本内存；地址和长度按页对齐 |
| `uc.mem_read(address, size)` | 读取并返回 `bytearray` |
| `uc.mem_write(address, data)` | 将 `bytes` 写入真实内存；已有数据缓冲区无需重复映射 |
| `uc.mem_protect(address, size, perms=UC_PROT_ALL)` | 修改页面权限；地址和长度按页对齐，执行权限按后端样本视图处理 |
| `uc.mem_unmap(address, size)` | 按页撤销提交；保留地址范围直到所属实例关闭，同一实例可重新提交 |
| `uc.mem_regions()` | 返回 `(begin, end, perms)` 的迭代器，`end` 包含在范围内；只枚举后端登记的样本范围 |
| `uc.reg_read(reg_id, aux=None)` | 返回寄存器值；通用寄存器为整数，特殊寄存器采用绑定规定的值格式 |
| `uc.reg_write(reg_id, value)` | 写入寄存器值 |
| `uc.reg_read_batch(reg_data)` | 批量读取，返回值元组；普通项是寄存器 ID，需要辅助参数时使用 `(reg_id, aux)` |
| `uc.reg_write_batch(reg_data)` | 批量写入，输入为 `(reg_id, value)` 序列 |
| `uc.context_save()` | 返回保存当前 CPU 状态的 `UcContext` |
| `uc.context_update(context)` | 用当前 CPU 状态更新已有的 `UcContext` |
| `uc.context_restore(context)` | 将保存的 CPU 状态恢复到实例 |
| `uc.ctl_remove_cache(lbound, ubound)` / `uc.ctl_flush_tb()` | 清除指定范围或全部指令翻译缓存；日常代码修改由后端自动同步 |

上表中未列返回值的修改操作成功时返回 `None`。脚本 `mem_read` / `mem_write` 可访问受 guest 页保护限制的内容，后端在必要时临时取得权限并归还；样本指令访问仍受实际页面保护约束。CPU context 不包含真实内存、Windows 对象或原生调用栈，不能用于回滚整个任务。`mem_map_ptr` 和 MMIO 不用于接管实例，调用返回 `UC_ERR_ARG`；普通 UC 实例保留原语义。内存适配细节见[接管内存接口](design/memory.md#接管内存接口)。

WoW64 实例跨 x86/AMD64 模式执行时仍使用同一个 CPU，寄存器及 context 接口保留完整 x86-64 状态和 UC 的 32/16/8 位别名。`ctl_get_mode` 报告构造模式，实际译码由当前 CPU 的 CS 状态决定；64 位代码停止后继续时传入完整 PC，不按初始 UC_MODE_32 截断。保存的 context 包含当前模式与自有段表副本，寿命不依赖源 Uc；样本自设 GDTR/LDT 指向的外部内存仍由脚本或样本持有。

## 用户 hooks

`uc.hook_add(htype, callback, user_data=None, begin=1, end=0, aux1=0, aux2=0)` 返回 hook 句柄，使用 `uc.hook_del(handle)` 删除。`htype` 使用 `UC_HOOK_*` 常量；默认范围覆盖全部地址，指定范围时包含 `begin` 和 `end`。`aux1` / `aux2` 用于特定 hook 类型的附加选择，例如指令标识。

CODE 回调在指令执行前接收 `(uc, address, size, user_data)`；普通 MEM 回调接收 `(uc, access, address, size, value, user_data)`，无效内存及指令类 hook 的返回语义遵循原 Unicorn 接口。下面以 x64 为例，约定脚本已准备调用现场，`begin_va` 为执行起点，`stop_va` 为途中需要暂停的实际 VA：

```python
from unicorn import UC_HOOK_CODE
from unicorn.x86_const import UC_X86_REG_RIP

def stop_here(uc, address, size, user_data):
    uc.emu_stop()

hook = uc.hook_add(UC_HOOK_CODE, stop_here, begin=stop_va, end=stop_va)
uc.emu_start(begin_va, uc.win_info.return_address)
# 命中 stop_va 时，该条指令尚未执行；此处读取或修改寄存器、内存。
# 先删除 hook，避免从当前 PC 继续时在同一位置再次停止。
uc.hook_del(hook)
uc.emu_start(uc.reg_read(UC_X86_REG_RIP), uc.win_info.return_address)
```

hook 可以读取和修改同一实例的寄存器与内存。Windows API 内实际原生执行的代码不触发 CODE/MEM hook；其回调进入样本仿真后仍触发。停止、修改与继续执行的完整示例见下文。

## 错误与实例关闭

执行或内存等接口失败通常抛出 `UcError`，其 `errno` 对应 `UC_ERR_*`；Python hook 中抛出的异常会重新抛回脚本。

仿真异常先按 Unicorn 的 hook 规则处理，未被消费的异常交给 Windows。后端为公开执行调用设置了[终结帧](design/runtime.md#终结帧与返回边界)，用于承接 Windows 已完成展开的异常。只有异常确实展开到该帧，并到达后端的异常返回位置时，本次执行调用才返回 `UC_ERR_EXCEPTION`，由 Python 抛出 `UcError`。未到达该边界时，Windows 的未处理异常流程可能直接终止进程。详见[事件处理](design/runtime.md#事件处理)、[平台约束](design/exception.md#平台约束)及[平台范围](design/architecture.md#平台范围)。

样本真正退出进程或线程时，Windows 仍结束相应承载对象，Python 执行调用不以退出码返回。

### 实例关闭

使用 `uc.close()` 显式关闭实例，成功返回 `None`，对象随后不能继续执行。关闭失败抛出 `UcError`，对象保留；存在未返回的原生调用且承载线程尚未结束时，须在原线程关闭成功后再丢弃最后一个引用。停止执行会保留实例；关闭实例只释放实例资源，进程级后端持续至 Python 进程结束。完整关闭时序见[实例关闭](design/runtime.md#实例关闭)。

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

从当前现场继续时，保留当前寄存器和栈，用 `reg_read(pc)` 取得 `begin`。初始 `win_info.sp` 只在脚本准备一次新的独立函数调用时使用，不在停止后自动重置。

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
#       until=stop_address, timeout=5_000_000)  # 目标最多运行 5 秒
u.close()
```

在部署目录中运行：

```powershell
.\python-x64\python.exe app/dll_init.py app/sample.dll
```

Wine 环境用项目 Wine 启动同一 Windows Python，完整命令见[安装与运行](guide.md#wine-构建与运行)。

## 非 Windows 原生 Python

Linux/macOS 原生 Python 使用同一套修改后的 Python 绑定，并加载该平台的原始 Unicorn 动态库；不尝试加载 Windows DLL 或启动 Wine。Windows wheel 仍只用于 Windows Python。使用源码绑定时，从仓库根目录通过原有库查找参数指定原始 UC 库目录：

```sh
PYTHONPATH="$PWD/src/third_party/unicorn/bindings/python" \
LIBUNICORN_PATH=/path/to/native/unicorn/lib python3 analysis.py
```

在此环境中，构造仍接受 `path` / `base`，但不使用它们装载映像。执行、内存、寄存器和 hooks 均采用原 UC 行为。`run()` 只适用于 Windows/Wine 接管实例；普通 UC 实例使用 `emu_start` 执行。
