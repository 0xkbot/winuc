# winuc

**WinUc 是对 [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 的封装，增加了 Windows API 复用能力，为 Python 分析脚本提供统一的使用入口。** 脚本通过 WinUc 使用 UC 的执行控制、寄存器、上下文（context）、内存和钩子（hooks）接口。UC 仿真 Windows x86/x64 样本指令，当前 Windows 或 Wine 环境执行普通系统 API；系统回调进入受管样本代码时，后端再将执行交回 UC。

项目只增加一个 Windows 初始化接口 `uc_win_init`，Python 对应的构造方法为 `WinUc(mode, path=None, base=0, cpu=None)`。初始化可以装载样本，但不执行入口、初始 TLS 回调或 DllMain。脚本通过同一个 WinUc 对象安排执行、停止、读取和修改状态，然后继续执行。需要适配的 Python 方法由 WinUc 以同名方法接管，底层负责衔接 UC 与 Windows。项目不以补齐 WinUc 与普通 Uc 的全部差异为目标。完整定位见[项目定位](docs/README.md#项目定位)。

脱壳策略、OEP 识别、导入恢复、内存 dump 与产物处理由仓库外的高层 Python 流程承担；winuc 提供这些流程需要的底层执行能力。

[构建部署与 Python 使用](ops.md) · [架构与模块设计](docs/README.md) · [协作规范](AGENTS.md)

## 给 LLM 的使用提示词

```text
WinUc 是 UC 的扩展，增加了外部模块复用的能力。仿真算法中的 Windows API 调用自动交给真实 Windows / Wine 执行，返回样本代码后继续仿真。它直接使用 Windows 地址空间，guest 指针即真实指针，已有内存无需另行映射到 UC。

from unicorn import WinUc, UC_MODE_32, UC_MODE_64
uc = WinUc(UC_MODE_64, path="sample.dll")
info = uc.win_info
x86 使用 UC_MODE_32，Windows Python 与目标同位数。path 是目标 EXE/DLL 的路径，省略时可运行脚本写入内存的代码。构造完成装载并准备初始栈和返回地址，不执行样本。

win_info 是 WinUc 构造时根据底层 uc_win_init 输出生成的初始化结果对象，脚本通过 uc.win_info 取得，无需自行创建。字段通过 info.entry 这样的属性访问，地址以 Python 整数表示：
- info.image_base：样本实际装载基址。将 RVA 转成实际地址时使用 info.image_base + rva。
- info.entry：PE 入口的实际地址，可直接作为 emu_start 的 begin。DLL 的此入口包含 CRT 初始化，不是脚本要分析的任意导出函数。
- info.tls_callbacks：初始 TLS callback 函数实际地址的元组，无回调时为 ()。直接用 for callback in info.tls_callbacks 遍历，每个 callback 可作为 emu_start 的 begin，无需 mem_read 或再加 image_base。
- info.sp：构造准备的 guest 栈初始指针。新独立函数调用直接复用这份栈，设置 RSP/ESP 并重写返回地址，无需另用 mem_map 分配调用栈；Windows API 复用与异常处理沿构造准备的栈环境执行。
- info.return_address：初始调用帧中已写入的返回地址，可作为 emu_start 的 until，使例程返回到这里时停止仿真。
未传 path 时，image_base 和 entry 为 0，tls_callbacks 为 ()。win_info 保存初始化结果，包括构造时提取的回调地址，不随执行更新；读取当前 PC/SP 等 CPU 状态应使用 reg_read。

按算法需要安排初始 TLS callbacks、DLL 入口及目标例程，按目标 ABI 设置参数。内存接口直接作用于 Windows：mem_map 分配，mem_protect 改权，mem_read/mem_write 读写；mem_map_ptr 和 MMIO 不支持。

Shellcode / 原始机器码使用 WinUc(UC_MODE_64) 或 WinUc(UC_MODE_32)，不传 path。此时不经 PE 装载，不处理 PE 重定位、导入表，也没有初始 TLS callbacks 或 DLL 入口可调用；代码需要的地址和数据由脚本或代码自身准备。win_info.sp 和 return_address 仍可用，但执行起点由脚本指定，不能使用为 0 的 win_info.entry。

代码区用 mem_map 分配并赋予 UC_PROT_EXEC，或对已有代码区用 mem_protect 设置含 UC_PROT_EXEC 的权限，使后端将其作为样本代码仿真。mem_map 的地址是真实进程地址，需选择本进程可分配的范围，不能将普通 UC 的虚拟地址当作独立地址空间使用。已有数据缓冲区可直接使用真实指针，无需重复映射。

以下是完整的 x64 原始机器码调用示例；约定 0x30000000 是本进程可分配的地址。代码按 Windows x64 ABI 接收两个整数，以 ret 返回，结果为 18：
from unicorn import WinUc, UC_MODE_64, UC_PROT_READ, UC_PROT_WRITE, UC_PROT_EXEC
from unicorn.x86_const import UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RSP
uc = WinUc(UC_MODE_64)
info = uc.win_info
code_address = 0x30000000
uc.mem_map(code_address, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
uc.mem_write(code_address, bytes.fromhex("48 89 c8 48 01 d0 c3"))  # mov rax,rcx; add rax,rdx; ret
uc.mem_protect(code_address, 0x1000, UC_PROT_READ | UC_PROT_EXEC)
uc.reg_write(UC_X86_REG_RSP, info.sp)
uc.mem_write(info.sp, info.return_address.to_bytes(8, "little"))
uc.reg_write(UC_X86_REG_RCX, 7)
uc.reg_write(UC_X86_REG_RDX, 11)
uc.emu_start(code_address, info.return_address)
print(uc.reg_read(UC_X86_REG_RAX))

构造提供的 x64 初始栈已满足函数入口对齐并留有 shadow space。x86 的参数和返回值按目标调用约定设置，例如 stdcall 的参数从 info.sp + 4 起写入，返回值读 EAX。上例针对能够按函数 ABI 返回的代码；不以 ret 返回的代码需按其控制流指定 until 或通过 hook/emu_stop 停止。

实例沿 Python 绑定原有的 finalizer 释放底层资源，没有额外的 close() 方法；一次 emu_start 返回不会释放实例。

用 uc.emu_start(target, info.return_address, timeout=0, count=0) 执行，target 为按上述方式取得的入口、callback 或目标函数实际地址；timeout 单位为微秒，0 表示不设置超时，count=0 表示不限制仿真指令数。每次准备新的独立函数调用时，按目标 ABI 设置参数、SP 和栈上的返回地址；info.sp 和 info.return_address 可用于重建初始调用帧。停止后接续同一次调用时，保留当前寄存器和栈，以 reg_read 取得当前 PC 作为 begin，不重置为 info.sp。其余分析操作沿用 UC。CODE/MEM hooks 和 count 只覆盖仿真执行；原生 API 阻塞期间，停止请求待控制返回后端后处理。未被用户 hook 消费的异常先交 Windows，公开实例最终未处理的异常返回 UC_ERR_EXCEPTION。

重复分析时，context_restore 只恢复 CPU，不回滚真实内存、Windows 对象或原生调用帧；mem_unmap 只撤提交，地址保留至实例关闭，同一实例可重新提交；mem_regions 只列出样本受管范围。
```

## 能力概览

- **系统 API 与回调**：在同一真实线程上切换仿真执行与原生执行。普通 API、资源、调度、TLS/FLS 和异常分派使用 Windows 原有机制。
- **执行与分析**：Python 脚本通过 WinUc 使用 UC 的执行控制、寄存器、context、内存和 hooks 接口。底层继续使用 Unicorn C 接口，用户 hook 观察样本仿真执行的指令和访存。
- **PE 样本装载**：装载 EXE / DLL，并处理重定位、导入和静态 TLS。脚本通过 `emu_start` 安排 EXE 和 DLL 的执行顺序，并指定要执行的 DLL 例程。详见 [loader](docs/loader.md)。
- **内置分析支持**：记录格式化 API 参数和干预行为，提供内存、线程控制、反调试、时间与硬件画像策略，覆盖 WMI、DXGI 和传感器等接口。详见 [handler 索引](docs/README.md#handler-索引)。

## 运行环境

后端与原生目标在同一进程中运行，位数也相同，因此 guest 地址就是真实进程地址。普通装载、资源、TLS/FLS、调度和异常分派使用 Windows 原有机制。

支持的平台为 Windows 10+ x64、Windows WoW64 x86、Wine x64 和 Wine 11 新 WoW64 x86；x86 接管只面向 WoW64。HOST 和 GUEST 使用独立的栈，通过系统 CONTEXT 切换现场。函数返回和异常展开沿真实 Windows 调用帧进行。职责与状态归属见[执行边界](docs/README.md#执行边界)。

项目部署在隔离的 Wine 环境中。结束任务或重新运行样本时，关闭该环境中的全部 Wine 进程。接管实例对宿主的要求见[平台约束](docs/exception.md#平台约束)。Wine 11 原发行版在新 WoW64 下存在 x87 现场安装和异常分派中的易失 XMM 现场限制，详见[系统现场限制](docs/exception.md#wine-11-新-wow64-的现场限制)；下述隔离构建包含相应修复。

## 构建与 Python 绑定

完整操作说明见 [ops：构建、部署与 Python 使用](ops.md)，包括[编译模式与关键选项](ops.md#编译模式与关键选项)、构建依赖、部署文件、Windows/Wine 启动、x86 Python 宿主和 Python 调用示例。

仓库保存后端源码（`src/backend/`，[目录布局](docs/README.md#源码目录)）、设计文档和 [Unicorn 补丁](patches)。Unicorn 固定为 **2.1.4**。`scripts/fetch-unicorn.ps1` 将其源码及原有 Python 绑定克隆到 `src/third_party/unicorn/`，再按顺序应用四份补丁；克隆的源码不纳入本仓库版本管理。补丁的作用与状态见 [emu](docs/runtime.md#emu)。

构建入口为 `scripts/build.ps1 -Arch x64|x86`。`scripts/package-python.ps1` 先调用该入口，再将 Python 绑定和对应 DLL 打成 `dist` 下的 Windows wheel。包名保留 `unicorn`，本项目分发版本为 `2.1.4+winuc.1`；使用对应位数的 Windows Python 通过 pip 安装后，仍以 `from unicorn import WinUc` 导入，无需配置绑定或 DLL 路径。完整安装命令见 [ops](ops.md#构建-python-wheel)，接口方法与参数见 [Python 绑定](docs/runtime.md#python-绑定)。

新检出后，先执行 `powershell -File scripts/fetch-unicorn.ps1`。该脚本直接克隆指定 tag 并按顺序应用补丁，不判断已有源码的版本或补丁状态；已有克隆由调用方管理更新。

构建参数 `-LLVMDir` 指定同一套 clang-cl 和 libclang 的安装目录，默认值为 `build\llvm`。`-VCVars` 指定 MSVC 环境脚本，默认值为 `C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat`。

PowerShell 脚本保存为带 BOM 的 UTF-8，使 Windows PowerShell 5.1 按 UTF-8 解析其中的中文；无 BOM 时该引擎使用系统 ANSI 代码页，见 [Microsoft 编码说明](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_character_encoding#the-byte-order-mark)。

### Wine 隔离构建

`scripts/fetch-wine.sh` 将 Wine 11.0 发布源码展开到 `src/third_party/wine/`，然后应用现场修复补丁。已有源码由调用方管理更新。脚本默认从 WineHQ 获取源码，也可通过 `WINE_SOURCE_URL` 指定同一发布包的镜像地址。

`scripts/build-wine.sh [源码目录 [工作目录 [基础运行目录]]]` 编译修改后的 `ntdll.so` 和 `wow64.dll`。脚本先从同一 Wine 11.0 发行复制 bin、share、x64 Unix 组件及两种位数的 PE 组件到隔离目录，再将这两个修改后的组件安装进去。

基础目录默认为 `/opt/wine-stable`，输出目录默认为 `build/wine-context/install/`。x64 和新 WoW64 PE32 共用该运行目录，Unix 端统一使用 x64。构建期间不得使用输出目录运行 Wine。Linux 构建机需要具备 Wine 的构建依赖，以及两种目标的 PE 编译器和链接器；配置、构建和安装中的实际失败直接返回。

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

修复范围及系统交接契约见 [Wine 现场修复](docs/exception.md#wine-11-新-wow64-现场修复)。
