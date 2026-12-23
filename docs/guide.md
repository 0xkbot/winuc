# 构建、部署与运行指南

本文按运行环境、源码构建、Windows/Wine 安装、日志和 Docker 部署说明完整操作流程。已有 wheel 时可直接进入安装步骤；Python 方法与完整脚本集中在 [Python 接口与示例](python.md)。

各构建命令从仓库根目录执行，运行命令使用本页设置的部署目录。部署中的 `app/basic.py` 和 `app/dll_init.py` 分别使用 Python 文档的[停止修改示例](python.md#示例停止修改与继续)和 [DLL 初始化示例](python.md#示例tls-与-dll-初始化)。

[运行环境](#运行环境) · [构建打包](#构建-dll-与-python-wheel) · [Windows 安装](#windows-安装) · [Wine](#wine-构建与运行) · [日志与归档](#日志与跨进程写入归档) · [Docker](#docker-部署约定)

## 运行环境

执行控制只作用于当前 `Uc`：`emu_stop`、执行限制或 `run` 返回不自动挂起其它真实线程，继续执行也不更改它们的状态。其它线程按 Windows 调度，样本及分析脚本负责共享数据和 Windows 对象的同步；显式 SuspendThread/ResumeThread 的挂起计数和实际结果仍按原 API 执行，目标 HOST CONTEXT 由 [thread handler](modules/L2-runtime/handler/thread.md#线程职责) 在暂停后保存到目标 context 的唯一 HOST 槽、恢复前从同一槽还原，交接覆盖硬件调试组。Get/SetContext 的调用时机、同步及使用由样本负责，包括目标正在执行原生 Windows 调用的情况。

Unicorn 固定为 **2.1.4**。构建得到的后端是 Windows DLL，在 Windows 或 Wine 中，由与它同位数的 Windows Python 加载。后端普通结构和指针使用承载 ABI 的原生布局，PE32 为32位指针，原生 x64 为64位；GUEST 地址及 CPU 寄存器数值独立保留真实宽度，外部系统调用与回调在实际调用位置采用对应 ABI。

| 目标 | Python 宿主 | 后端产物 | 初始化模式 |
|---|---|---|---|
| Windows / Wine x64 | x64 Windows Python | x64 `unicorn.dll` | `UC_MODE_64` |
| Windows WoW64 / Wine 新 WoW64 x86 | x86 Windows `python-host.exe` | x86 `unicorn.dll` | `UC_MODE_32` |

x86 Python 宿主按 [Windows 安装指南](#x86-python-宿主)生成。宿主在 DEP、异常分派和 CET 方面的要求见[平台约束](modules/L2-runtime/exception.md#平台约束)。Wine 环境使用项目固定提交构建的修补版 12.0-rc2，具体提交及补丁见 [Wine 构建与部署](#wine-构建与运行)。x64 和新 WoW64 x86 任务使用同一套 Wine 安装目录；其中的 Unix 组件为 x64，Windows 组件同时包含两种位数。

运行机需要所构建 DLL 使用的 Visual C++ Runtime 和 UCRT，按目标位数部署。版本要求见 [Microsoft Visual C++ Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170)。

## 构建 DLL 与 Python wheel

```mermaid
flowchart LR
    TOOL["构建机工具与 Windows Python"] --> FETCH["首次检出：fetch-unicorn.ps1<br/>获取并应用补丁"]
    FETCH --> BUILD["build.ps1 -Arch x64 / x86<br/>生成对应位数 unicorn.dll"]
    BUILD --> PACKAGE["package-python.ps1<br/>构建 wheel → dist"]
    PACKAGE --> INSTALL["同位数 Windows Python 安装 wheel"]
```

### 构建环境

| 构建依赖 | 用途与约束 |
|---|---|
| Git、CMake ≥3.20、Ninja、Windows PowerShell | 获取、配置与执行构建 |
| MSVC x64/x86 工具、MASM、Windows SDK | 两种目标位数的编译、汇编与链接 |
| 同一套 LLVM 的 `bin/clang-cl.exe` / `bin/libclang.dll` | 签名生成器由 64 位 PowerShell 加载 x64 libclang，目标位数由构建参数选择 |
| 带 pip 的 Windows Python | 构建和安装 wheel；运行时保留完整目录，嵌入式发行按 [Windows 安装](#嵌入式-python)配置 `._pth` |

### Windows 构建

后端自有 C 源码按 GNU C11 编译，GNU 汇编片段使用 AT&T 语法。CMake 对线程 handler 另外启用 Clang 前端的异步异常语义，使外部 CONTEXT 的实际访存故障落入其局部 SEH；完整行为归 [线程异常边界](modules/L2-runtime/handler/thread.md#失败边界)。

以下 PowerShell 命令均从仓库根目录执行。将 `LLVMDir` 和 `VCVars` 的值替换为构建机上的实际安装路径。

新检出后，先获取 Unicorn 源码并应用补丁：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/fetch-unicorn.ps1
```

该脚本直接克隆源码并应用补丁。已有 `src/third_party/unicorn` 时，由调用方管理源码更新，不重复执行该命令。

分别构建两种位数：

```powershell
$llvmDir = 'C:\tools\llvm'
$vcVars = 'C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'

powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 `
    -Arch x64 -LLVMDir $llvmDir -VCVars $vcVars
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 `
    -Arch x86 -LLVMDir $llvmDir -VCVars $vcVars
```

动态库输出分别为：

```text
build/x64/src/third_party/unicorn/unicorn.dll
build/x86/src/third_party/unicorn/unicorn.dll
```

#### 构建 Python wheel

使用带 pip 的 Windows Python 安装打包工具：

```powershell
python -m pip install build "setuptools>=77.0.3"
```

打包入口先调用现有 Windows 构建，再将应用集成补丁后的 Python 绑定和对应位数的 DLL 打成 wheel。打包使用上述解释器已安装的工具，不另建隔离构建环境。`-Python` 指定该构建解释器，两种目标位数均可由它打包：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/package-python.ps1 `
    -Arch x64 -Python python -LLVMDir $llvmDir -VCVars $vcVars
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/package-python.ps1 `
    -Arch x86 -Python python -LLVMDir $llvmDir -VCVars $vcVars
```

wheel 输出到仓库根目录的 `dist`：

```text
unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
unicorn-2.1.4+winuc.2-py3-none-win32.whl
```

分发名和导入包名均保留 `unicorn`。`2.1.4+winuc.2` 是本项目分发版本，底层 Unicorn API 版本仍为 2.1.4。wheel 包含完整 Python 绑定、对应位数的 `unicorn/lib/unicorn.dll` 以及上游许可文件；通过绑定现有的包内查找路径加载 DLL。标签采用 [wheel 平台标签](https://packaging.python.org/en/latest/specifications/platform-compatibility-tags/)，分发版本采用[本地版本标识](https://packaging.python.org/en/latest/specifications/version-specifiers/#local-version-identifiers)，供离线安装或内部包源使用。

安装 wheel 不需要 MSVC、LLVM 或源代码，也不需要设置 `PYTHONPATH`、`LIBUNICORN_PATH`。Python 接口和执行控制方式不随安装形式变化。

### WoW64 AMD64 对象与固定 ABI 边界

PE32 构建额外以 AMD64 目标、`WINUC_WOW64_NATIVE=1` 编译所属模块的原 C/汇编文件。原生 x64 构建继续编译同一文件；AMD64 内部调用直接连接同 ABI 实现。`build.ps1 -UnicornSourceDir <目录>`（CMake 的 `UC_WIN_UNICORN_SOURCE_DIR`）指定由本分支补丁准备的独立 Unicorn 源树，输出目录仍由本次 CMake 构建持有。

`scripts/pack-native-object.py` 将实际 AMD64 COFF 对象承载到 PE32 链接：保留节、符号辅助记录、`.pdata/.xdata`、实际重定位及编译器 `INCLUDE` 符号引用，转换完整地址、RVA 和 REL32 位移。AMD64 外部符号统一连接 PE32 的 `winuc_amd64_` 名称；由原模块持有的共享字节标号通过 `--shared` 显式连接原符号。文件私有符号保留文件作用域。编译器的复制、清零、栈探测和 SEH 依赖同样连接 AMD64 实现或原生 ntdll 入口；不得连接 PE32 CRT/IAT。

`runtime/wow64/abi.inc` 只提供本次真实调用帧所需的模式转移及 AMD64 调用帧宏；每个固定入口逐原型安排参数、对齐、shadow space、返回值与 x86 非易失寄存器。固定入口命名为 `wow64_<实际操作>`；对应 AMD64 实现使用原模块函数，承载符号为 `winuc_amd64_<原函数>`。入口不接受任意目标或参数包，不采集/安装线程现场，也不另配栈。context 的显式 HOST/GUEST 保存恢复保持原职责。

AMD64 `.pdata` 承载为排序子节 `.w64p$M`，保留其中对代码和 `.xdata` 的 RVA 引用；`.w64p$A/$Z` 交付实际函数表起止。编译器 `@feat.00` 保留原符号和其他位；承载对象没有 x86 SEH handler，因此转换为 i386 时设置该事实对应的兼容位。这只描述本次转换的 AMD64 对象，不改写外部 SDK 库的能力元数据。

原生对象展开表在代码投入使用前由原初始化流程通过原生 `RtlAddFunctionTable` 登记，基址为承载映像基址，RVA 由链接器决定。代码、`.pdata/.xdata` 和登记的使用期覆盖实际原生消费者。各模块在自身初始化取得实际原生 ntdll 依赖，不另设 `wow64_init`。

### 工具路径与脚本编码

构建脚本通过 `-LLVMDir` 指定 LLVM 安装目录，默认使用 `build\llvm`；通过 `-VCVars` 指定 MSVC 环境脚本，默认使用 `C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat`。这两个参数应按构建机的实际路径设置。编译选项见[编译模式与关键选项](#编译模式与关键选项)。

PowerShell 脚本保存为带 BOM 的 UTF-8，使 Windows PowerShell 5.1 按 UTF-8 解析其中的中文；无 BOM 时该引擎使用系统 ANSI 代码页，见 [Microsoft 编码说明](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_character_encoding#the-byte-order-mark)。

### 编译模式与关键选项

仅构建 L1 common 时，在同一 clang-cl / MSVC 环境中使用 `cmake -S . -B build/common-x64 -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUC_WIN_COMMON_ONLY=ON`，然后执行 `cmake --build build/common-x64`。x86 使用对应 MSVC 环境并追加 `-DCMAKE_C_FLAGS=-m32`。此入口生成 `ucwin_backend` 的 core、pe、trace 对象，不编排 Unicorn、runtime、loader、签名或汇编；完整后端仍使用下述构建入口。

独立构建 runtime 对象时，可在相同工具链配置中设置 `-DUC_WIN_RUNTIME_ONLY=ON`；该入口编译 common、api/context 及 execute、thread、exception、time、memory，产物为对象文件。完整 DLL 由 `scripts/build.ps1` 构建，并链接线程身份比较所需的 `kernelbase`（[CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles)）。

`scripts/build.ps1` 使用 Ninja 单配置生成器，固定设置 `CMAKE_BUILD_TYPE=RelWithDebInfo`，生成带调试信息的优化构建。构建和 wheel 打包共用此配置；脚本没有单独选择 Debug / Release 的参数。配置含义见 [CMake 构建类型](https://cmake.org/cmake/help/latest/variable/CMAKE_BUILD_TYPE.html)。

C 编译器固定为 clang-cl，汇编使用 MASM，链接使用 MSVC `link.exe`。clang-cl 的 `returns_twice` 属性参与 Unicorn 执行循环的寄存器分配，原因见 [runtime 的专用跳转](modules/L2-runtime/execute.md#x64-跳转缓冲区)；本项目不支持改用 MSVC cl 构建。

| `-Arch` | `vcvarsall.bat` 参数 | C 目标选项 | 汇编器 | 构建目录 |
|---|---|---|---|---|
| `x64` | `x64` | 使用 x64 工具链默认目标 | `ml64.exe` | `build/x64` |
| `x86` | `x64_x86` | `-m32` | `ml.exe` | `build/x86` |

两种目标共用根目录 CMakeLists.txt 中的后端选项。二开 C 源码使用 `/clang:-std=gnu11`；`/W4 -Wswitch-enum -Werror` 将告警和闭集枚举遗漏作为编译错误，`-Wno-unused-parameter` 允许同原型 handler 保留未使用的形参。Windows 目标宏为 `_WIN32_WINNT=0x0A00`、`WIN32_LEAN_AND_MEAN`、`UNICODE` 和 `_UNICODE`。这些语言和告警选项不扩大到第三方未修改源码。

以下选项参与执行与异常契约，均由 CMake 自动设置：

| 范围 | 选项 | 作用 |
|---|---|---|
| common/trace.c | `/GS-`、`/clang:-ffreestanding`、`/clang:-fno-builtin` | VEH 诊断不依赖 CRT；格式化字节算法不生成 CRT 调用，栈增长仍由编译器的栈探测支持 |


普通内部复制统一使用本处原生指针和 `memcpy`，初始化与运行期相同，不捕获内部取址错误或为它保留专用编译选项。公开脚本内存与真实 Windows CONTEXT 参数只在各自既定接口边界处理实际异常；不将这些边界扩展为普通读取的观察或恢复协议。

与外部 CONTEXT 参数实际异常有关的编译约束只作用于对应参数访问，不关闭整个后端的优化。访存结果的处理边界见 [common](modules/L1-common/core.md#访存与参数)。选项定义见 [Clang 内建函数选项](https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fno-builtin)与 [SafeSEH](https://learn.microsoft.com/en-us/cpp/build/reference/safeseh-image-has-safe-exception-handlers?view=msvc-170)。

后端目标源码统一归 src/backend/common/、src/backend/runtime/ 与 src/backend/loader/。runtime 多文件模块的接口和内部声明放在所属目录；完整布局见[源码目录](architecture.md#源码目录)。签名生成入口 scripts/gen-sigdb.ps1 通过 Add-Type -Path 编译 scripts/sigdb/generator.cs，SDK 输入仍为同目录的 .c/.cpp；CMake 将入口、C# 源码与输入列为生成依赖。x86 与 AMD64 独立构建，分别生成本位数 handler、签名、现场及系统门汇编；每个后端仅链接自己的 ABI。PE32 不嵌入 AMD64 代码，不生成或转换另一位数 COFF 对象。

## Windows 安装

以下步骤使用独立部署目录，在同一个 PowerShell 会话中执行。

### x86 Python 宿主

在 Windows 上，从仓库根目录对完整的 32 位 Python 安装目录运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/make-x86-host.ps1 `
    -PythonDir 'C:\Python-x86'
```

脚本在同目录生成 `python-host.exe`，清除该副本的 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT`；其余 Python 文件继续使用原目录内容。Windows WoW64 和 Wine 新 WoW64 的 x86 启动命令均使用这个宿主。机制依据见[平台约束](modules/L2-runtime/exception.md#平台约束)。

### 部署文件与 Windows 启动

将 wheel、完整 Windows Python 和分析脚本放到独立部署目录。分别向各自位数的 Python 安装 wheel；绑定和 DLL 由 pip 一起安装。

```text
runtime/
├── wheels/
│   ├── unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
│   └── unicorn-2.1.4+winuc.2-py3-none-win32.whl
├── python-x64/python.exe
├── python-x86/python-host.exe
└── app/
    ├── basic.py
    ├── dll_init.py
    └── sample.dll
```

`basic.py` 和 `dll_init.py` 的内容见 [Python 使用与示例](python.md)。将 `sample.dll` 换成对应位数的实际样本。运行时从部署目录启动，日志也写入该工作目录。

以下命令在同一个 PowerShell 会话中执行。先设置部署目录，再按目标位数选择对应的安装与启动命令：

```powershell
$runtimeRoot = 'C:\winuc-runtime'
Set-Location $runtimeRoot
```

Windows x64 安装并运行：

```powershell
& "$runtimeRoot\python-x64\python.exe" -m pip install `
    .\wheels\unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
& "$runtimeRoot\python-x64\python.exe" app/basic.py
```

Windows WoW64 x86 安装并运行：

```powershell
& "$runtimeRoot\python-x86\python-host.exe" -m pip install `
    .\wheels\unicorn-2.1.4+winuc.2-py3-none-win32.whl
& "$runtimeRoot\python-x86\python-host.exe" app/basic.py
```

#### 嵌入式 Python

使用另一份同位数且带 pip 的 Windows Python，将 wheel 安装到嵌入式 Python 的目录中。例如，向 x64 嵌入式目录安装：

```powershell
& 'C:\Python-x64\python.exe' -m pip install `
    --target "$runtimeRoot\python-x64\Lib\site-packages" `
    .\wheels\unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
```

x86 对应使用带 pip 的 32 位解释器、x86 目标目录和 win32 wheel。以嵌入式 CPython 3.12 为例，在各自 Python 目录的 `python312._pth` 中保留标准库路径，并加入安装目录：

```text
python312.zip
.
Lib\site-packages
```

`._pth` 中的相对路径以该文件所在目录为基准，依据见 [Python 路径初始化](https://docs.python.org/3.12/library/sys_path_init.html#pth-files)。安装后，绑定直接加载自身 `lib` 子目录中的 DLL。已经安装 wheel 的整个 Python 目录可以复制到[Wine 部署目录](#启动-windows-python)。

## Wine 构建与运行

以下步骤在 Linux 上准备项目固定的修补版 Wine，再运行 Windows Python。

### 构建隔离 Wine

当前源码固定为 Wine 上游 master 提交 `ebef8a7e271b403529f7f757c1e3e9e699165ff9`，版本标识为 12.0-rc2。Linux 构建机需要 C/C++、x86/x64 PE 交叉编译器、aria2 以及 Wine 的完整构建依赖。

从仓库根目录执行：

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

fetch 脚本并行下载官方 12.0-rc2 xz 源码包，应用 rc2 到该固定 master 提交的上游增量，再应用下表中的项目补丁。已有源码由调用方管理替换，`WINE_SOURCE_URL` 可指定同一 rc2 源码包的镜像 URL。下载目录由本次 fetch 调用取得并在退出时释放。默认提交只在明确升级时更新，不跟随浮动 master 自动变化。

build 脚本完整编译同一份源码的 Unix 运行组件、wineserver 和两种 PE 模块，再安装到 `build/wine-context/install`。当前 Linux x86-64 平台的可选运行功能通过显式 with 选项启用，包括 X11/Wayland、OpenGL/Vulkan/OpenCL、ALSA/PulseAudio/OSS、VA-API/FFmpeg/GStreamer、打印、摄像与扫描、USB、智能卡、网络认证和 Win16；构建机提供对应开发依赖，镜像提供对应运行库。测试目标独立于运行功能，继续按需回归。当前固定源码配套 Wine Mono 11.3.0 和 Wine Gecko 2.47.4；build 脚本按源码中的配套版本下载两种 Gecko 架构和 Mono 的官方安装包，保存在正式运行目录的 share/wine/mono、share/wine/gecko，供干净前缀离线初始化和实际加载使用。运行组件均来自本次固定源码构建，不混装其它版本的 ntdll、wow64 或 server。替换旧版本时，先结束使用该目录的 Wine 进程并移除旧 obj、install，再从新源码构建；构建与安装期间不从该输出目录启动 Wine。

源码和工作目录可显式指定：

```sh
bash scripts/build-wine.sh src/third_party/wine build/wine-context
```

| 补丁 | 当前固定源码中的职责 |
|---|---|
| `wine-registry-output.patch` | [注册表失败输出](modules/L2-runtime/handler/registry.md#输出与编码) |
| `wine-peb-affinity.patch` | [Wine 亲和性兼容](modules/L2-runtime/handler/process.md#wine-亲和性兼容) |

WoW64 模式切换、系统工作栈、原生 `NtContinue`、浮点 / XSTATE 及异常桥使用该固定版本的 Wine 原生机制。
构建不为 WinUc 增加 CS/SS 恢复、工作续行 TLS 槽或 APC/callback 回切协议；
后端须沿真实 ABI 交付系统接口输入。当前后端统一 AMD64 CONTEXT → CS23 的交接路径仍须在后端修正，
不能通过修改 Wine 建立新的续行路线；边界见[现场安装与异常桥](modules/L2-runtime/exception.md#wine-现场安装与异常桥)。
注册表输出和处理器亲和性仍按上表修补，运行目录由上述构建统一取得。

### 启动 Windows Python

将[Windows 部署目录](#部署文件与-windows-启动)放到 Linux 的 `build/runtime`。已经装好 wheel 的 Windows Python 可以直接运行；需要在 Wine 中安装时，使用带 pip 的 Windows Python。Wine prefix 是保存该隔离 Windows 环境配置及文件的目录，由 `WINEPREFIX` 指定。以下命令从仓库根目录开始，创建并使用本项目的专用 prefix：

```sh
repo_root="$PWD"
wine_root="$repo_root/build/wine-context/install"
runtime_root="$repo_root/build/runtime"
export WINEPREFIX="$repo_root/build/wine-prefix"
export WINEARCH=win64

"$wine_root/bin/wineboot" -u
cd "$runtime_root"
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" app/basic.py
```

同一 prefix 下安装并运行新 WoW64 x86：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.2-py3-none-win32.whl
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" app/basic.py
```

使用已装好 wheel 的嵌入式 Python 时，直接执行对应的 `app/basic.py` 启动命令。

每个独立样本任务使用独立的 Python 进程。要结束整个隔离环境中的任务，对上述专用 prefix 执行：

```sh
"$wine_root/bin/wineserver" -k
"$wine_root/bin/wineserver" -w
```

这会结束该 prefix 的全部进程。需要重建 Windows 环境时，在这些进程结束后删除该 prefix 目录，再运行 `wineboot -u`。

## 日志与跨进程写入归档

第一次初始化 WinUc 时，后端在**进程当前工作目录**下建立 `trace`，后续样本改变工作目录不会改变日志位置。日志为 UTF-8 文本，可在运行中只读查看：

```text
当前工作目录/
└── trace/
    ├── <pid>-<tid>.log     每个进入后端的真实线程各一份
    └── runtime-fault.log   后端自身失败的诊断记录
```

### API 调用与返回值

WinUc 在 API 入口保存实参值与返回边界，在实际返回后统一打印参数和返回值。指针参数在入口只保存地址，返回时按 API 实际语义显示可观察的字符串、结构体或有效输出；句柄及不展开内容的指针显示为数值。下面展示日志格式，这些行不是实际运行记录：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL") 返回=0x7ffb5a2a0000
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect") 返回=0x7ffb5a2c0000
[tid=4812 t=48213378122] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40) 返回=0x1f0000
[tid=4812 t=48213380475] NtClose(0x9c) 返回=0xc0000008
```

`tid` 是真实线程 ID。`t` 是打印时的系统真实高精度性能计数器（QPC）计数值，API 统一行对应其实际返回后的写入时刻，可用于对齐同一进程中各线程的日志；它不是毫秒，也不受样本时间改写影响。不同线程的时间戳若相差不超过一个计数刻度，不能据此确定先后，见 [Microsoft 的 QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。

| 调用情况 | 日志输出 |
|---|---|
| API 调用前 | 仅在线程 TLS 队列保存名称、入口实参值及返回边界，不打印参数 |
| API 返回样本代码后 | 保存的入口实参及实际返回值统一一行打印，输出内容按本次 API 返回语义读取 |
| void 返回 | 实际返回后打印名称与参数，不追加返回值 |
| 已识别名称、未收录声明 | 保存名称和返回边界，实际返回后只打印名称，不猜参数或返回类型 |
| 调用未返回 | 保留在途记录；不打印一条虚构的返回日志 |

完整格式见 [API 日志](modules/L2-runtime/api.md#返回时统一打印)。

### 装载与干预行为

同一份线程日志还会记录样本装载和 DLL 启动入口改写事件。TLS 回调没有专用日志，回调内的普通 API 调用沿通用日志规则记录。当 WinUc 修改内存保护、缩短延时、改写反调试查询结果或生成硬件信息时，也会写入相应记录。以下是这些记录的格式示例：

```text
[tid=4812 t=48213376000] 样本装载：基址=0x180000000，入口=0x180001000，首选基址请求=否，重定位=否
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x4，可见旧保护=0x20
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟
```

运行时，WinUc 在完成相应动作后写入这些记录。干预记录只写动作和前后值，本次调用的返回值由真实返回后的统一 API 日志给出。详细定义见[干预行为日志的输出约定](modules/L2-runtime/api.md#干预行为日志的输出约定)。

### 后端故障

日志按可用的基础设施使用，不设计自身失败处理或备用输出。`runtime-fault.log` 用于定位后端自身的实际失败，记录失败的操作、状态码和该处需要的地址或长度。例如：

```text
runtime_failure operation=NtRaiseException status=0x00000000c000000d
```

上述内容只是格式示例。

| 失败来源或时点 | 处理边界 |
|---|---|
| 后端自身失败 | 按所属接口返回错误或终止；故障通道已建立时在发现处写入诊断 |
| 通道建立前的初始化失败 | 直接按对应边界终止，不向尚未建立的通道写入 |
| 普通 Windows API 失败 | 保留 API 返回值或 Windows 异常 |
| 样本异常 | Windows 分派给相应处理器，不记为后端故障 |

具体规则见[后端故障处理](modules/L1-common/trace.md#致命终止)。

### 日志记录与保存

Windows 接管下，API 调用名称、参数、结果、干预行为和后端失败日志始终记录。已识别调用没有签名时只记录名称，不推测参数或返回类型。

每个线程第一次进入 WinUc 后端时，后端会创建该线程的日志文件，并清空同名旧文件。一次 `emu_start` 返回后，日志文件仍保持打开；再次执行时会继续向其中写入。`runtime-fault.log` 则保留原有内容，并在文件末尾追加新记录。

运行不同样本时，可以分别选择工作目录，让各次运行的日志分开保存。Python 的 `print` 输出和 Wine 自身的终端输出不写入这些文件，需要由启动脚本另行保存。

### 跨进程写入归档

样本调用 `WriteProcessMemory` / `NtWriteVirtualMemory` 时，如果请求大小大于 `0x100` 且目标不是本进程，后端会在原调用正常返回后，将完整的请求源数据保存到归档时进程当前工作目录的 `dumps` 子目录。目录和文件使用相对路径创建，不保存调用开始时的工作目录。原调用成功或失败都执行归档；调用抛出异常而未正常返回时不归档。文件名为 `进程名_0x地址_0x请求大小_True或False.bin`；如果已有同名文件，本次归档会覆盖它。完整范围与失败行为见 [memory](modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)。

## Docker 部署约定

本节定义可选 Docker 部署环境的配置和任务生命周期，供部署方实现镜像及任务编排使用。仓库提供 Wine 构建和 Windows Python / wheel 安装入口，不直接提供本节所述镜像或容器编排程序。

镜像采用 Ubuntu 24.04 `linux/amd64`，安装当前固定 Wine 版本的 Linux 运行依赖，并按 [Wine 指南](#wine-构建与运行)放入修补版 Wine。同时放入 x64 和 x86 两套完整的 Windows Python 目录，在各自目录安装对应 wheel；x86 目录使用 `python-host.exe` 启动。两种位数共用镜像和 win64 prefix；任务启动时选择对应解释器，x86 使用新 WoW64。构建镜像时以运行账户初始化干净 prefix，不装入样本。

干净 prefix 保留默认 Wine Mono 初始化，并通过真实 msiexec 静默安装两种架构的配套 Gecko MSI，使任务直接使用镜像中已安装的 HTML 引擎。安装失败使本次镜像构建失败，沿构建进程的退出状态和输出返回。

Wine 编译产物按版本固定复用。后续 WinUc 更新只替换对应 wheel 和运行文件，不重复编译 Wine；Wine 本身升级时才重新构建其运行目录。宿主只保留 Wine 指南指定的正式修补运行目录；Docker 构建时将它复制到本次临时构建上下文，构建结束删除该副本，不在部署目录长期保存第二份 Wine。正式镜像从干净 prefix 构建，不继承安装第三方应用的试验前缀。

镜像构建阶段在一次独立的 Wine Python 进程中访问配置的常见国内网站，通过真实 Winsock 解析取得当时的 IPv4 地址，保留原始 HTTP 状态和访问错误记录。构建结果将域名到地址的映射固化为最终镜像的 WINUC_DNS_CACHE 环境配置；不保存构建进程的内存，也不把访问网站后的 Wine prefix 装入正式镜像。

部署入口从选定镜像读取这份配置，为任务生成 Docker --add-host 参数；Docker 将固定记录放入本容器的 /etc/hosts。两种 Windows Python 启动时由 sitecustomize 对固化域名逐项调用真实 DnsQuery_W，以 DNS_QUERY_NO_WIRE_QUERY 查询 A 记录并释放返回记录，Wine 自然建立本进程的 DNS 缓存。样本任务继续使用 network none，不重新访问外部 DNS 或网站。查询失败在已可用的 stderr 输出实际 DNS_STATUS 并终止 Python 启动；调用方沿容器退出与日志导出流程返回失败。

当前固定 Wine 的 DnsQuery_W hosts 查询在首条匹配记录处结束，因此缓存中的 A 记录采用该域名的首个固定地址；其余真实解析地址仍保留在镜像配置和容器 hosts 中。这是 Wine 12.0-rc2 固定提交的实际运行行为，对应上游 [do_query_hosts](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/dnsapi/query.c)，不由后端改写 DNS 返回内容。

镜像入口通过 `xvfb-run -a -s '-screen 0 1920x1080x24 -nolisten tcp'` 启动任务，为 Wine 提供 1920×1080、24 位色深的真实 X11 屏幕。显示模式和屏幕尺寸由 Wine 的 DirectDraw `GetDisplayMode`、`EnumDisplaySettings`、`GetSystemMetrics` 等原接口返回，后端不另设分辨率画像或改写这些查询。

### 目录与权限

每个样本任务使用独立容器和独立 Docker 命名卷，容器内以固定普通用户 `1000:1000` 运行。

| 容器路径 | 内容与访问方式 |
|---|---|
| `/opt/wine` | 修补版 Wine，随只读镜像提供 |
| `/opt/runtime` | 两种 Windows Python、WinUc 与运行库，随只读镜像提供 |
| `/input` | 分析脚本、样本及依赖，只读挂载本任务输入目录 |
| `/work/prefix` | 本任务 Wine prefix，位于本任务命名卷 |
| `/work/home` | 本任务用户目录，位于同一命名卷 |
| `/work/run` | Python 初始工作目录，后端在其下建立 `trace`；工作目录未改变时，跨进程写入归档位于其下的 `dumps`，均在同一命名卷 |
| `/work/out` | 外部分析脚本写出的产物，位于同一命名卷 |
| `/tmp` | 容器独立 tmpfs，容量 256 MiB |

镜像内的 `/work` 预置上述目录、运行账户权限和干净 prefix。每次挂载新建的空卷，由 Docker 将镜像中 `/work` 的内容复制到卷；每个任务使用自己的卷，后续任务不复用该卷。该复制行为与卷生命周期见 [Docker volumes](https://docs.docker.com/engine/storage/volumes/)。运行环境设置 `WINEPREFIX=/work/prefix`、`WINEARCH=win64`、`HOME=/work/home`。

### 运行配置

使用普通 Docker Engine，保留默认 seccomp 和 `docker-default` AppArmor。权限、资源及日志参数如下，参数语义见 [Docker container run](https://docs.docker.com/reference/cli/docker/container/run/) 和 [local 日志驱动](https://docs.docker.com/engine/logging/drivers/local/)。

| 配置 | 参数 |
|---|---|
| 根文件系统 | `--read-only`，任务卷和临时目录另行挂载 |
| 权限 | `--user 1000:1000 --cap-drop ALL --security-opt no-new-privileges=true` |
| 网络 | `--network none` |
| 子进程回收 | `--init` |
| CPU | `--cpus=2` |
| 内存 | `--memory=4g --memory-swap=4g`，内存与 swap 总额为 4 GiB |
| PID/线程数量 | `--pids-limit=1024` |
| stdout/stderr | `--log-driver local --log-opt max-size=10m --log-opt max-file=3` |

容器使用自身的进程、网络和 IPC 命名空间，不挂载 Docker socket、宿主设备或宿主用户目录。命名卷默认没有容量配额；内存限制和 stdout/stderr 轮转不限制卷内文件及 `trace` 的总磁盘占用。

### 任务生命周期

部署方创建本任务的卷和容器，在 `/work/run` 中调用 `/opt/wine/bin/wine`，由选定的 Windows Python 执行 `/input` 中的分析脚本。样本执行顺序及产物处理仍由外部 Python 脚本安排。

Python 返回后，入口保存其退出状态，按 [Wine 进程结束命令](#启动-windows-python)结束本 prefix 的 Wine 进程，随后以保存的状态退出。任务默认超时为 180 秒（3 分钟），部署方可按单次任务覆盖。任务时限和人工取消由容器外的调用方执行 `docker stop`；使用有限的停止等待时间，等待结束后由 Docker 强制结束容器。

创建阶段收到人工取消时，调用方等待当前 Docker 资源操作返回，再回收本任务已取得的资源，以取消状态返回；运行阶段的取消先停止容器，再导出文件和回收资源。容器启动前，任务尚未产生运行日志，调用方不在该阶段读取运行日志。

容器停止后，部署方导出 `/work/run/trace`、本次生成的 `/work/run/dumps`、`/work/out` 和容器日志，再删除本任务容器及命名卷。跨进程写入归档使用[归档时的当前工作目录](modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)；任务改变工作目录时，外部分析脚本负责将对应 `dumps` 归集到 `/work/out`，随产物导出。`docker cp` 支持从已停止容器导出文件，见 [Docker container cp](https://docs.docker.com/reference/cli/docker/container/cp/)。实际导出失败时保留容器和卷，向调用方返回失败。
