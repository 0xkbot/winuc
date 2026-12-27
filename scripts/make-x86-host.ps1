# Windows PowerShell entry for the x86 WinUc Python host.
# 参数 PythonDir：包含 x86 python.exe 的目录，生成的 python-host.exe 位于同目录。
param([Parameter(Mandatory = $true)][string]$PythonDir)
$ErrorActionPreference = 'Stop'

$python = Join-Path $PythonDir 'python.exe'
& $python (Join-Path $PSScriptRoot 'make-python-host.py') $python
exit $LASTEXITCODE
