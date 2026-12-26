# Build the Windows backend, then package its matching Python binding and DLL.
# 参数 Arch：选择后端的目标架构和 wheel 平台（x86 或 x64）。
# 参数 Python：运行 Python 打包脚本的解释器路径或命令名。
# 参数 LLVMDir：转交后端构建使用的 LLVM 安装目录。
# 参数 VCVars：转交后端构建使用的 vcvarsall.bat 路径。
param(
    [Parameter(Mandatory = $true)][string]$Arch,
    [string]$Python = 'python',
    [string]$LLVMDir = "$PSScriptRoot\..\build\llvm",
    [string]$VCVars = 'C:\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'
)
$ErrorActionPreference = 'Stop'
& powershell -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\build.ps1" `
    -Arch $Arch -LLVMDir $LLVMDir -VCVars $VCVars
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $Python "$PSScriptRoot\package-python.py" --arch $Arch
exit $LASTEXITCODE
