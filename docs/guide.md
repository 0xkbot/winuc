# 构建、部署与运行指南

本文按运行环境、源码构建、Windows/Wine 安装、日志和 Docker 部署说明完整操作流程。已有 wheel 时可直接进入安装步骤；Python 方法与完整脚本集中在 [Python 接口与示例](python.md)。

各构建命令从仓库根目录执行，运行命令使用本页设置的部署目录。部署中的 `app/basic.py` 和 `app/dll_init.py` 分别使用 Python 文档的[停止修改示例](python.md#示例停止修改与继续)和 [DLL 初始化示例](python.md#示例tls-与-dll-初始化)。

[运行环境](#运行环境) · [构建打包](#构建-dll-与-python-wheel) · [Windows 安装](#windows-安装) · [Wine](#wine-构建与运行) · [功能回归](#windows-与-wine-功能回归) · [日志与归档](#日志与跨进程写入归档) · [Docker](#docker-部署约定)

## 运行环境

执行控制只作用于当前 `Uc`：`emu_stop`、执行限制或 `run` 返回不自动挂起其它真实线程，继续执行也不更改它们的状态。其它线程按 Windows 调度，样本及分析脚本负责共享数据和 Windows 对象的同步；显式 SuspendThread/ResumeThread 的挂起计数和实际结果仍按原 API 执行，目标 HOST CONTEXT 由 [thread handler](modules/L2-runtime/handler/thread.md#线程职责) 在暂停后保存到目标 context 的唯一 HOST 槽、恢复前从同一槽还原，交接覆盖硬件调试组。Get/SetContext 的调用时机、同步及使用由样本负责，包括目标正在执行原生 Windows 调用的情况。

Unicorn 固定为 **2.1.4**。构建得到的后端是 Windows DLL，在 Windows 或 Wine 中，由与它同位数的 Windows Python 加载。后端普通结构和指针使用承载 ABI 的原生布局，PE32 为32位指针，原生 x64 为64位；GUEST 地址及 CPU 寄存器数值独立保留真实宽度，外部系统调用与回调在实际调用位置采用对应 ABI。

| 目标 | Python 宿主 | 后端产物 | 初始化模式 |
|---|---|---|---|
| Windows / Wine x64 | x64 Windows `python-host.exe` | x64 `unicorn.dll` | `UC_MODE_64` |
| Windows WoW64 / Wine 新 WoW64 x86 | x86 Windows `python-host.exe` | x86 `unicorn.dll` | `UC_MODE_32` |

两种位数的 WinUc 任务均通过[专用 Python 宿主](#winuc-python-宿主)以管理员权限启动。宿主在 DEP、异常分派和 CET 方面的要求见[平台约束](modules/L2-runtime/exception.md#平台约束)。Wine 环境使用项目固定提交构建的修补版 12.0-rc2，具体提交及补丁见 [Wine 构建与部署](#wine-构建与运行)。x64 和新 WoW64 x86 任务使用同一套 Wine 安装目录；其中的 Unix 组件为 x64，Windows 组件同时包含两种位数。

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
| 带 pip 的 Windows Python | PE32 构建使用 Python 承载 AMD64 COFF 对象。Python 也用于构建和安装 wheel，运行时配置见 [Windows 安装](#嵌入式-python) |

### Windows 构建

后端自有 C 源码按 GNU C11 编译，GNU 汇编片段使用 AT&T 语法。CMake 对线程 handler 另外启用 Clang 前端的异步异常语义，使外部 CONTEXT 的实际访存故障落入其局部 SEH；完整行为归 [线程异常边界](modules/L2-runtime/handler/thread.md#失败边界)。

PE32 构建另行将 [AMD64 对象和展开数据](#amd64-对象承载)链接进同一个产品映像。

以下 PowerShell 命令均从仓库根目录执行。将 `LLVMDir` 和 `VCVars` 的值替换为构建机上的实际安装路径。

新检出后，先获取 Unicorn 源码并应用补丁：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/fetch-unicorn.ps1
```

该脚本克隆 Unicorn 2.1.4，再按 `eager-jit`、`win-integration`、`code-hook-size`、`win-vex` 的顺序应用 [Unicorn 补丁](../patches/unicorn)。每个阶段沿上游目录存放补丁，一个补丁对应一个上游源文件，例如 `patches/unicorn/win-integration/qemu/accel/tcg/cpu-exec.c.patch`。同一个上游文件可在后续阶段继续修改。

已有的 `src/third_party/unicorn` 由调用方管理，仓库更新的补丁不会自动应用到该目录。若要保留本地修改，可在另一份干净的项目工作目录中按上述流程获取源码，再按下文构建。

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

#### AMD64 对象承载

`wow64_objects` 为 PE32 产品按 AMD64 ABI 编译内存、region、上下文、异常、NT 观察与干预以及对应的 `wow64_sigdb` 签名图。固定 ABI 切入和返回点依各自目标汇编。MSVC 工具链使用 `ml.exe` 和 `ml64.exe`，LLVM MASM 使用对应目标模式。 [构建入口](../CMakeLists.txt) · [双向 ABI 交接代码](modules/L2-runtime/context.md#双向-abi-交接代码)

CMake 递归收集 `src/backend/runtime/wow64/handler/` 中的 C 实现。clang-cl 为各 AMD64 C 单元记录实际包含的项目头文件，Ninja 据此重编对应对象并重新生成 PE32 承载对象。生成的签名头随 `wow64_sigdb` 交付，并作为 WoW64 handler 的文件依赖。 [handler 登记](modules/L2-runtime/handler/api_exports.md#静态登记宏)

| AMD64 COFF 输入 | PE32 承载节 |
|---|---|
| `.text`、MASM 的 `.text$mn` | `.w64text` |
| `.pdata` | `.w64pd$M`，由 x86 单元的 `.w64pd$A` 和 `.w64pd$Z` 提供边界 |
| `.xdata` | `.w64xd` |

承载脚本按 PE32 链接器使用的格式转换节、符号、COFF 重定位和展开引用。指向 PE32 映像的 AMD64 静态指针由 PE32 装载器重定位低 32 位，生成时的高 32 位保持为零。x86 汇编单元交付后端 TLS 块的节相对偏移及 AMD64 函数表边界。`wow64_amd64_init` 使用承载映像基址和函数表边界调用 x64 `RtlAddFunctionTable`，随后启用的原生入口按该函数表展开。AMD64 系统入口从已加载的 x64 ntdll 绑定。 [承载脚本](../scripts/pack-wow64-object.py) · [进程初始化](modules/L3-loader/init.md#初始化顺序)

#### 独立生成 AMD64 日志图

完成常规 x86 构建配置后，在已载入对应 MSVC 环境的 PowerShell 中从仓库根目录运行以下命令。无需先构建 x64 产品。

```powershell
cmake --build build/x86 --target wow64_sigdb
```

该目标通过 `scripts/gen-sigdb.ps1 -Arch x64 -Wow64NT` 从全部采集组保留查询键以 `Nt` 或 `Zw` 开头的签名。输出为 `build/x86/wow64/sigdb.c` 和 `build/x86/wow64/sigdb_exports.h`。常规 PE32 构建将该签名图交给 AMD64 HOST 按入口 ABI 格式化普通 NT 调用与直接系统调用日志。 [静态日志类型图](modules/L2-runtime/api.md#独立-amd64-日志图)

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

安装 wheel 使用对应位数的 Windows Python。Python 3.7 或 3.8 离线安装时，包源还须提供 `importlib_resources` 及其安装依赖。Python 接口和执行控制方式不随安装形式变化。

### 工具路径与脚本编码

构建脚本通过 `-LLVMDir` 指定 LLVM 安装目录，默认使用 `build\llvm`；通过 `-VCVars` 指定 MSVC 环境脚本，默认使用 `C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat`。这两个参数应按构建机的实际路径设置。编译选项见[编译模式与关键选项](#编译模式与关键选项)。

PowerShell 脚本保存为带 BOM 的 UTF-8，使 Windows PowerShell 5.1 按 UTF-8 解析其中的中文；无 BOM 时该引擎使用系统 ANSI 代码页，见 [Microsoft 编码说明](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_character_encoding#the-byte-order-mark)。

### MSVC DLL 链接

x64 和 x86 的 WinUc DLL 在 `RelWithDebInfo` 下都需要用 `/INCREMENTAL:NO` 完整链接，`/DEBUG` 继续生成 PDB。MSVC 增量链接会在 API 注册节的输入段之间预留空间，初始化按连续的指针槽遍历时会把填充当成注册项，导致访问异常。注册节布局见 [API 模块](modules/L2-runtime/api.md#注册节布局)。

现有 `build.ps1` 沿用 CMake 的链接配置。对已经配置好的构建目录，在对应位数的 MSVC 环境中从仓库根目录更新缓存，再运行原构建或 wheel 打包命令。

```powershell
# x64 MSVC 环境
cmake -S . -B build/x64 "-DCMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO=/DEBUG /INCREMENTAL:NO"

# x86 MSVC 环境
cmake -S . -B build/x86 "-DCMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO=/DEBUG /INCREMENTAL:NO"
```

首次手动配置 CMake 时可在配置命令中一并传入该参数。重建构建目录时需要重新设置。

### 编译模式与关键选项

仅构建 L1 common 时，在同一 clang-cl / MSVC 环境中使用 `cmake -S . -B build/common-x64 -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUC_WIN_COMMON_ONLY=ON`，然后执行 `cmake --build build/common-x64`。x86 使用对应 MSVC 环境并追加 `-DCMAKE_C_FLAGS=-m32`。此入口生成 `ucwin_backend` 的 core 和 trace 对象，core 直接编入共用的 PE 导出读取。完整后端使用常规构建入口。

`-DUC_WIN_API_CONTEXT_ONLY=ON` 编译 common、API、context 和本位数汇编对象。`-DUC_WIN_RUNTIME_ONLY=ON` 还编译 execute、thread、exception、time 和 memory。两个入口都使用 Unicorn 源码内的 QEMU 头文件及 MSVC 配置头。完整 DLL 由 `scripts/build.ps1` 构建。构建机在 Windows 上使用 `OneCore` 链接 `CompareObjectHandles`，其余构建环境使用 `kernelbase`。[CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles)

`scripts/build.ps1` 使用 Ninja 单配置生成器，固定设置 `CMAKE_BUILD_TYPE=RelWithDebInfo`，生成带调试信息的优化构建。构建和 wheel 打包共用此配置；脚本没有单独选择 Debug / Release 的参数。配置含义见 [CMake 构建类型](https://cmake.org/cmake/help/latest/variable/CMAKE_BUILD_TYPE.html)。

C 编译器固定为 clang-cl，汇编使用 MASM，链接使用 MSVC `link.exe`。clang-cl 的 `returns_twice` 属性参与 Unicorn 执行循环的寄存器分配，原因见 [runtime 的专用跳转](modules/L2-runtime/execute.md#x64-跳转缓冲区)；本项目不支持改用 MSVC cl 构建。

| `-Arch` | `vcvarsall.bat` 参数 | C 目标选项 | 汇编器 | 构建目录 |
|---|---|---|---|---|
| `x64` | `x64` | 使用 x64 工具链默认目标 | `ml64.exe` | `build/x64` |
| `x86` | `x64_x86` | `-m32` | `ml.exe`、WoW64 AMD64 单元用 `ml64.exe` | `build/x86` |

两种目标共用根目录 CMakeLists.txt 中的后端选项。二开 C 源码使用 `/clang:-std=gnu11`；`/W4 -Wswitch-enum -Werror` 将告警和闭集枚举遗漏作为编译错误，`-Wno-unused-parameter` 允许同原型 handler 保留未使用的形参。Windows 目标宏为 `_WIN32_WINNT=0x0A00`、`WIN32_LEAN_AND_MEAN`、`UNICODE` 和 `_UNICODE`。这些语言和告警选项不扩大到第三方未修改源码。

以下选项参与执行与异常契约，均由 CMake 自动设置：

| 范围 | 选项 | 作用 |
|---|---|---|
| common/trace.c | `/GS-`、`/clang:-ffreestanding`、`/clang:-fno-builtin` | VEH 诊断不依赖 CRT；格式化字节算法不生成 CRT 调用，栈增长仍由编译器的栈探测支持 |


普通内部复制统一使用本处原生指针和 `memcpy`，初始化与运行期相同，不捕获内部取址错误或为它保留专用编译选项。公开脚本内存与真实 Windows CONTEXT 参数只在各自既定接口边界处理实际异常；不将这些边界扩展为普通读取的观察或恢复协议。

与外部 CONTEXT 参数实际异常有关的编译约束只作用于对应参数访问，不关闭整个后端的优化。访存结果的处理边界见 [common](modules/L1-common/core.md#访存与参数)。选项定义见 [Clang 内建函数选项](https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fno-builtin)与 [SafeSEH](https://learn.microsoft.com/en-us/cpp/build/reference/safeseh-image-has-safe-exception-handlers?view=msvc-170)。

后端目标源码统一归 src/backend/common/、src/backend/runtime/ 与 src/backend/loader/。runtime 多文件模块的接口和内部声明放在所属目录。签名生成入口 scripts/gen-sigdb.ps1 通过 Add-Type -Path 编译 scripts/sigdb/generator.cs，SDK 输入为同目录的 .c/.cpp，CMake 将三类文件列为生成依赖。x86 与 AMD64 产品分别生成本位数 handler、全量签名、现场及系统调用入口。PE32 另承载 AMD64 HOST 所需的代码和 NT 签名图。[源码目录](architecture.md#源码目录) [Windows 构建](#windows-构建)

## Windows 安装

以下步骤使用独立部署目录，在同一个 PowerShell 会话中执行。

<a id="x86-python-宿主"></a>

### WinUc Python 宿主

从仓库根目录为两套 Windows Python 生成 `python-host.exe`。生成器复制同目录的 `python.exe`，将副本嵌入清单的执行级别设为 `requireAdministrator`。生成 x86 宿主时，按源映像的基址重定位表将首选基址改为 `0x20000000`，并清除 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT`。x86 宿主使用较高的首选基址，减少与首选基址为 `0x00400000` 的样本冲突。ASLR 仍参与实际选址。x86 标志的依据见[平台约束](modules/L2-runtime/exception.md#平台约束)。

```powershell
& 'C:\Python-x64\python.exe' scripts/make-python-host.py 'C:\Python-x64\python.exe'
& 'C:\Python-x86\python.exe' scripts/make-python-host.py 'C:\Python-x86\python.exe'
```

Windows 依据系统 UAC 策略处理提升，下面的执行命令在管理员 PowerShell 会话中运行。固定 Wine 在宿主进程启动时根据清单安装已提升的 Windows 令牌，在 Python 开始执行脚本前完成。WinUc 和样本共用该进程的真实令牌。[Windows 应用清单](https://learn.microsoft.com/en-us/windows/win32/sbscs/application-manifests#trustinfo)

### 部署文件与 Windows 启动

将 wheel、完整 Windows Python 和分析脚本放到独立部署目录。分别向各自位数的 Python 安装 wheel；绑定和 DLL 由 pip 一起安装。

```text
runtime/
├── wheels/
│   ├── unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
│   └── unicorn-2.1.4+winuc.2-py3-none-win32.whl
├── python-x64/python-host.exe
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
& "$runtimeRoot\python-x64\python-host.exe" app/basic.py
```

Windows WoW64 x86 安装并运行：

```powershell
& "$runtimeRoot\python-x86\python.exe" -m pip install `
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

当前源码固定为 Wine 上游 master 提交 `ebef8a7e271b403529f7f757c1e3e9e699165ff9`，版本标识为 12.0-rc2。Linux 构建机需要 C/C++、x86/x64 PE 交叉编译器、aria2、curl、patch、Python 3 和 Wine 的完整构建依赖。

从仓库根目录执行：

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

fetch 脚本并行下载官方 12.0-rc2 xz 源码包，应用 rc2 到该固定 master 提交的上游增量，再按下表顺序应用项目补丁。[Wine 补丁](../patches/wine)按阶段和上游源文件路径存放，例如 `patches/wine/peb-affinity/dlls/ntdll/unix/thread.c.patch`。已有源码由调用方管理替换，`WINE_SOURCE_URL` 可指定同一 rc2 源码包的镜像 URL。下载目录由本次 fetch 调用取得并在退出时释放。默认提交只在明确升级时更新，不跟随浮动 master 自动变化。

build 脚本完整编译同一份源码的 Unix 运行组件、wineserver 和两种 PE 模块，再安装到 `build/wine-context/install`。当前 Linux x86-64 平台的可选运行功能通过显式 with 选项启用，包括 X11/Wayland、OpenGL/Vulkan/OpenCL、ALSA/PulseAudio/OSS、VA-API/FFmpeg/GStreamer、打印、摄像与扫描、USB、智能卡、网络认证和 Win16；构建机提供对应开发依赖，镜像提供对应运行库。测试目标独立于运行功能，继续按需回归。当前固定源码配套 Wine Mono 11.3.0 和 Wine Gecko 2.47.4；build 脚本按源码中的配套版本下载两种 Gecko 架构和 Mono 的官方安装包，保存在正式运行目录的 share/wine/mono、share/wine/gecko，供干净前缀离线初始化和实际加载使用。运行组件均来自本次固定源码构建，不混装其它版本的 ntdll、wow64 或 server。替换旧版本时，先结束使用该目录的 Wine 进程并移除旧 obj、install，再从新源码构建；构建与安装期间不从该输出目录启动 Wine。

源码和工作目录可显式指定：

```sh
bash scripts/build-wine.sh src/third_party/wine build/wine-context
```

| 补丁阶段 | 当前固定源码中的职责 |
|---|---|
| [amd64-exception-flags](../patches/wine/amd64-exception-flags) | [AMD64 软件异常分派](modules/L2-runtime/exception.md#wine-amd64-软件异常分派)时清除分派器的 TF、DF、AC，保留故障现场 |
| [wow64-apc-continue](../patches/wine/wow64-apc-continue) | [WoW64 APC 续行](windows/wow64.md#apc系统回调与嵌套执行)时按匹配的 x86 `CONTEXT` 更新 APC 链 |
| [registry-output](../patches/wine/registry-output) | [注册表失败输出](modules/L2-runtime/handler/registry.md#输出与编码) |
| [peb-affinity](../patches/wine/peb-affinity) | [Wine 亲和性兼容](modules/L2-runtime/handler/process.md#wine-亲和性兼容) |

新 WoW64 使用固定 Wine 自带的系统转换、现场处理和异常桥。WinUc 的 [context](modules/L2-runtime/context.md#线程上下文切换) 负责 HOST/GUEST 交接。

### Wine 原生 DLL 部署清单

部署方从 Windows 的系统目录取得下表所列 DLL，放入部署目录，并在初始化 win64 prefix 后复制到目标位置。

| DLL | Windows 来源 | 部署目录相对路径 | Wine prefix 相对路径 |
|---|---|---|---|
| x64 `pid.dll` | `C:\Windows\System32\pid.dll` | `native-dlls/x64/pid.dll` | `drive_c/windows/system32/pid.dll` |

### 启动 Windows Python

将[Windows 部署目录](#部署文件与-windows-启动)放到 Linux 的 `build/runtime`。已经装好 wheel 的 Windows Python 可以直接运行；需要在 Wine 中安装时，使用带 pip 的 Windows Python。Wine prefix 是保存该隔离 Windows 环境配置及文件的目录，由 `WINEPREFIX` 指定。以下命令从仓库根目录开始，创建并使用本项目的专用 prefix：

```sh
repo_root="$PWD"
wine_root="$repo_root/build/wine-context/install"
runtime_root="$repo_root/build/runtime"
export WINEPREFIX="$repo_root/build/wine-prefix"
export WINEARCH=win64

"$wine_root/bin/wineboot" -u
install -m 0644 "$runtime_root/native-dlls/x64/pid.dll" "$WINEPREFIX/drive_c/windows/system32/pid.dll"
cd "$runtime_root"
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" \
    "$repo_root/scripts/make-python-host.py" "$runtime_root/python-x64/python.exe"
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
"$wine_root/bin/wine" "$runtime_root/python-x64/python-host.exe" app/basic.py
```

同一 prefix 下安装并运行新 WoW64 x86：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x86/python.exe" \
    "$repo_root/scripts/make-python-host.py" "$runtime_root/python-x86/python.exe"
"$wine_root/bin/wine" "$runtime_root/python-x86/python.exe" -m pip install \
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

## Windows 与 Wine 功能回归

[tests/test_instruction_commit.py](../tests/test_instruction_commit.py) 在两种构建中观察标量跨页写入的故障、停止与重试，逐个访存回调的代码失效，以及 READ_AFTER 的结果、计数和实际续行；同时覆盖四种 SSE 比较的 denormal、x87 精度异常、弹栈、存储和未屏蔽溢出/下溢结果。使用下文相同的宿主和环境运行该文件。READ_AFTER 沿现有 C 注册入口登记，不改变 Python 公开 hook 类型。

[tests/test_uc_state.py](../tests/test_uc_state.py) 使用 Python 标准库 `unittest`。两种构建分别运行，覆盖受管执行、Windows 线程首次 NX 接入和下列状态操作。PE32 还覆盖 AMD64 原生往返。

- 首次内存枚举、迭代期间的范围可见性，以及缓存块内变更 `until` 和多个出口。
- 虚拟寄存器与离线快照、自有 GDTR 的重定位、外部表地址的保留，以及 x87 栈顶 TOP 改变后 ST 与 FP 的对应关系。
- 恢复快照后执行 XMM15 和 x87 算术，保留 YMM15 上半部。CODE hook 中恢复 PC 后只执行目标指令，单独恢复操作数时直接使用新值。

PE32 还使用虚拟段表覆盖同一 Uc 的 CS 写入、仿真远转移、跨模式算术及 CODE hook 停止继续。在相同 PC 改变模式后，用 `count=1` 观察重新译码的指令长度、实际执行结果和下一条 PC。

PE32 的高地址回归使用真实的 4 GiB 以上映射，覆盖显式读写和改权、按逻辑模式枚举、AMD64 受管取指和直接原子操作、在同一 Uc 中恢复 x86 指令以及解除映射与实例回收。

PE32 还在独立子进程内触发 AMD64 HOST 复制的真实访问违例，观察原 PE32 HOST 栈上的未处理异常是否沿系统流程终止该进程。见 [AMD64 HOST 地址访问](modules/L2-runtime/memory/uc_memory.md#amd64-host-地址访问)。

从仓库根目录运行，沿用上文已安装当前项目对应位数绑定的 Windows Python。Windows 使用[部署目录](#部署文件与-windows-启动)中的两个宿主。

```powershell
& "$runtimeRoot\python-x86\python-host.exe" tests/test_uc_state.py
& "$runtimeRoot\python-x64\python-host.exe" tests/test_uc_state.py
```

Wine 沿用[启动 Windows Python](#启动-windows-python)中的环境变量和专用 prefix。

```sh
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" tests/test_uc_state.py
"$wine_root/bin/wine" "$runtime_root/python-x64/python-host.exe" tests/test_uc_state.py
```

### WoW64 功能回归

Windows WoW64 与固定 Wine 分别运行以下 PE32 场景，预期结果沿用各平台实际的分派和返回契约。

| 场景 | 预期外部结果 |
|---|---|
| x86 HOST 从同一 Uc 调用 AMD64 算术例程 | 真实返回帧在受管页触发 NX，往返均经 AMD64 HOST 落点，沿原 x86 HOST 帧继续。同一 Uc 获得交回的 AMD64 寄存器及栈位置。 [CPU 状态用例](../tests/test_uc_state.py) |
| GUEST 在原生执行中切换 x86/AMD64 后触发 NX | 交回进入与 NX 来源同位数的 HOST 落点，沿原 HOST 帧继续，同一 Uc 合入来源有效组。AMD64 GUEST 改写 `R14` 后交回时，x86 HOST 仍可沿原 WoW64 工作帧执行系统调用。 [跨模式用例](../tests/test_wow64_cross_mode.py) |
| 首次 AMD64 受管 NX | PE32 模块 TLS 已发布的线程从原 RIP 开始仿真。Uc 已关闭时复用线程配对，系统交付的有效 AVX 高半部可随 Uc 再次切出。 [线程接入用例](../tests/test_wow64_thread_start.py) |
| TEB 字段保存与安装 | AMD64 GUEST 读写自身栈边界和错误值，交回后 HOST 恢复自己的栈边界和错误值。 [TEB 环境用例](../tests/test_wow64_teb_state.py) |
| AMD64 NT 入口控制正在仿真 AMD64 GUEST 的 PE32 线程 | Suspend 后用 GetContext 读取 Uc 的 GUEST 现场，通过 SetContext 修改后 Resume，观察同一 Uc 消费修改。 [线程控制用例](../tests/test_wow64_thread_control.py) |
| AMD64 仿真故障和系统回调 | 系统沿真实异常及回调链执行，受管入口交回同一 Uc。 [原生故障用例](../tests/test_wow64_native_fault.py) |
| PE32 x86 可警报等待收到 x86 APC | 系统沿原 x86 分派帧执行受管回调，由同一 Uc 仿真。回调返回后，原 `SleepEx` 续行交付 `WAIT_IO_COMPLETION`。 [APC 用例](../tests/test_wow64_apc.py) · [Windows 与固定 Wine 的 APC 恢复路径](windows/wow64.md#apc系统回调与嵌套执行) |
| x64 ntdll 普通调用和直接 syscall | 各入口按自身 ABI 消费参数，未纳入监控的有效服务继续执行，数值相同的服务号按来源 ABI 解释。 [NT 调用用例](../tests/test_wow64_nt_observation.py) |
| 撤 X 页上的 x86 直接系统调用无 handler | 从 x86 可执行入口使用原参数和调用帧。平台实际正常返回时沿原控制流继续，进入受管代码后由同一 Uc 仿真。 [原生入口与续行契约](modules/L2-runtime/api.md#撤-x-指令的原生入口) |
| 撤 X 页上的 AMD64 `SYSCALL` 无 handler | Windows 及启用 syscall user dispatch 的固定 Wine 使用原服务号、寄存器和调用帧。正常回到 `next_pc` 时 RCX 为同一地址，栈及实际结果保留。进入受管代码后由同一 Uc 仿真。 [NT 调用用例](../tests/test_wow64_nt_observation.py) |
| AMD64 NT 操作改写低地址 region 或跨受管范围查询 | 低表更新由 PE32 所有者发布，两种模式读取同一低表。普通及 syscall 查询均返回第一段可见保护连续的页范围。 [NT 内存用例](../tests/test_wow64_nt_memory.py) |
| 一个 Uc 积压失效，另一个 Uc 持续同步 | 暂停的 x86 Uc 恢复时全清一次并读取新代码，活跃的 AMD64 Uc 继续消费区间失效。实际 `FlushInstructionCache` 触发两个 Uc 同步。 [双 Uc 缓存用例](../tests/test_wow64_cache.c) |
| 高地址内存、双表及公开枚举 | 读写和改权使用完整实际地址，枚举范围随同一 Uc 的逻辑模式变化，交付的快照独立于后续更新。 [双表元数据接口](modules/L2-runtime/memory/region.md#双表元数据接口) |

构建 PE32 的 `test_wow64_cache` 目标后，从 `build/x86/src/third_party/unicorn` 运行 `test_wow64_cache.exe`。

完成 [Windows x64 构建配置](#windows-构建)后，在已载入 x64 MSVC 环境的 PowerShell 中从仓库根目录单独运行[双表元数据测试](modules/L2-runtime/memory/region.md#双表元数据接口)。`tests/test_wow64_region.c` 用数值地址验证跨 4 GiB 的登记与分段查询、两种枚举范围以及更新后旧快照的独立性。该目标使用 `EXCLUDE_FROM_ALL`，不进入默认构建或产品。

```powershell
cmake --build build/x64 --target test_wow64_region
.\build\x64\test_wow64_region.exe
```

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
runtime_failure operation=NtRaiseException status=0xc000000d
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

镜像采用 Ubuntu 24.04 `linux/amd64`，安装当前固定 Wine 版本的 Linux 运行依赖，并按 [Wine 指南](#wine-构建与运行)放入修补版 Wine。同时放入 x64 和 x86 两套完整的 Windows Python 目录，在各自目录安装对应 wheel 并生成[专用宿主](#winuc-python-宿主)。两种位数共用镜像和 win64 prefix。任务选择对应位数的 `python-host.exe`，x86 使用新 WoW64。构建镜像时以运行账户初始化干净 prefix。

干净 prefix 保留默认 Wine Mono 初始化，并通过真实 msiexec 静默安装两种架构的配套 Gecko MSI，使任务直接使用镜像中已安装的 HTML 引擎。安装失败使本次镜像构建失败，沿构建进程的退出状态和输出返回。

镜像构建在初始化干净 prefix 后，按 [Wine 原生 DLL 部署清单](#wine-原生-dll-部署清单)复制部署输入。将部署目录作为构建上下文时，x64 `pid.dll` 使用以下指令进入镜像预置的 prefix，供任务新建卷时继承。

```dockerfile
COPY --chown=1000:1000 native-dlls/x64/pid.dll /work/prefix/drive_c/windows/system32/pid.dll
```

Wine 编译产物按固定源码和项目补丁复用。仅更新 WinUc 时替换对应 wheel 和运行文件。Wine 源码或补丁变化时，按 [Wine 构建与运行](#wine-构建与运行) 重新取得源码并构建运行目录。宿主只保留 Wine 指南指定的正式修补运行目录；Docker 构建时将它复制到本次临时构建上下文，构建结束删除该副本，不在部署目录长期保存第二份 Wine。正式镜像从干净 prefix 构建，不继承安装第三方应用的试验前缀。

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

部署方创建本任务的卷和容器，在 `/work/run` 中调用 `/opt/wine/bin/wine`，由选定的 `python-host.exe` 以已提升的 Windows 令牌执行 `/input` 中的分析脚本。Wine 在容器内以 `1000:1000` 运行。样本执行顺序及产物处理由外部 Python 脚本安排。

Python 返回后，入口保存其退出状态，按 [Wine 进程结束命令](#启动-windows-python)结束本 prefix 的 Wine 进程，随后以保存的状态退出。任务默认超时为 180 秒（3 分钟），部署方可按单次任务覆盖。任务时限和人工取消由容器外的调用方执行 `docker stop`；使用有限的停止等待时间，等待结束后由 Docker 强制结束容器。

创建阶段收到人工取消时，调用方等待当前 Docker 资源操作返回，再回收本任务已取得的资源，以取消状态返回；运行阶段的取消先停止容器，再导出文件和回收资源。容器启动前，任务尚未产生运行日志，调用方不在该阶段读取运行日志。

容器停止后，部署方导出 `/work/run/trace`、本次生成的 `/work/run/dumps`、`/work/out` 和容器日志，再删除本任务容器及命名卷。跨进程写入归档使用[归档时的当前工作目录](modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)；任务改变工作目录时，外部分析脚本负责将对应 `dumps` 归集到 `/work/out`，随产物导出。`docker cp` 支持从已停止容器导出文件，见 [Docker container cp](https://docs.docker.com/reference/cli/docker/container/cp/)。实际导出失败时保留容器和卷，向调用方返回失败。
