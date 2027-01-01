---
name: winuc-usage
description: WinUc 安装与 Python 使用指南。适用于安装 Windows x86/x64 发行包或 wheel、装载 EXE 或 DLL、用 monitor_modules 监控依赖 DLL、按偏移调用函数、读写内存、暂停和继续执行，以及从传统 Unicorn 迁移脚本。
---

# 用 Python 运行 Windows 程序和函数

WinUc 让你用 Python 运行一个 Windows 程序、DLL 里的某个函数，或者几条自己写入的机器指令。你可以给函数传参，在某条指令执行前暂停，修改寄存器或内存，再从暂停处继续。

WinUc 使用 Unicorn（简称 UC）仿真指令。程序调用 Windows API 时，Windows 会在同一个 Python 进程中执行这些调用。例如，下面的第一个示例先计算 `7 + 11`，再调用 Windows 的 `GetCurrentProcessId` 取得当前进程号。

[定制接口速查](#winuc-定制接口速查) · [DLL 监控](#监控加载的-dll) · [默认入口](#默认入口与显式调用) · [判断执行结果](#如何判断执行结果) · [暂停后继续](#从-run-的暂停点继续)

**目标程序与 Python 共享内存和权限。** 目标写文件会影响真实文件，结束进程也会让 Python 一起退出。请在隔离环境中运行，每个独立任务启动一个 Python 进程。

## 安装说明

第一次使用，选方式一即可。已有自己的 Windows Python 环境时，可以选方式二。只有想让 Codex 在其他项目中也能调用本指南时，才需要单独安装 Skill。

### 方式一　解压 Windows 完整发行包

适用于 Windows 10 或 11 x64。完整包已带 32 位和 64 位 Python 3.12.10，两套都装好了 WinUc，无需另装 Python 或执行 `pip install`。

1. 下载 `WinUc-Windows-128MiB-Full-v4.zip`，将整个压缩包解压到可写目录。
2. 打开解压后的文件夹，进入能同时看到 `runtime`、`examples` 和 `wheels` 的那一层。下面用 `C:\WinUc` 代表这一层，执行时换成你的实际路径。
3. 在隔离环境中以管理员身份打开 PowerShell，运行自带示例。第一次运行不用准备 EXE 或 DLL。

```powershell
Set-Location 'C:\WinUc'
& .\runtime\python-x64\python-host.exe .\examples\basic.py
```

最后一行是 JSON。看到 `"arch": "x64"` 和 `"sum": 18`，说明 64 位宿主已完成加法。`pid` 是 Windows 返回的进程号，每次运行可能不同。

换成 32 位宿主可以运行同一个示例。

```powershell
& .\runtime\python-x86\python-host.exe .\examples\basic.py
```

运行自己的程序时，**按目标程序的位数选择宿主**。即使系统是 64 位，32 位 DLL 仍用 x86 宿主。

| 目标文件 | 运行脚本的程序 | Python 中的模式 |
|---|---|---|
| 64 位 EXE 或 DLL（PE32+） | `runtime\python-x64\python-host.exe` | `UC_MODE_64` |
| 32 位 EXE 或 DLL（PE32） | `runtime\python-x86\python-host.exe` | `UC_MODE_32` |

### 方式二　把 WinUc 安装到已有的 Windows Python

准备带 pip 的 Windows Python 和解压后的发行目录。下面的命令用到目录中的 `wheels`、`scripts\make-python-host.py` 和 `examples\basic.py`。如果只下载了一个 `.whl` 文件，还需要从完整包取得宿主生成脚本和示例。

WinUc 和上游 Unicorn 的包名都叫 `unicorn`。如果其他项目依赖上游版本，请选用独立的 Python 环境。将下面的 Python 路径换成实际安装位置，按目标位数执行对应的一组命令。

**64 位 Python 和 64 位目标**

```powershell
Set-Location 'C:\WinUc'
& 'C:\Python-x64\python.exe' -m pip install .\wheels\unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
& 'C:\Python-x64\python.exe' .\scripts\make-python-host.py 'C:\Python-x64\python.exe'
& 'C:\Python-x64\python-host.exe' .\examples\basic.py
```

**32 位 Python 和 32 位目标**

```powershell
Set-Location 'C:\WinUc'
& 'C:\Python-x86\python.exe' -m pip install .\wheels\unicorn-2.1.4+winuc.2-py3-none-win32.whl
& 'C:\Python-x86\python.exe' .\scripts\make-python-host.py 'C:\Python-x86\python.exe'
& 'C:\Python-x86\python-host.exe' .\examples\basic.py
```

wheel 已包含对应的 `unicorn.dll`。生成脚本在原 `python.exe` 旁创建专用的 `python-host.exe`，保留原解释器。安装完成后，用这个新生成的宿主运行后文的脚本，替换命令中的 `.\runtime\python-x64\python-host.exe` 或 x86 路径。

### 单独安装 Codex Skill

完整发行目录中的 `skills\SKILL.md` 可直接阅读。单独的 `winuc-usage-v4.zip` 只包含指南和技能配置，运行 Python 代码仍需按上面任一方式安装 WinUc。

要在另一个项目中使用这份指南，假设该项目在 `C:\MyProject`，在 PowerShell 中执行以下命令。

```powershell
Expand-Archive -LiteralPath 'C:\WinUc\winuc-usage-v4.zip' -DestinationPath 'C:\MyProject\.agents\skills'
```

如果单独下载了技能包，把 `-LiteralPath` 换成下载位置。解压后，技能入口位于 `C:\MyProject\.agents\skills\winuc-usage\SKILL.md`。在 Codex 中打开该项目，新建会话，输入 `$winuc-usage 如何运行第一个示例？`。

## WinUc 定制接口速查

以下行为适用于 Windows 或项目 Wine 中的 Windows Python，目标、Python 和 WinUc 位数要一致。沿用 `unicorn` 包的 `Uc`，在创建它的线程中操作。一个进程服务一个目标，每个真实线程只保留一个存活的实例。

| 你要做的事 | 入口 | 需要记住的区别 |
|---|---|---|
| 装载主映像 | `Uc(arch, mode, cpu=None, *, path=None, base=0, monitor_modules=None)` | 构造准备映像和栈。主映像入口留到执行时调用，依赖 DLL 可能已初始化 |
| 让附加 DLL 进入仿真 | [monitor_modules](#监控加载的-dll) | 在构造时传名称、路径或序列。只匹配目标实际新装载的 DLL |
| 取得装载结果 | `uc.win_info` | `image_base`、`entry`、`tls_callbacks` 使用本次装载的实际地址 |
| 新建一次函数调用 | `uc.run(entry=None, args=None, *, init=True, until=None, timeout=None)` | 非零 `entry` 用主映像 RVA。`until` 用 VA，`timeout` 用微秒。返回完成标志 |
| 直接执行或继续 | `uc.emu_start(begin, until, timeout=0, count=0)`、`uc.emu_stop()` | 使用当前寄存器和栈。正常返回 `None`。停止只作用于当前实例 |
| 请求系统分配内存 | `uc.mem_map_ptr(address, size, perms, ptr)`、`uc.mmio_map(address, size, read_cb=None, read_ud=None, write_cb=None, write_ud=None)` | 都返回实际 VA。前者忽略 `ptr`，后者忽略设备回调和用户数据 |
| 观察指令和访存 | `uc.hook_add(...)`、`uc.hook_del(handle)` | 只观察本实例的仿真执行，地址范围包含两端 |
| 保存或修改现场 | `uc.context_save()`、`uc.context_update(ctx)`、`uc.context_restore(ctx)` | 保存 CPU 状态，内存与真实 Windows 调用仍保持当前状态 |
| 释放实例 | `uc.close()` | 等实际使用者结束后调用，成功返回 `None`，关闭后不能继续 |

### 构造参数和 win_info

- `arch` 用 `UC_ARCH_X86`，`mode` 按宿主选 `UC_MODE_32` 或 `UC_MODE_64`。`cpu` 是可选 CPU 型号。签名中 `*` 后的参数必须按名称传入。
- `path` 接受字符串或路径对象，按构造时的当前目录解析。文件以 MZ 开头时走 PE 装载，失败不会按原始二进制重试。省略时只准备实例和栈。
- `base=0` 由系统选址。非零是首选 VA，最终地址读 `uc.win_info.image_base`。关闭后在同一进程重新构造同一 PE 会复用原映像和现有页面权限。

`info = uc.win_info` 在构造成功后即可读取，只描述主映像的初始装载结果。

| 字段 | 值 |
|---|---|
| `info.image_base` | 实际基址整数。未装载文件时为 0 |
| `info.entry` | PE 入口 VA 或原始二进制基址。PE 无入口或未装载文件时为 0。DLL 的 PE 入口可包含 CRT 启动代码 |
| `info.tls_callbacks` | 初始 TLS 回调 VA 的元组，无回调时为 `()`。构造后不会刷新。执行初始化时读取映像当时的回调数组 |

### 调用参数与时间预算

- `args=None` 让 EXE 入口收到 PEB 指针，DLL 入口收到模块基址、`DLL_PROCESS_ATTACH` 和本次临时 Windows CONTEXT，其它目标默认无参数。`args=()` 明确传零个参数。自动准备的 DLL 入口返回 FALSE 会抛出 `UcError(UC_ERR_MAP)`。在 `init=False` 下为 DLL 入口显式提供参数时，由脚本负责其参数和结果。
- 初始 TLS 回调依次收到模块基址、`DLL_PROCESS_ATTACH` 和空指针。自动准备的 DLL 入口在成功返回前若改写了临时 CONTEXT 中的启动入口，WinUc 先调用新入口，再执行后续显式目标。x86 的入口和参数字段分别为 EAX、EBX，x64 为 RCX、RDX。临时 CONTEXT 仅供本次启动使用。
- 普通 x64 调用按 Windows x64 约定传整数和指针。x86 的 cdecl/stdcall 参数按 32 位栈字排列，按值传入 64 位整数时低字在前。字符串、结构和数组应先写入内存，传实际地址并保留至使用结束。浮点、向量和特殊约定可手动准备现场后用 `emu_start`。
- `until` 只作用于目标调用，在指定 VA 的指令执行前停止。`timeout` 是目标执行与正常完成后等待已接入仿真的工作线程共用的微秒预算。例如 `5_000_000` 为 5 秒。前置初始化和改写启动入口后的自动续行不计入。两个参数各自用 `None` 或 `0` 表示不限制该项。

### 默认入口与显式调用

| 主映像 | `uc.run()` | `uc.run(init=False)` |
|---|---|---|
| EXE | 初始 TLS 回调 → PE 入口 | 直接调用 PE 入口 |
| DLL | 初始 TLS 回调 → DLL 入口，入口只调用一次 | 跳过前置步骤，仍以 DLL 的 PE 入口为目标 |
| 原始二进制 | 从实际基址执行 | 从实际基址执行 |
| 未传 `path` | 没有默认目标 | 没有默认目标 |

`entry=None` 与 `entry=0` 都选择默认行为。PE 没有入口时跳过该入口。没有目标也会在正常完成后进入受管工作线程等待。如果 DLL 已经初始化，调用其它函数时可同时指定非零 `entry` 和 `init=False`，避免重复初始化。例如函数 VA 为 `0x180001200`，主映像实际基址为 `0x180000000`，应传 `entry=0x1200`。同一地址作为暂停点时传 `until=0x180001200`。

显式非零 `entry` 选定一次独立目标调用，即使它指向 DLL 自身的 PE 入口。保留默认 `init=True` 时会先初始化再调用目标。显式 `args` 只传给目标，无法改变前置 TLS 回调或 DLL 初始化的参数。

### 如何判断执行结果

| 脚本观察到的结果 | 下一步 |
|---|---|
| `True` | 请求的执行与线程等待都完成。若有目标函数，按原型读取 EAX、RAX 或输出缓冲区。函数返回整数零也可以得到 `True` |
| `False`，已知在 `until` 或停止 hook 处暂停 | 当前调用仍在途中。解除会再次命中的停止条件，用 `emu_start` 从当前 PC 继续 |
| `False`，执行预算耗尽 | 先判断目标是否已经返回。原生调用可能在交回控制权前已经完成 |
| `False`，等待工作线程超时 | 目标已经结束，保留仍被工作线程使用的资源。无需从目标返回后的 PC 再次启动 |
| 抛出异常 | `UcError.errno` 给出 UC 错误码。Python hook 抛出的异常会传回脚本 |

在执行调用返回后可用 `from unicorn import UC_QUERY_TIMEOUT` 和 `bool(uc.query(UC_QUERY_TIMEOUT))` 查询有无超时。该值不区分目标执行和线程等待，也无法单独判断是否应继续。需要区分时，可在自己的停止 hook 中记录命中点，或结合程序的完成信号判断。

## 写一个自己的函数调用脚本

打开发行包里的 `examples\add64.py`，或者把下面的代码保存到这个位置。这里的 `uc` 是一个可以运行代码、读写寄存器和管理内存的 Python 对象。库的导入名是 `unicorn`，x86 和 x64 都使用 `UC_ARCH_X86`。

```python
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64
from unicorn.x86_const import UC_X86_REG_RAX

uc = Uc(UC_ARCH_X86, UC_MODE_64)
code = 0x30000000
uc.mem_map(code, 0x1000)  # 在指定地址分配一页
# 把第一个参数放进 RAX，加上第二个参数，然后返回
uc.mem_write(code, bytes.fromhex("48 89 c8 48 01 d0 c3"))
completed = uc.run(entry=code, args=(7, 11), init=False)
print(completed, uc.reg_read(UC_X86_REG_RAX))
uc.close()
```

```powershell
& .\runtime\python-x64\python-host.exe .\examples\add64.py
```

输出为 `True 18`。`True` 表示执行完成，`18` 才是函数放在返回寄存器 RAX 中的结果。把 `args=(7, 11)` 改为 `args=(20, 22)`，再次运行会得到 `True 42`。

这里没有装载文件，映像基址为 0，所以可以直接把代码地址传给 `entry`。装载文件后，`entry` 的写法见下一节。

## 运行自己的 EXE、DLL 或原始二进制

发行包里的 `examples\run_file.py` 从命令行读取文件路径，按所用 Python 的位数创建实例，先打印文件装载到了哪里，再启动执行。

```python
import struct
import sys
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64

mode = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
uc = Uc(UC_ARCH_X86, mode, path=sys.argv[1])
print("基址", hex(uc.win_info.image_base), "入口", hex(uc.win_info.entry), flush=True)
print("完成", uc.run())
uc.close()
```

假设你的 64 位程序位于 `C:\Demo\app.exe`，或你的 32 位库位于 `C:\Demo\math.dll`，分别用下面的命令运行。

```powershell
& .\runtime\python-x64\python-host.exe .\examples\run_file.py 'C:\Demo\app.exe'
& .\runtime\python-x86\python-host.exe .\examples\run_file.py 'C:\Demo\math.dll'
```

构造 `Uc(..., path=...)` 时装载文件并准备栈。Windows 可能在这时初始化依赖 DLL。目标自身的启动步骤等到 `uc.run()` 才执行。

| 文件类型 | 不指定入口时，`uc.run()` 做什么 |
|---|---|
| EXE | 先执行初始线程局部存储（TLS）回调，再运行程序入口。若程序直接退出进程，脚本可能来不及打印“完成” |
| DLL | 执行初始 TLS 回调和 DLL 入口，完成初始化。要调用库里的其他函数，还需指定该函数的位置 |
| 原始二进制 | 从文件在内存中的起始地址执行，文件内容须是与所选模式匹配的机器码 |

### 调用 DLL 里的某个函数

需要知道函数相对映像起点的偏移和参数类型。假设一个 64 位 DLL 的加法函数位于偏移 `0x1200`，接收两个整数，返回一个 64 位整数。将上面脚本的 `print("完成", uc.run())` 一行替换为下面这段，并使用 x64 宿主和你自己的 DLL。示例偏移只适用于这里假设的函数。

```python
from unicorn.x86_const import UC_X86_REG_RAX

completed = uc.run(entry=0x1200, args=(7, 11))
if completed:
    print(uc.reg_read(UC_X86_REG_RAX))
```

- **偏移（RVA）** 从映像起点算起。`run(entry=...)` 的非零入口填这个数。已知本次运行中的函数地址时，用 `函数地址 - uc.win_info.image_base` 算出偏移。
- **虚拟地址（VA）** 是程序在当前进程里实际使用的地址。若基址为 `0x180000000`，上例函数的 VA 就是 `0x180001200`。`uc.win_info.entry`、`until`、`emu_start`、内存读写和 hook 都使用 VA。
- **初始化** 默认随每次 `run` 执行。首次调用上例会先初始化 DLL。若初始化已经完成，再发起一次独立调用时可用 `uc.run(entry=0x1200, args=(3, 5), init=False)` 跳过前置初始化。
- **参数** 按函数声明传入。`args=None` 采用入口默认参数，`args=()` 明确表示无参。指针参数填内存地址。x86 函数按值接收 64 位整数时，需要把它拆成两个 32 位栈字。

### 监控加载的 DLL

要让 Unicorn 逐条执行目标程序加载的某个 DLL，在构造 `Uc` 时传入关键字参数 `monitor_modules`。例如，跟踪 `app.exe` 使用的任意同名 `plugin.dll`，以及指定目录中的 `helper.dll`，可这样写。

```python
from pathlib import Path
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64

app = Path(r"C:\Demo\app.exe")
uc = Uc(UC_ARCH_X86, UC_MODE_64, path=app,
        monitor_modules=["plugin.dll", app.parent / "helper.dll"])
print(uc.run())
uc.close()
```

**选中 DLL 会改变其执行方式。** Windows 仍负责查找文件、装载、初始化和卸载。WinUc 在执行进入选中映像的受管代码时交给当前线程的 Unicorn 仿真，因此该实例上的指令和访存 hook 可以观察这些代码。名单不会主动加载 DLL、改变 Windows 的搜索路径、自动安装 hook 或打印逐条指令。内置 Windows API 日志和干预有各自的覆盖范围，留空名单也保留这些功能。

| 传给 `monitor_modules` 的值 | 匹配范围 |
|---|---|
| 省略、`None`、`[]` 或 `()` | 清空后续装载的附加选择。主映像仍由 `path` 指定 |
| `"plugin.dll"` | 任意目录下短名相同的 DLL |
| `r".\plugin.dll"` 或 `Path("plugin.dll")` | 构造时进程当前目录下的文件。即使 `Path` 只含文件名，也按路径匹配 |
| `r"C:\Demo\plugin.dll"` | 只匹配这一完整路径 |
| `["a.dll", app.parent / "b.dll"]` | 序列中任意一项匹配即可。单个名称或路径也可直接传入 |

名称和完整路径都忽略大小写，按整项比较。若只想监控 EXE 旁边的 DLL，用 `app.resolve().parent / "plugin.dll"`。相对路径从 Python 进程的当前目录解析，和 EXE 所在目录可能不同。

**名单何时生效**

1. 每次构造 Windows 接管实例时，WinUc 在装载主映像前复制名单并替换进程内的上一次选择。修改原 Python 列表不会更新名单。本版只提供构造参数，没有运行期增删接口。
2. 构造时解析静态导入、执行中由目标调用 `LoadLibrary` 等操作触发的实际新装载，都可以命中。Python 自己用 `ctypes` 加载的 DLL 不参与这次选择。已经驻留的映像保持原来的执行方式，增加引用计数也不会重新匹配。
3. 命中后，WinUc 在 Windows 调用该 DLL 的 TLS 回调和 DllMain 前登记映像。静态依赖可能在 `Uc(...)` 返回前完成初始化，之后注册的 hook 看不到已经执行的指令。目标运行中才加载的 DLL，可以在 `run()` 前装好 hook 来观察初始化。主映像的前置初始化仍由 `run(init=...)` 控制。
4. 已接管的映像一直受管到 Windows 实际卸载。更换名单或关闭实例不会让该映像恢复为原生执行。再次装载时按当时的名单匹配。只选择供目标使用的 DLL，Python 和后端还要原生调用的代码应留在受管范围外。

**如何观察和调用**

- 名单作用于进程，Python hook 只作用于注册它的 `Uc`。工作线程的内部实例不继承这些 hook。普通原生 Windows API 内部的指令也不触发 CODE/MEM hook。
- `uc.win_info` 描述主映像。附加 DLL 内的指令 VA 等于该 DLL 本次实际基址加函数 RVA。将 VA 用于 hook。若用 `run` 发起独立调用，非零 `entry` 仍按 `函数 VA - uc.win_info.image_base` 计算。已受管代码应通过 Uc 执行，避免从 Python 用 `ctypes` 直接调用其导出。
- 需要指定 CPU 型号时用构造参数 `cpu`，因为静态导入可能已在构造期间触发 CPU 初始化。主 EXE 有静态 TLS 时，受管 DLL 仿真代码经 TEB 访问的固定 TLS 表只提供主 EXE 的槽位。

#### 用 hook 观察静态依赖里的函数

假设你自己的 `app.exe` 静态导入了短名唯一的 `plugin.dll`，而且主线程在启动后会调用 DLL 内 RVA 为 `0x1200` 的函数。将下面代码保存为 `examples/monitor_dll.py`。三个命令行参数依次是 EXE 路径、DLL 短名、实际函数 RVA。请替换成你程序中的值。

```powershell
& .\runtime\python-x64\python-host.exe .\examples\monitor_dll.py 'C:\Demo\app.exe' plugin.dll 0x1200
```

```python
import ctypes
import struct
import sys
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64, UC_HOOK_CODE

exe, dll, rva = sys.argv[1:]
mode = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
uc = Uc(UC_ARCH_X86, mode, path=exe, monitor_modules=dll)

# 这个例子使用 EXE 已静态导入、短名唯一的 DLL。
get_module = ctypes.WinDLL("kernel32").GetModuleHandleW
get_module.argtypes = (ctypes.c_wchar_p,)
get_module.restype = ctypes.c_void_p
target = get_module(dll) + int(rva, 0)

def on_entry(uc, address, size, user_data):
    print("命中", user_data, hex(address), flush=True)

hook = uc.hook_add(UC_HOOK_CODE, on_entry, dll, begin=target, end=target)
print("完成", uc.run())
uc.hook_del(hook)
uc.close()
```

这里用 `GetModuleHandleW` 读取已装载模块的实际基址，`c_void_p` 保留完整指针宽度。每次执行到该地址，会在指令执行前打印“命中”、DLL 名和本次 VA。函数只在构造期被调用时不会打印。若 DLL 要到运行中才装载，构造后还取不到基址，此时可在 `run` 前注册不限定地址的 CODE hook，在仿真开始后观察实际执行地址。

## 用 mem_map_ptr 分配缓冲区

当函数接收字符串或一段数据时，可以让 Windows 选择可用的内存地址。先运行发行包里的示例。

```powershell
& .\runtime\python-x64\python-host.exe .\examples\mem_map_ptr.py
```

第一行显示分配到的地址，随后依次输出 `b'hello'` 和 `b'Hello'`。下面是这个示例的完整用法。

```python
import struct
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64, UC_PROT_READ, UC_PROT_WRITE

mode = UC_MODE_64 if struct.calcsize("P") == 8 else UC_MODE_32
uc = Uc(UC_ARCH_X86, mode)
size = 0x1000
buf = uc.mem_map_ptr(0, size, UC_PROT_READ | UC_PROT_WRITE, 0)
print("VA =", hex(buf))

data = bytearray(b"hello")
uc.mem_write(buf, bytes(data))
uc.mem_write(buf, b"H")
print(bytes(data))                    # Python 中仍是 b'hello'
data[:] = uc.mem_read(buf, len(data))
print(bytes(data))                    # 读回后变为 b'Hello'

uc.mem_unmap(buf, size)
uc.close()
```

第一个 `0` 让 Windows 选址，`size` 是字节数，第三个参数指定读写权限，最后一个 `0` 是 WinUc 忽略的必传参数 `ptr`。即使指定了首选地址，也要使用实际返回的 `buf`。如果目标函数的参数是缓冲区指针和字节数，调用时传 `args=(buf, len(data))`。等函数和其他使用者都用完缓冲区后，再解除映射。

## 暂停、改寄存器、继续

```powershell
& .\runtime\python-x64\python-host.exe .\examples\pause_resume.py
```

这个脚本执行两条指令，先把寄存器 EAX 设为 1，再给它加 2。输出的五个数字分别对应以下操作。

| 输出 | 发生了什么 |
|---|---|
| `1` | 用 `count=1` 只执行第一条指令，保存此时的 CPU 状态 |
| `12` | 把 EAX 改为 10，继续执行加 2 |
| `3` | 恢复保存的 CPU 状态，从原来的 1 继续加 2 |
| `20` | 把 EAX 设为 20，在加法指令执行前用回调暂停 |
| `22` | 移除暂停回调，继续执行加法 |

如果只想在一条指令前停下，可以在已有的 x64 脚本里使用下面的片段。`begin_va`、`stop_va` 和 `end_va` 分别代表已准备好执行现场的起点、暂停点和结束地址。hook 是在指定事件发生时由 Unicorn 调用的 Python 函数。

```python
from unicorn import UC_HOOK_CODE
from unicorn.x86_const import UC_X86_REG_RIP

def pause(uc, address, size, user_data):
    uc.emu_stop()

hook = uc.hook_add(UC_HOOK_CODE, pause, begin=stop_va, end=stop_va)
uc.emu_start(begin_va, end_va)
uc.hook_del(hook)  # 继续时允许刚才停住的指令执行
uc.emu_start(uc.reg_read(UC_X86_REG_RIP), end_va)
```

等待回调和外层执行调用返回后再继续。普通 x86 代码用 EIP 读取当前指令地址。每个真实线程只保留一个存活的 `Uc`，在同一线程创建、执行、继续和关闭它。再次调用 `run` 会新建一次函数调用，继续原调用用 `emu_start`。

### 从 run 的暂停点继续

下面的函数先给 EAX 赋值 1，再加 2 并返回。将它保存为 `run_resume.py`，用 x86 或 x64 宿主执行。没有传 `path`，所以主映像基址为零，`entry=code` 可直接使用分配得到的地址。

```python
import struct
from unicorn import Uc, UC_ARCH_X86, UC_MODE_32, UC_MODE_64, UC_PROT_ALL
from unicorn.x86_const import UC_X86_REG_EAX, UC_X86_REG_EIP, UC_X86_REG_RIP

is64 = struct.calcsize("P") == 8
pc = UC_X86_REG_RIP if is64 else UC_X86_REG_EIP
uc = Uc(UC_ARCH_X86, UC_MODE_64 if is64 else UC_MODE_32)
code = uc.mem_map_ptr(0, 0x1000, UC_PROT_ALL, 0)
# mov eax, 1 / add eax, 2 / ret
uc.mem_write(code, bytes.fromhex("b8 01 00 00 00 83 c0 02 c3"))
done = uc.run(entry=code, args=(), init=False, until=code + 5)
print(done, uc.reg_read(UC_X86_REG_EAX))
uc.reg_write(UC_X86_REG_EAX, 10)
uc.emu_start(uc.reg_read(pc), 0)
print(uc.reg_read(UC_X86_REG_EAX))
uc.mem_unmap(code, 0x1000)
uc.close()
```

第一行输出 `False 1`，此时加法指令尚未执行。修改 EAX 后用 `emu_start` 沿用原栈和返回地址，第二行输出 `12`。这个例子只设置了一个已知暂停点。一般脚本不能把所有 `False` 都当成暂停。再次调用 `run` 会建立新的调用帧。

## 内存、CPU 和执行控制

### 选址与内存访问

| 调用 | 成功结果和使用条件 |
|---|---|
| `uc.mem_map(address, size, perms=UC_PROT_ALL)` | 指定可用的页对齐地址和长度，成功返回 `None`。地址为 0 时抛出 `UcError(UC_ERR_MAP)` |
| `uc.mem_map_ptr(0, size, perms, 0)` | 分配独立内存，返回实际地址。非零首选地址无法使用时由系统另选。原 Python 缓冲区和映射间需显式复制 |
| `uc.mmio_map(0, size)` | 同样允许系统选址，返回普通可读写内存。不会调用传入的读写回调 |
| `uc.mem_read(va, size)`、`uc.mem_write(va, data)` | 按字节读出 `bytearray` 或写入 `bytes`。脚本可访问受页面权限限制的内容，仿真指令仍遵循页面权限 |
| `uc.mem_protect(va, size, perms)`、`uc.mem_unmap(va, size)` | 按页改权或撤销提交。解除映射会移除登记，实例保留该地址范围的预留并可重新提交 |
| `uc.mem_regions()` | 首次迭代取得快照，按地址升序返回 `(begin, end, perms)`。长度为 `end - begin + 1`，变更后要重新枚举 |

`mem_regions()` 只列已登记的样本范围。当前逻辑模式为 x86 时只列低于 4 GiB 的部分，AMD64 时包含高地址。切回 x86 后高地址登记仍保留，显式读写使用完整地址。

### 只需要一块普通读写内存

已有 `uc` 时可用下面的写法。接管实例的 `mmio_map` 会忽略传入的设备回调。需要观察仿真指令访问这块内存时，用 `UC_HOOK_MEM_READ` 或 `UC_HOOK_MEM_WRITE`，将范围设为 `addr` 到 `addr + 0xFFF`。Python 直接调用 `mem_read` 和 `mem_write` 不会触发这些指令访存 hook。

```python
addr = uc.mmio_map(0, 0x1000)
uc.mem_write(addr, b"hello")
print(bytes(uc.mem_read(addr, 5)))  # b'hello'
uc.mem_unmap(addr, 0x1000)
```

### CPU 状态和缓存

- `uc.query(UC_QUERY_MODE)` 与 `uc.ctl_get_mode()` 返回创建模式。PE32 可以按 CS 在同一实例内改变仿真位数。需要完整地址时用 RIP 和 RSP，读取 64 位寄存器本身不会切换模式。
- `reg_read(id)`、`reg_write(id, value)` 和批量方法也可用于 `ctx = uc.context_save()` 得到的离线快照。批量读取传 ID 序列，返回元组。批量写入传 `(id, value)` 序列。修改快照后用 `uc.context_restore(ctx)` 应用，`uc.context_update(ctx)` 则用当前 CPU 覆盖快照。
- `uc.ctl_set_cpu_model(model)` 和 `uc.ctl_set_tcg_buffer_size(size)` 都要在首次 CPU 初始化前调用。翻译缓冲区容量按字节指定，传 0 使用默认值。`uc.ctl_get_tcg_buffer_size()` 本身会触发初始化。选中静态依赖时，构造返回可能已经晚于这个时点。
- `uc.mem_write` 会使受影响的指令翻译失效。若 Python 通过原生指针改写代码，用 `uc.ctl_remove_cache(lbound, ubound)` 清除相关范围，或用 `uc.ctl_flush_tb()` 清除全部翻译。

### 停止与异常

`emu_start` 的 `begin` 和 `until` 都用 VA。`until=0` 取消单一地址限制。调用 `uc.ctl_exits_enabled(True)` 后由 `uc.ctl_set_exits([...])` 设置的出口列表控制地址停止。`run` 使用自己的 `until`，返回后恢复原多出口设置。`count` 只计本实例的仿真指令，`timeout` 按微秒计入原生调用时间，两者传 0 各自不限。Windows 调用阻塞时，停止请求要等控制权交回后才能生效。

`uc.hook_add(htype, callback, user_data=None, begin=1, end=0, aux1=0, aux2=0)` 返回句柄，默认覆盖全部地址。CODE 回调接收 `(uc, address, size, user_data)`，普通 MEM 回调接收 `(uc, access, address, size, value, user_data)`。回调中可读写现场或请求停止，等回调和外层执行都返回后再启动执行。

未被 Unicorn hook 消费的仿真故障由 Windows 分派。若系统未处理回调把故障现场交回 Python，脚本会收到 `UcError(UC_ERR_EXCEPTION)`，这时可以读取寄存器和内存。通知不保证调用已展开或可以继续。目标终止进程时 Python 也可能直接结束。`close()` 不会取消在途调用或终止工作线程，等调用、回调和线程用完相关资源再释放。

## 从传统 Unicorn 迁移

原有的寄存器读写、hook 注册和手动执行方式可以沿用。下面比较上游 Unicorn 2.1.4 和 WinUc 在 Windows 上的 Python 接口。

| 操作 | 传统 UC | WinUc |
|---|---|---|
| 加载程序 | 脚本或外部加载器安排映射、导入和重定位 | 用 `path` 装载，从 `win_info` 读取实际基址、入口和初始 TLS 回调 |
| 调用函数 | 手动准备参数寄存器、栈和返回地址 | `run` 按 Windows 调用约定准备整数与指针参数。浮点、向量和特殊约定可自行准备现场后用 `emu_start` |
| 系统调用和异常 | 脚本或框架提供所需系统行为 | Windows 执行原生调用，部分受监控 API 有内置干预。未被 UC hook 消费的仿真故障交给 Windows 分派 |
| 指令跟踪 | hook 观察引擎仿真的指令和访存 | 原生 API 内部不触发 CODE/MEM hook，也不计入 `count`。返回仿真代码后继续触发 |
| `mem_map` | 映射仿真地址空间 | 在当前进程指定地址分配，地址须可用，传 0 会报 `UC_ERR_MAP` |
| `mem_map_ptr` | 映射现有宿主缓冲区 | 分配独立内存并返回实际地址，数据要显式写入和读回 |
| `mmio_map` | 读写时调用设备回调 | 分配普通读写内存并返回实际地址，忽略设备回调和用户数据 |
| 实例和线程 | 同一线程可持有多个引擎 | 每个真实线程一个存活实例。停止当前实例时，其他线程仍能运行 |

例如，用传统 UC 运行前面的 x64 加法函数时，保留 `add64.py` 中从导入到 `mem_write` 的部分，将后续代码替换成下面几行。这里手动预留 32 字节参数区，写入返回地址，再把两个整数放进 RCX 和 RDX。执行到返回地址时停止，输出 `18`。

```python
from unicorn.x86_const import UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RSP

stack = 0x31000000
uc.mem_map(stack, 0x1000)
rsp = stack + 0x1000 - 0x28
stop = code + 7
uc.mem_write(rsp, stop.to_bytes(8, "little"))
uc.reg_write(UC_X86_REG_RSP, rsp)
uc.reg_write(UC_X86_REG_RCX, 7)
uc.reg_write(UC_X86_REG_RDX, 11)
uc.emu_start(code, stop)
print(uc.reg_read(UC_X86_REG_RAX))
```

## 常见问题

**为什么没有 `run` 或 `win_info`？** 先用发行包中的 `python-host.exe` 运行脚本。直接执行 `pip install unicorn` 安装的是上游包。使用自己的 Python 时，按[安装说明](#安装说明)中的方式二安装带 `+winuc` 的 wheel。

**Linux 可以直接运行吗？** Linux 原生 Python 使用原始 Unicorn。Windows 功能需要通过项目修补的 Wine 12.0-rc2 启动配套的 Windows Python。Windows 发行包不含 Wine，已有环境的启动步骤见 `docs/guide.md` 的「Wine 构建与运行」。

**为什么 `run` 返回 `False`？** 到达 `until` 指定地址、主动暂停、执行超时或等待工作线程超时都会得到 `False`。只有仍在执行途中的调用才需要从当前指令继续。若只是等待线程超时，目标已经返回，可以读取函数结果。

**为什么到时间还没停？** `timeout` 单位为微秒，`5_000_000` 表示 5 秒。目标执行和工作线程等待共用预算，前置初始化不计入。原生 API 阻塞时，停止请求要等控制权回到 WinUc 才能处理。

**到哪里看日志？** 在首次创建实例时的工作目录下打开 `trace`。每个线程的日志名为 `<进程号>-<线程号>.log`。带签名的受监控 API 在实际返回后记录参数和结果。后端故障记录在 `runtime-fault.log`。

**恢复快照能回退文件和内存吗？** `context_save()` 保存 CPU 状态，恢复时不会撤销内存写入、文件操作或 Windows 对象的变化。

**为什么执行 64 位指令时仍然查到 32 位？** 32 位程序可以在同一个 `Uc` 中切换到 AMD64 指令。`query(UC_QUERY_MODE)` 返回创建实例时的模式。需要完整地址时读取 RIP、RSP。

寄存器格式、DLL 启动现场与错误边界详见发行目录的 `docs/python.md`，平台限制见 `docs/known-issues.md`。
