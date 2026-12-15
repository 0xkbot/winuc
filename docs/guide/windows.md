# Windows 安装与启动

[使用指南](README.md) · [项目设计](../README.md)

运行机需要所构建 DLL 使用的 Visual C++ Runtime 和 UCRT。运行库按目标位数部署，版本要求见 [Microsoft Visual C++ Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170)。

## x86 Python 宿主

在 Windows 上，从仓库根目录对完整的 32 位 Python 安装目录运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/make-x86-host.ps1 `
    -PythonDir 'C:\Python-x86'
```

脚本在同目录生成 `python-host.exe`，清除该副本的 `IMAGE_DLLCHARACTERISTICS_NX_COMPAT`；其余 Python 文件继续使用原目录内容。Windows WoW64 和 Wine 新 WoW64 的 x86 启动命令均使用这个宿主。机制依据见[平台约束](../exception.md#平台约束)。

## 部署文件与 Windows 启动

将 wheel、完整 Windows Python 和分析脚本放到独立部署目录。分别向各自位数的 Python 安装 wheel；绑定和 DLL 由 pip 一起安装，不再单独放置。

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

### 嵌入式 Python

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

`._pth` 中的相对路径以该文件所在目录为基准，依据见 [Python 路径初始化](https://docs.python.org/3.12/library/sys_path_init.html#pth-files)。安装后，绑定直接加载自身 `lib` 子目录中的 DLL。已经安装 wheel 的整个 Python 目录可以复制到[Wine 部署目录](wine.md#启动-windows-python)。
