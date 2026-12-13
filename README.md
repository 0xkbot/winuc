# winuc

**WinUc 是在 [Unicorn Engine](https://github.com/unicorn-engine/unicorn) 基础上增加 Windows API 复用能力的封装，是 Python 分析脚本的统一使用入口。** 脚本通过 WinUc 使用 UC 的执行控制、寄存器、上下文（context）、内存和钩子（hooks）接口。UC 仿真 Windows x86/x64 样本指令，当前 Windows 或 Wine 环境执行普通系统 API；系统回调进入受管样本代码时，后端再将执行交回 UC。

项目只增加一个 Windows 初始化接口 `uc_win_init`，Python 对应的构造方法为 `WinUc(mode, path=None, base=0, cpu=None)`。初始化可以装载样本，但不执行入口、初始 TLS 回调或 DllMain。脚本通过同一个 WinUc 对象安排执行、停止、读取和修改状态，然后继续执行。需要适配的 Python 方法由 WinUc 以同名方法接管，底层负责衔接 UC 与 Windows。项目不以补齐 WinUc 与普通 Uc 的全部差异为目标。完整定位见[项目定位](docs/README.md#项目定位)。

脱壳策略、OEP 识别、导入恢复、内存 dump 与产物处理由仓库外的高层 Python 流程承担；winuc 提供这些流程需要的底层执行能力。

[构建部署与 Python 使用](ops.md) · [架构与模块设计](docs/README.md) · [协作规范](AGENTS.md)

## 给 LLM 的使用提示词

```text
WinUc 是 UC 的扩展，增加了外部模块复用的能力。仿真算法中的 Windows API 调用自动交给真实 Windows / Wine 执行，返回样本代码后继续仿真。它直接使用 Windows 地址空间，guest 指针即真实指针，已有内存无需另行映射到 UC。

from unicorn import WinUc, UC_MODE_32, UC_MODE_64
uc = WinUc(UC_MODE_64, path=str(CONTENT_DIR / file_path))
x86 使用 UC_MODE_32，Windows Python 与目标同位数。path 装载 EXE/DLL，省略时可运行脚本写入内存的代码。构造准备初始栈和返回地址，不执行样本；uc.win_info 提供实际基址 image_base、入口 entry、TLS callback 数组 tls_callbacks、初始栈 sp 和返回地址 return_address。

按算法需要安排初始 TLS callbacks、DLL 入口及目标例程，按目标 ABI 设置参数。内存接口直接作用于 Windows：mem_map 分配，mem_protect 改权，mem_read/mem_write 读写；mem_map_ptr 和 MMIO 不支持。

用 uc.emu_start(target, uc.win_info.return_address, timeout=timeout_us, count=0) 执行，target 为例程实际地址，其余分析操作沿用 UC。CODE/MEM hooks 和 count 只覆盖仿真执行；原生 API 阻塞期间，停止请求待控制返回后端后处理。未被用户 hook 消费的异常先交 Windows，公开实例最终未处理的异常返回 UC_ERR_EXCEPTION。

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
