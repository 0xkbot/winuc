# 新检出直接克隆 Unicorn 2.1.4 并按顺序应用补丁；已有克隆由调用方管理。
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'src\third_party\unicorn'
$tag = '2.1.4'
# 应用顺序：win-integration 依赖前两份补丁的内部改动；memory-hooks（cputlb.c 接管实例写路径）引用 win-integration 引入的 runtime.h 声明。
$patches = @(
    'unicorn-eager-jit.patch',
    'unicorn-code-hook-size.patch',
    'unicorn-win-integration.patch',
    'unicorn-memory-hooks.patch'
)
git clone --quiet --depth 1 --branch $tag https://github.com/unicorn-engine/unicorn.git $dir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
foreach ($p in $patches) {
    $file = Join-Path $root "patches\$p"
    git -C $dir apply --whitespace=nowarn $file
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "applied: $p"
}
