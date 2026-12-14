# Build the Windows backend, then package its matching Python binding and DLL.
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
