# 签名生成器（docs/modules/L2-runtime/api.md#签名生成器）：以指定的 libclang 分组解析 SDK 入口，
# 输出目标位数的签名表源文件。由 CMake 在 MSVC 构建环境中调用（include 路径取 INCLUDE）。
# 用法：powershell -File scripts/gen-sigdb.ps1 -Arch x64|x86 -Libclang <libclang.dll> -Groups <分组目录> -Out <sigdb_x64.c>
# 独立 AMD64 日志图使用 -Arch x64 -Wow64NT，保留完整查询键以 Nt 或 Zw 开头的签名。
# 参数 Arch：选择目标 MSVC ABI（x64 或 x86），决定 Clang 目标与指针宽度。
# 参数 Libclang：64 位 PowerShell 加载的 libclang.dll 路径。
# 参数 Groups：按 C/C++ 源文件分组采集 SDK 声明的目录。
# 参数 Out：生成 C 源文件的路径，同目录也写入 sigdb_exports.h。
# 参数 Wow64NT：仅纳入完整查询键以 Nt 或 Zw 开头的签名。
param(
    [Parameter(Mandatory = $true)][string]$Arch,
    [Parameter(Mandatory = $true)][string]$Libclang,
    [Parameter(Mandatory = $true)][string]$Groups,
    [Parameter(Mandatory = $true)][string]$Out,
    [switch]$Wow64NT
)
$ErrorActionPreference = 'Stop'
# x64 libclang 只能由 64 位进程加载；构建工具（VS BuildTools 的 32 位 cmake / ninja）拉起的是 SysWOW64 的
# 32 位 PowerShell，此时经 Sysnative 改由 64 位 PowerShell 重新执行本脚本。
if (-not [Environment]::Is64BitProcess) {
    $selection = @()
    if ($Wow64NT) { $selection += '-Wow64NT' }
    & "$env:SystemRoot\Sysnative\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath `
        -Arch $Arch -Libclang $Libclang -Groups $Groups -Out $Out @selection
    exit $LASTEXITCODE
}

# Windows PowerShell 5.1 的 Add-Type 使用 C# 5 编译器：不使用字符串插值、out var 等新语法。
Add-Type -Path (Join-Path $PSScriptRoot "sigdb\generator.cs")
$target = @{ x64 = 'x86_64-pc-windows-msvc'; x86 = 'i686-pc-windows-msvc' }[$Arch]
$pointer = @{ x64 = 8; x86 = 4 }[$Arch]
# 管道筛选器接收 INCLUDE 拆分后的单个目录项 $_，保留非空路径。
$includes = @($env:INCLUDE -split ';' | Where-Object { $_ -ne '' })
exit [SigdbGenerator]::Run((Resolve-Path $Libclang).Path, (Resolve-Path $Groups).Path, $Out, $target, $pointer, $includes, $Wow64NT.IsPresent)
