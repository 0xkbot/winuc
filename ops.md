# ops：构建、部署与 Python 使用

本文介绍如何构建、部署 WinUc，以及如何在 Python 分析脚本中使用它。项目定位和状态所有权见[设计入口](docs/README.md)，执行与初始化契约见 [runtime](docs/runtime.md)。WinUc 封装 UC 并增加 Windows API 复用能力，脚本通过同一个对象执行、停止、读取和修改状态，然后继续执行。

## 环境与目录

Unicorn 固定为 **2.1.4**。构建得到的后端是 Windows DLL，在 Windows 或 Wine 中，由与它同位数的 Windows Python 加载。

| 目标 | Python 宿主 | 后端产物 | 初始化模式 |
|---|---|---|---|
| Windows / Wine x64 | x64 Windows Python | x64 `unicorn.dll` | `UC_MODE_64` |
| Windows WoW64 / Wine 11 新 WoW64 x86 | x86 Windows `python-host.exe` | x86 `unicorn.dll` | `UC_MODE_32` |

x86 Python 宿主由下文的脚本生成。宿主在 DEP、异常分派和 CET 方面的要求见[平台约束](docs/exception.md#平台约束)。Wine 环境使用包含本项目现场修复的 Wine 11.0；x64 和新 WoW64 x86 共用一个 x64 Unix 运行目录。

构建机需要准备以下工具和运行文件：

- Git、CMake 3.20 或以上、Ninja，以及 Windows PowerShell。
- MSVC x64/x86 工具、MASM 和 Windows SDK。
- 同一套 LLVM 中的 `bin/clang-cl.exe` 和 `bin/libclang.dll`。签名生成器通过 64 位 PowerShell 加载 x64 libclang，目标位数由构建参数选择。
- 带 pip 的 Windows Python，用于构建和安装 wheel。运行时保留 Windows Python 的完整目录；嵌入式发行按部署节配置 `._pth` 文件。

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

[`scripts/build.ps1`](scripts/build.ps1) 使用 Ninja 单配置生成器，固定设置 `CMAKE_BUILD_TYPE=RelWithDebInfo`，生成带调试信息的优化构建。构建和 wheel 打包共用此配置；脚本没有单独选择 Debug / Release 的参数。配置含义见 [CMake 构建类型](https://cmake.org/cmake/help/latest/variable/CMAKE_BUILD_TYPE.html)。

C 编译器固定为 clang-cl，汇编使用 MASM，链接使用 MSVC `link.exe`。clang-cl 的 `returns_twice` 属性参与 Unicorn 执行循环的寄存器分配，原因见 [runtime 的专用跳转](docs/runtime.md#x64-跳转缓冲区)；本项目不支持改用 MSVC cl 构建。

| `-Arch` | `vcvarsall.bat` 参数 | C 目标选项 | 汇编器 | 构建目录 |
|---|---|---|---|---|
| `x64` | `x64` | 使用 x64 工具链默认目标 | `ml64.exe` | `build/x64` |
| `x86` | `x64_x86` | `-m32` | `ml.exe` | `build/x86` |

两种目标共用根目录 [`CMakeLists.txt`](CMakeLists.txt) 中的后端选项。二开 C 源码使用 `/clang:-std=gnu11`；`/W4 -Wswitch-enum -Werror` 将告警和闭集枚举遗漏作为编译错误，`-Wno-unused-parameter` 允许同原型 handler 保留未使用的形参。Windows 目标宏为 `_WIN32_WINNT=0x0A00`、`WIN32_LEAN_AND_MEAN`、`UNICODE` 和 `_UNICODE`。这些语言和告警选项不扩大到第三方未修改源码。

以下选项参与执行与异常契约，均由 CMake 自动设置：

| 范围 | 选项 | 作用 |
|---|---|---|
| `src/backend/common.c`、`src/backend/handlers/thread.c` | `/clang:-fno-builtin-memcpy` | 保留标准 `memcpy` 的实际调用，让必要拷贝、观察读取和 CONTEXT 访问中的实际访存异常沿被调函数帧进入各自的局部 SEH |
| `src/backend/runtime/execute.c` | `/clang:-fno-builtin-memcmp` | 保留标准 `memcmp` 的实际调用，让代码页比较的实际访存异常进入所属局部 SEH |
| 链接 | `/INCREMENTAL:NO` | 禁用增量链接，汇编导出的陷阱桩与探测指令标号必须指向真实指令，不能由 ILT 跳板替代 |
| x86 的 `runtime/context_x86.asm`、`loader/tls_x86.asm` | `/safeseh` | 生成与 x86 SafeSEH 兼容的汇编对象 |

`-fno-builtin-memcpy` / `-fno-builtin-memcmp` 只用于表内文件，不关闭整个后端的优化；访存结果的处理边界见 [common](docs/common.md#访存与参数)。选项定义见 [Clang 内建函数选项](https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fno-builtin)、[MSVC 增量链接](https://learn.microsoft.com/en-us/cpp/build/reference/incremental-link-incrementally?view=msvc-170)与 [SafeSEH](https://learn.microsoft.com/en-us/cpp/build/reference/safeseh-image-has-safe-exception-handlers?view=msvc-170)。

`common.c` 由根目录的 `ucwin_backend` 目标编译，其余表内 C 文件由 Unicorn 子目录的目标编译；CMake 的源文件选项分别设置在对应目标所在目录。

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

### x86 Python 宿主

在 Windows 上，对完整的 32 位 Python 安装目录运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/make-x86-host.ps1 `
    -PythonDir 'C:\Python-x86'
```

脚本在同目录生成 `python-host.exe`，清除该副本的 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT`；其余 Python 文件继续使用原目录内容。Windows WoW64 和 Wine 新 WoW64 的 x86 启动命令均使用这个宿主。机制依据见[平台约束](docs/exception.md#平台约束)。

## 部署文件与 Windows 启动

将 wheel、完整 Windows Python 和分析脚本放到独立部署目录。分别向各自位数的 Python 安装 wheel；绑定和 DLL 由 pip 一起安装，不再单独放置。

```text
runtime/
├── wheels/
│   ├── unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl
│   └── unicorn-2.1.4+winuc.1-py3-none-win32.whl
├── python-x64/python.exe
├── python-x86/python-host.exe
└── app/
    ├── basic.py
    ├── dll_init.py
    └── sample.dll
```

`basic.py` 和 `dll_init.py` 的内容见下文。将 `sample.dll` 换成对应位数的实际样本。运行时从部署目录启动，日志也写入该工作目录。

Windows x64 安装并运行：

```powershell
$runtimeRoot = 'C:\winuc-runtime'
Set-Location $runtimeRoot
& "$runtimeRoot\python-x64\python.exe" -m pip install `
    .\wheels\unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl
& "$runtimeRoot\python-x64\python.exe" app/basic.py
```

Windows WoW64 x86 安装并运行：

```powershell
& "$runtimeRoot\python-x86\python-host.exe" -m pip install `
    .\wheels\unicorn-2.1.4+winuc.1-py3-none-win32.whl
& "$runtimeRoot\python-x86\python-host.exe" app/basic.py
```

### 嵌入式 Python

嵌入式 Python 的安装目录可以通过另一份同位数、带 pip 的 Windows Python 写入。例如，向 x64 嵌入式目录安装：

```powershell
& 'C:\Python-x64\python.exe' -m pip install `
    --target "$runtimeRoot\python-x64\Lib\site-packages" `
    .\wheels\unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl
```

x86 对应使用带 pip 的 32 位解释器、x86 目标目录和 win32 wheel。以嵌入式 CPython 3.12 为例，在各自 Python 目录的 `python312._pth` 中保留标准库路径，并加入安装目录：

```text
python312.zip
.
Lib\site-packages
```

`._pth` 中的相对路径以该文件所在目录为基准，依据见 [Python 路径初始化](https://docs.python.org/3.12/library/sys_path_init.html#pth-files)。安装后，绑定直接加载自身 `lib` 子目录中的 DLL。已经安装 wheel 的整个 Python 目录可以复制到下文的 Wine 部署目录。

## Wine 部署

### 构建隔离 Wine

Linux 构建机需要准备 Wine 的构建依赖、x86/x64 PE 编译器和链接器，以及同一 Wine 11.0 发行的基础运行目录。基础目录的默认位置为 `/opt/wine-stable`。

从仓库根目录执行：

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

输出为 `build/wine-context/install`。脚本从基础发行复制运行文件，再安装本项目修改的 `ntdll.so` 和 `wow64.dll`。修复范围见 [Wine 现场修复](docs/exception.md#wine-11-新-wow64-现场修复)。构建期间不使用该输出目录运行 Wine。

源码目录、工作目录和基础运行目录也可以通过参数显式指定：

```sh
bash scripts/build-wine.sh src/third_party/wine build/wine-context /opt/wine-stable
```

已有 Wine 源码由调用方管理更新。首次获取时，可以通过 `WINE_SOURCE_URL` 指定 Wine 11.0 发布包的镜像 URL。

### 启动 Windows Python

将上文部署目录放到 Linux 的 `build/runtime`。已经装好 wheel 的 Windows Python 可以直接运行；需要在 Wine 中安装时，使用带 pip 的 Windows Python。以下命令从仓库根目录开始，使用专用 Wine prefix：

```sh
repo_root="$PWD"
wine_root="$repo_root/build/wine-context/install"
runtime_root="$repo_root/build/runtime"
export WINEPREFIX="$repo_root/build/wine-prefix"
export WINEARCH=win64

"$wine_root/bin/wineboot" -u
cd "$runtime_root"
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.1-py3-none-win_amd64.whl
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" app/basic.py
```

同一 prefix 下安装并运行新 WoW64 x86：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.1-py3-none-win32.whl
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" app/basic.py
```

使用已装好 wheel 的嵌入式 Python 时，直接执行对应的 `app/basic.py` 启动命令。

每个独立样本任务使用独立的 Python 进程。要结束整个隔离环境中的任务，对上述专用 prefix 执行：

```sh
"$wine_root/bin/wineserver" -k
"$wine_root/bin/wineserver" -w
```

这会结束该 prefix 的全部进程。需要重建 Windows 环境时，在这些进程结束后删除该 prefix 目录，再运行 `wineboot -u`。

## Python 初始化与常用接口

```python
from unicorn import WinUc, UC_MODE_64

u = WinUc(UC_MODE_64)                        # 只建立 Windows 接管实例
# 或者：u = WinUc(UC_MODE_64, path="sample.dll", base=0)
```

`mode` 必须与 Windows Python 的位数一致。`path` 可以是 EXE 或 DLL 的路径。`base=0` 表示由 Windows 选择地址，非零值表示请求指定的装载基址。可选的 `cpu` 参数用于在首次 CPU 操作前配置 Unicorn CPU 型号。

初始化不执行样本入口、初始 TLS callback 或 DLL 入口。`u.win_info` 包含：

| 字段 | 脚本用途 |
|---|---|
| `image_base` | 实际映像基址 |
| `entry` | PE 入口的实际地址。对 DLL 而言，这是包含 CRT 初始化的 PE 入口例程 |
| `tls_callbacks` | 当前 TLS callback 数组的实际地址。按样本的指针宽度读取，零指针表示数组结束 |
| `sp` | 初始调用栈位置 |
| `return_address` | 初始调用帧中的返回边界，可作为 `emu_start` 的 `until` |

未装载样本时前三项为零。`sp` 和 `return_address` 是初始化结果，运行过程中不随当前 CPU 改变。

| 方法 | 使用方式 |
|---|---|
| `emu_start(begin, until, timeout=0, count=0)` | 从 `begin` 执行；`until` 在到达地址时停止；`timeout` 单位为微秒，`count` 限制仿真指令数；`timeout`、`count` 为零时不设置对应限制 |
| `emu_stop()` | 请求停止当前执行。返回脚本后，读取当前 PC，并在下一次 `emu_start` 中传入继续地址 |
| `reg_read` / `reg_write`、批量版本 | 读取和修改同一 Uc CPU 的寄存器 |
| `context_save` / `context_restore` | 保存和恢复 CPU 现场，不恢复 Windows 对象、原生调用栈或进程内存 |
| `mem_map` / `mem_read` / `mem_write` | 在真实进程地址空间中分配或读写内存，原生 API 与仿真访问同一地址的数据 |
| `mem_protect` / `mem_unmap` / `mem_regions` | 修改内存保护、撤销页面提交或枚举样本内存。真实地址适配见[接管内存接口](docs/region.md#接管内存接口) |
| `hook_add` / `hook_del` | 添加和删除用户 hook，CODE/MEM hook 观察样本的仿真执行 |
| `ctl_remove_cache` / `ctl_flush_tb` | 使用同一实例的翻译缓存控制能力 |

`mem_map` 示例中的地址必须位于本进程可分配的范围内，实际地址冲突以 `UcError` 返回。`mem_unmap` 撤销页面提交，但保留地址范围（reservation）直到所属实例关闭；同一实例可以在该范围内重新提交页面。WinUc 的真实地址模型不使用 `mem_map_ptr` 或 MMIO，这些入口当前返回 `UC_ERR_ARG`。

`count` 不计入原生 Windows 指令。`timeout` 从本次公开执行调用开始计时。原生 API 阻塞期间，后端保留停止请求，待控制返回后端后再处理。

公开执行返回前，后端暂停样本线程集合中的目标线程，并保存本次真实挂起操作对应的句柄；继续执行时，再按保存的集合恢复线程。Python 调用线程不会仅因调用过 WinUc 就被加入样本暂停集合。具体边界见 [runtime](docs/runtime.md#执行入口与宿主续行)。

公开仿真调用发生错误时，Python 抛出 `UcError`，其 `errno` 对应相应的 `UC_ERR_*`。Python hook 抛出的异常也会经原绑定返回脚本。绑定使用原有的 finalizer 释放实例的底层句柄，没有新增 `close()` 方法。一次停止不会释放实例；完整任务的资源生命周期以所属 Python 进程结束为边界。

## 示例：停止、修改与继续

保存为 `app/basic.py`。同一份代码按当前 Windows Python 的指针宽度选择 x64 或 x86 模式。

```python
import struct
from unicorn import WinUc, UC_MODE_32, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import UC_X86_REG_EAX, UC_X86_REG_EIP, UC_X86_REG_RIP

is64 = struct.calcsize("P") == 8
pc = UC_X86_REG_RIP if is64 else UC_X86_REG_EIP
u = WinUc(UC_MODE_64 if is64 else UC_MODE_32)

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

## 示例：脚本安排 TLS 与 DLL 初始化

将以下代码保存为 `app/dll_init.py`，运行时传入与 Python 同位数的 DLL 路径。这个例子依次执行初始 TLS callbacks 和 PE DLL 入口，调用参数中的 reason 为 `DLL_PROCESS_ATTACH`。执行次序由脚本明确安排。EXE 入口不使用 DLL 的三个参数，脚本应按目标入口的约定准备调用。

参数定义见 Microsoft 的 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain) 和 [PE TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)。x64 的三个整数参数分别写入 RCX、RDX 和 R8；初始栈已留出寄存器参数所需的栈空间（shadow space），并满足函数入口的对齐要求，见 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170)。x86 的三个参数则写在栈上的返回地址之后。

```python
import struct
import sys
from unicorn import WinUc, UC_MODE_32, UC_MODE_64
from unicorn.x86_const import (
    UC_X86_REG_EAX, UC_X86_REG_ESP, UC_X86_REG_RSP,
    UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8,
)

width = struct.calcsize("P")
is64 = width == 8
u = WinUc(UC_MODE_64 if is64 else UC_MODE_32, path=sys.argv[1])
info = u.win_info
sp = UC_X86_REG_RSP if is64 else UC_X86_REG_ESP

def call_attach(target):
    # 准备一次新的三参数调用；不用于接续暂停中的函数。
    u.reg_write(sp, info.sp)
    u.mem_write(info.sp, info.return_address.to_bytes(width, "little"))
    args = (info.image_base, 1, 0)
    if is64:
        for reg, value in zip((UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8), args):
            u.reg_write(reg, value)
    else:
        u.mem_write(info.sp + width, struct.pack("<III", *args))
    u.emu_start(target, info.return_address)

cursor = info.tls_callbacks
if cursor:
    while True:
        callback = int.from_bytes(u.mem_read(cursor, width), "little")
        if callback == 0:
            break
        call_attach(callback)
        cursor += width

if info.entry:
    call_attach(info.entry)
    print("DLL entry BOOL:", u.reg_read(UC_X86_REG_EAX))
```

Windows x64 在上述环境变量设置后运行：

```powershell
& "$runtimeRoot\python-x64\python.exe" app/dll_init.py app/sample.dll
```

Wine x64 在对应 x64 DLL 路径设置后运行：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" app/dll_init.py app/sample.dll
```

DLL 入口 BOOL 为零时，表示该次初始化失败，由调用脚本决定后续动作。此例只完成所列初始化调用；后续导出函数的参数、调用约定和执行位置由使用该 DLL 的脚本设置。

## 日志

在第一次 WinUc 初始化前选定进程工作目录。后端在该目录建立 `trace`，包含每线程的 `<pid>-<tid>.log` 和后端自身失败的 `runtime-fault.log`。初始化后样本改变工作目录不会改变日志目的地。

默认开启格式化 API 参数及结果日志。需要关闭这部分输出时，在启动 Python 前设置 `UNICORN_WIN_LOG_CALLS=0`；干预记录仍开启。详细格式和生命周期见 [trace](docs/trace.md#职责与输出)。
