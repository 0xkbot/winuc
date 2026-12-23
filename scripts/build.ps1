# 构建入口：在对应 MSVC 环境中以 clang-cl + Ninja 配置并构建一种位数。
# 用法：powershell -File scripts/build.ps1 -Arch x64|x86 [-LLVMDir <目录>] [-VCVars <脚本>] [-Clean]
param(
    [Parameter(Mandatory = $true)][string]$Arch,
    [string]$LLVMDir = "$PSScriptRoot\..\build\llvm",
    [string]$VCVars = 'C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat',
    [string]$UnicornSourceDir = "$PSScriptRoot\..\src\third_party\unicorn",
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build\$Arch"
$vcArch = @{ x64 = 'x64'; x86 = 'x64_x86' }[$Arch]
$llvm = Join-Path $LLVMDir 'bin'
$target = @{ x64 = ''; x86 = '-m32' }[$Arch]
$masm = @{ x64 = 'ml64.exe'; x86 = 'ml.exe' }[$Arch]
if ($Clean) { Remove-Item -Recurse -Force $build }
New-Item -ItemType Directory -Force $build | Out-Null
$cfg = "cmake -S `"$root`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo " +
       "-DCMAKE_C_COMPILER=`"$llvm\clang-cl.exe`" -DCMAKE_C_FLAGS=`"$target`" " +
       "-DCMAKE_ASM_MASM_COMPILER=$masm -DCMAKE_LINKER=link.exe " +
       "-DUC_WIN_UNICORN_SOURCE_DIR=`"$UnicornSourceDir`" " +
       "-DUC_WIN_LIBCLANG=`"$llvm\libclang.dll`""
$cmd = "set `"PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%`" && `"$vcvars`" $vcArch >nul && $cfg && cmake --build `"$build`""
cmd /c $cmd
exit $LASTEXITCODE
