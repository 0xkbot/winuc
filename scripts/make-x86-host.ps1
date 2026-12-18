# 生成 WoW64 x86 承载宿主：在 32 位 Python 目录内复制 python.exe 为 python-host.exe，
# 并清除 PE 可选头 DllCharacteristics 的 IMAGE_DLLCHARACTERISTICS_NX_COMPAT（0x0100）。
# 依据见 docs/design/runtime/exception.md#平台约束。用法：scripts\make-x86-host.ps1 -PythonDir <32 位 Python 目录>
param([Parameter(Mandatory = $true)][string]$PythonDir)
$ErrorActionPreference = 'Stop'

$source = Join-Path $PythonDir 'python.exe'
$target = Join-Path $PythonDir 'python-host.exe'
$bytes = [IO.File]::ReadAllBytes($source)
$pe = [BitConverter]::ToInt32($bytes, 0x3C)
$offset = $pe + 24 + 70   # Signature(4) + FileHeader(20) + OptionalHeader.DllCharacteristics(70)
$value = [BitConverter]::ToUInt16($bytes, $offset)
$cleared = $value -band 0xFEFF
$bytes[$offset] = [byte]($cleared -band 0xFF)
$bytes[$offset + 1] = [byte]($cleared -shr 8)
[IO.File]::WriteAllBytes($target, $bytes)
'{0}: DllCharacteristics 0x{1:x4} -> 0x{2:x4}' -f $target, $value, $cleared
