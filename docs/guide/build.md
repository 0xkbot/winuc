# 构建 DLL 与 Python wheel

[使用指南](README.md) · [项目设计](../README.md)

## 构建环境

构建机需要准备以下工具和运行文件：

- Git、CMake 3.20 或以上、Ninja，以及 Windows PowerShell。
- MSVC x64/x86 工具、MASM 和 Windows SDK。
- 同一套 LLVM 中的 `bin/clang-cl.exe` 和 `bin/libclang.dll`。签名生成器通过 64 位 PowerShell 加载 x64 libclang，目标位数由构建参数选择。
- 带 pip 的 Windows Python，用于构建和安装 wheel。运行时保留 Windows Python 的完整目录；嵌入式发行按 [Windows 安装](windows.md#嵌入式-python)配置 `._pth` 文件。

运行机需要所构建 DLL 使用的 Visual C++ Runtime 和 UCRT。运行库按目标位数部署，版本要求见 [Microsoft Visual C++ Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170)。

## Windows 构建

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

### 编译模式与关键选项

[`scripts/build.ps1`](../../scripts/build.ps1) 使用 Ninja 单配置生成器，固定设置 `CMAKE_BUILD_TYPE=RelWithDebInfo`，生成带调试信息的优化构建。构建和 wheel 打包共用此配置；脚本没有单独选择 Debug / Release 的参数。配置含义见 [CMake 构建类型](https://cmake.org/cmake/help/latest/variable/CMAKE_BUILD_TYPE.html)。

C 编译器固定为 clang-cl，汇编使用 MASM，链接使用 MSVC `link.exe`。clang-cl 的 `returns_twice` 属性参与 Unicorn 执行循环的寄存器分配，原因见 [runtime 的专用跳转](../runtime/translation.md#x64-跳转缓冲区)；本项目不支持改用 MSVC cl 构建。

| `-Arch` | `vcvarsall.bat` 参数 | C 目标选项 | 汇编器 | 构建目录 |
|---|---|---|---|---|
| `x64` | `x64` | 使用 x64 工具链默认目标 | `ml64.exe` | `build/x64` |
| `x86` | `x64_x86` | `-m32` | `ml.exe` | `build/x86` |

两种目标共用根目录 [`CMakeLists.txt`](../../CMakeLists.txt) 中的后端选项。二开 C 源码使用 `/clang:-std=gnu11`；`/W4 -Wswitch-enum -Werror` 将告警和闭集枚举遗漏作为编译错误，`-Wno-unused-parameter` 允许同原型 handler 保留未使用的形参。Windows 目标宏为 `_WIN32_WINNT=0x0A00`、`WIN32_LEAN_AND_MEAN`、`UNICODE` 和 `_UNICODE`。这些语言和告警选项不扩大到第三方未修改源码。

以下选项参与执行与异常契约，均由 CMake 自动设置：

| 范围 | 选项 | 作用 |
|---|---|---|
| `src/backend/common_access.c`、`src/backend/handlers/thread.c` | `/clang:-fno-builtin-memcpy` | 禁止将显式 `memcpy` 调用作为内建函数展开；线程 CONTEXT 访问借此保留实际被调函数帧，让访存异常进入调用方的局部 SEH |
| `src/backend/runtime/execute.c` | `/clang:-fno-builtin-memcmp` | 保留标准 `memcmp` 的实际调用，让代码页比较的实际访存异常进入所属局部 SEH |
| PE32 内嵌的 AMD64 C 源文件 | `/clang:-fno-builtin` | 由根目录的自定义命令单独编译，生成 AMD64 对象 |
| 上述共源编译及真实 WoW64 适配的 AMD64 C 源文件 | `/EHa` | 启用异步异常处理；嵌入 AMD64 编译统一定义 `UC_WIN_NATIVE64`，同源接口以对应 ABI 的内部链接名调用 |
| 链接 | `/INCREMENTAL:NO` | 禁用增量链接，汇编导出的陷阱桩与探测指令标号必须指向真实指令，不能由 ILT 跳板替代 |
| x86 的 `common_native_x86.asm`、`runtime/context_x86.asm`、`loader/tls_x86.asm` | `/safeseh` | 生成与 x86 SafeSEH 兼容的汇编对象 |

`common_access.c` 当前通过独立的 `copy_bytes` 函数执行字节拷贝，函数内部使用 `__movsb`；其实际调用帧由 `noinline` 保留，不依赖标准 `memcpy` 调用。上表仍列出 CMake 对该文件配置的选项。

`-fno-builtin-memcpy` / `-fno-builtin-memcmp` 只用于表内文件，不关闭整个后端的优化。访存结果的处理边界见 [common](../common/access.md#访存与参数)。选项定义见 [Clang 内建函数选项](https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fno-builtin)、[MSVC 增量链接](https://learn.microsoft.com/en-us/cpp/build/reference/incremental-link-incrementally?view=msvc-170)与 [SafeSEH](https://learn.microsoft.com/en-us/cpp/build/reference/safeseh-image-has-safe-exception-handlers?view=msvc-170)。

表内的 `common_access.c` 由根目录的 `ucwin_backend` 编译，`handlers/thread.c` 和 `runtime/execute.c` 由 Unicorn 子目录的 `unicorn` 与 `unicorn_static` 目标编译。构建 PE32 时，根目录的自定义命令先编译内嵌的 AMD64 源文件，再用 `scripts/pack-native-object.ps1` 将每个 `.amd64.obj` 打包成 `.native.obj`。`ucwin_native64` 汇集这些外部对象，两个 Unicorn 目标将它们纳入构建。

### 构建 Python wheel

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
unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl
unicorn-2.1.4+winuc.1-py3-none-win32.whl
```

分发名和导入包名均保留 `unicorn`。`2.1.4+winuc.1` 是本项目分发版本，底层 Unicorn API 版本仍为 2.1.4。wheel 包含完整 Python 绑定、对应位数的 `unicorn/lib/unicorn.dll` 以及上游许可文件；通过绑定现有的包内查找路径加载 DLL。标签采用 [wheel 平台标签](https://packaging.python.org/en/latest/specifications/platform-compatibility-tags/)，分发版本采用[本地版本标识](https://packaging.python.org/en/latest/specifications/version-specifiers/#local-version-identifiers)，供离线安装或内部包源使用。

安装 wheel 不需要 MSVC、LLVM 或源代码，也不需要设置 `PYTHONPATH`、`LIBUNICORN_PATH`。Python 接口和执行控制方式不随安装形式变化。

## 工具路径与脚本编码

构建脚本通过 `-LLVMDir` 指定 LLVM 安装目录，默认使用 `build\llvm`；通过 `-VCVars` 指定 MSVC 环境脚本，默认使用 `C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat`。这两个参数应按构建机的实际路径设置。如果已经下载过 Unicorn 源码，应自行管理该目录的更新，不再重复运行获取命令。编译选项见[编译模式与关键选项](#编译模式与关键选项)。

PowerShell 脚本保存为带 BOM 的 UTF-8，使 Windows PowerShell 5.1 按 UTF-8 解析其中的中文；无 BOM 时该引擎使用系统 ANSI 代码页，见 [Microsoft 编码说明](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_character_encoding#the-byte-order-mark)。
