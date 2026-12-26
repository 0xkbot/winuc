# 新检出直接克隆 Unicorn 2.1.4 并按顺序应用补丁；已有克隆由调用方管理。
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'src/third_party/unicorn'
$patchRoot = Join-Path $root 'patches/unicorn'
$tag = '2.1.4'
# 按阶段应用，阶段内的每个补丁对应一个上游源文件。
$stages = @('eager-jit', 'win-integration', 'code-hook-size', 'win-vex')
git clone --quiet --depth 1 --branch $tag https://github.com/unicorn-engine/unicorn.git $dir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
foreach ($stage in $stages) {
    $patches = Get-ChildItem -LiteralPath (Join-Path $patchRoot $stage) -Recurse -File -Filter '*.patch' |
        Sort-Object FullName
    foreach ($patch in $patches) {
        git -C $dir apply --whitespace=nowarn $patch.FullName
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    Write-Host "Applied Unicorn $stage patches"
}
