# Python 使用与示例

[使用指南](README.md) · [项目设计](../README.md)

## Python 初始化与常用接口

```python
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64

u = Uc(UC_ARCH_X86, UC_MODE_64)                        # 只建立 Windows 接管实例
# 或者：u = Uc(UC_ARCH_X86, UC_MODE_64, path="sample.dll", base=0)
```

构造的完整参数为 `Uc(arch, mode, cpu=None, *, path=None, base=0)`。`mode` 必须与 Windows Python 的位数一致。`path` 可以是 EXE 或 DLL 的路径。`base=0` 表示由 Windows 选择地址，非零值表示请求指定的装载基址。可选的 `cpu` 参数用于在首次 CPU 操作前配置 Unicorn CPU 型号。

构造不会执行样本的初始 TLS 回调或 PE 入口。对于 DLL，这意味着构造期间也不调用其 DllMain。调用 `run()` 才会默认完成初始 TLS 和入口执行；脚本也可以用 `emu_start` 手动安排这些调用。`u.win_info` 包含：

| 字段 | 脚本用途 |
|---|---|
| `image_base` | 实际映像基址 |
| `entry` | PE 入口的实际地址。对 DLL 而言，这是其 PE 入口例程；使用 CRT 的 DLL 通常在此完成 CRT 初始化 |
| `tls_callbacks` | 初始 TLS callback 函数实际地址的元组；直接遍历，无回调时为 `()` |
| `sp` | 初始调用栈位置 |
| `return_address` | 初始调用帧中的返回边界，可作为 `emu_start` 的 `until` |

未装载样本时 `image_base`、`entry` 为零，`tls_callbacks` 为 `()`。所有字段均为初始化结果，运行过程中不随当前 CPU 或样本内容改变；回调元组在构造时提取，不跟踪原 PE 数组的后续修改。

| 方法 | 使用方式 |
|---|---|
| `run(entry=None, *, tls=True)` | 默认完成初始 TLS 与 PE 入口；本轮完成返回 `True`，`emu_stop` 主动取消返回 `False` |
| `emu_start(begin, until, timeout=0, count=0)` | 从 `begin` 执行；`until` 在到达地址时停止；`timeout` 单位为微秒，`count` 限制仿真指令数；`timeout`、`count` 为零时不设置对应限制 |
| `emu_stop()` | 请求停止当前执行。返回脚本后，读取当前 PC，并在下一次 `emu_start` 中传入继续地址 |
| `reg_read` / `reg_write`、批量版本 | 读取和修改同一 Uc CPU 的寄存器 |
| `context_save` / `context_restore` | 保存和恢复 CPU 现场，不恢复 Windows 对象、原生调用栈或进程内存 |
| `mem_map` / `mem_read` / `mem_write` | 在真实进程地址空间中分配或读写内存，原生 API 与仿真访问同一地址的数据 |
| `mem_protect` / `mem_unmap` / `mem_regions` | 修改内存保护、撤销页面提交或枚举样本内存。真实地址适配见[接管内存接口](../region.md#接管内存接口) |
| `hook_add` / `hook_del` | 添加和删除用户 hook，CODE/MEM hook 观察样本的仿真执行 |
| `ctl_remove_cache` / `ctl_flush_tb` | 使用同一实例的翻译缓存控制能力 |
| `close()` | 关闭实例并释放实例资源。仍有未返回的原生调用且承载线程尚未结束时，须在原线程显式关闭 |

`mem_map` 示例中的地址必须位于本进程可分配的范围内，实际地址冲突以 `UcError` 返回。`mem_unmap` 撤销页面提交，但保留地址范围（reservation）直到所属实例关闭；同一实例可以在该范围内重新提交页面。WinUc 的真实地址模型不使用 `mem_map_ptr` 或 MMIO，这些入口当前返回 `UC_ERR_ARG`。

`count` 不计入原生 Windows 指令。`timeout` 从本次公开执行调用开始计时。原生 API 阻塞期间，后端保留停止请求，待控制返回后端后再处理。

最外层公开执行返回前，后端暂停样本线程集合中的目标线程，并保存本次真实挂起操作对应的句柄；继续执行时，再按保存的集合恢复线程。嵌套执行返回时不另行暂停线程。Python 调用线程不会仅因调用过 WinUc 就被加入样本暂停集合。具体边界见 [runtime](../runtime/execution.md#执行入口与宿主续行)。

公开仿真调用发生错误时，Python 抛出 `UcError`，其 `errno` 对应相应的 `UC_ERR_*`。Python hook 抛出的异常也会经原绑定返回脚本。

停止执行会保留实例。`Uc.close()` 在底层 `uc_close` 成功后撤销 finalizer 并清空句柄。关闭失败时抛出 `UcError`，实例和 finalizer 仍然保留。存在在途原生调用时，按[实例关闭](../runtime/execution.md#实例关闭)的要求在原线程关闭成功后再丢弃最后一个引用。关闭实例不会结束进程级后端，完整任务的资源生命周期以所属 Python 进程结束为边界。

## 非 Windows 原生 Python

Linux/macOS 原生 Python 使用同一套修改后的 Python 绑定，并加载该平台的原始 Unicorn 动态库；不尝试加载 Windows DLL 或启动 Wine。Windows wheel 仍只用于 Windows Python。使用源码绑定时，从仓库根目录通过原有库查找参数指定原始 UC 库目录：

```sh
PYTHONPATH="$PWD/src/third_party/unicorn/bindings/python" \
LIBUNICORN_PATH=/path/to/native/unicorn/lib python3 analysis.py
```

在此环境中，构造仍接受 `path` / `base`，但不使用它们装载映像。执行、内存、寄存器和 hooks 均采用原 UC 行为。`run()` 只适用于 Windows/Wine 接管实例；普通 UC 实例使用 `emu_start` 执行。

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
print("completed:", u.run())
# u.run(tls=False)             # 显式跳过初始 TLS
# u.run(entry=address)         # 指定入口实际 VA
u.close()
```

`run()` 默认在同一次执行调用内完成全部初始 TLS、DLL 入口和启动 CONTEXT 续行，不带 `until`、`count`、`timeout`，也不在 TLS 阶段之间返回脚本。TLS 以 `(image_base, DLL_PROCESS_ATTACH, NULL)` 调用；DLL 入口第三参数为可写的启动 CONTEXT 地址。后端自动准备 x86 栈参数，以及 x64 参数寄存器、调用方必须保留的栈空间（shadow space）和栈对齐。DLL 入口成功返回后，后端恢复这份启动现场，再从其中指定的位置继续执行；入口对现场的修改因此会影响后续执行。

正常完成返回 `True`，`emu_stop` 主动取消返回 `False`。DLL 入口返回 `FALSE` 时，Python 抛出 `UcError(UC_ERR_MAP)`。执行错误会抛出相应的 `UcError`，Python hook 异常则重新抛回脚本。DLL 默认在入口返回、启动现场指定的续行也完成后结束本轮；后端内部为处理原生调用或事件而退出一次仿真循环，不表示本轮已经完成。

取消后保留当前现场，可使用 `emu_start` 手动继续；再次 `run()` 是新一轮启动，不自动接续剩余阶段。指定入口仍遵循映像入口的原型，任意分析函数使用 `emu_start` 自行准备参数。

以下命令中的 `$runtimeRoot` 沿用 [Windows 安装](windows.md#部署文件与-windows-启动)，`wine_root` / `runtime_root` 沿用 [Wine 启动](wine.md#启动-windows-python)。

Windows x64：

```powershell
& "$runtimeRoot\python-x64\python.exe" app/dll_init.py app/sample.dll
```

Wine x64：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" app/dll_init.py app/sample.dll
```

EXE 同样使用 `run()`，默认从 PE 启动入口执行，main/WinMain 参数由 CRT 处理。Windows 的 ExitProcess 会直接结束承载 Python 进程，`run()` 不返回；运行时不会另建样本进程或另行配置命令行。调用后续 DLL 导出函数时，脚本仍需按其原型准备参数，再使用 `emu_start` 执行。完整参数及启动现场契约见 [runtime](../runtime/interfaces.md#定制接口)。

## 真实地址、内存枚举与异常边界

样本中的指针就是真实进程指针，已有数据缓冲区无需再次映射。`mem_regions` 只列出后端登记管理的样本内存范围。

仿真异常先按 Unicorn 的 hook 规则处理，未被消费的异常交给 Windows。后端为公开执行调用设置了[终结帧](../runtime/execution.md#终结帧与返回边界)，用于承接 Windows 已完成展开的异常。只有异常确实展开到该帧，并到达后端的异常返回位置时，本次执行调用才返回 `UC_ERR_EXCEPTION`，由 Python 抛出 `UcError`。未到达该边界时，Windows 的未处理异常流程可能直接终止进程。详见[事件处理](../runtime/execution.md#事件处理)、[平台约束](../exception.md#平台约束)及[平台范围](../README.md#平台范围)。

## 给 LLM 的使用提示词

<details>
<summary>展开可复制的简要使用说明</summary>

```text
请使用 WinUc 编写 Python 分析脚本。它用 Unicorn 仿真样本指令，将普通 Windows API 交给真实 Windows/Wine 执行。运行时使用与样本同位数的 Windows Python，x64/x86 分别选择 UC_MODE_64/UC_MODE_32。

from unicorn import Uc, UC_ARCH_X86, UC_MODE_64
uc = Uc(UC_ARCH_X86, UC_MODE_64, path="sample.dll")
info = uc.win_info

构造只装载样本并准备环境。调用 uc.run() 默认完成初始 TLS 和 PE 入口；run(tls=False) 跳过 TLS，run(entry=address) 指定实际入口地址。run 完整结束返回 True，主动取消返回 False，错误抛异常。任意目标函数由脚本设置参数并使用 emu_start；省略 path 时可自行写入机器码和数据。

目标函数地址为 info.image_base + rva。info.entry 是 PE 入口，info.tls_callbacks 包含初始 TLS 回调的实际地址。使用 info.sp 和 info.return_address 准备新的调用帧，按目标调用约定设置参数，然后执行 uc.emu_start(target, info.return_address)。

样本指针就是真实进程指针，已有缓冲区无需重复映射。使用 reg_read 和 mem_read 读取结果，通过 hooks 观察仿真执行。停止后继续同一次调用时，保留当前寄存器和栈，从当前 PC 继续，不重置为 info.sp。
```

</details>
