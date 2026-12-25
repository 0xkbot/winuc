# Windows PowerShell entry for the x86 WinUc Python host.
param([Parameter(Mandatory = $true)][string]$PythonDir)
$ErrorActionPreference = 'Stop'

$python = Join-Path $PythonDir 'python.exe'
& $python (Join-Path $PSScriptRoot 'make-python-host.py') $python
exit $LASTEXITCODE
