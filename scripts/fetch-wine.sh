#!/usr/bin/env bash
# 从官方 rc2 源码和固定上游增量取得 master，再应用项目补丁；已有源码由调用方管理替换。
# 参数 $1：解包源码和应用补丁的目标目录，默认 src/third_party/wine。
# 环境变量 WINE_SOURCE_URL：覆盖归档下载地址，默认取用 Wine 官方 12.0-rc2 归档。
set -e -o pipefail
project_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
wine_source=${1:-"$project_root/src/third_party/wine"}
wine_ref=ebef8a7e271b403529f7f757c1e3e9e699165ff9
wine_url=${WINE_SOURCE_URL:-https://dl.winehq.org/wine/source/12.0/wine-12.0-rc2.tar.xz}
download_work=$(mktemp -d)
# 退出回调清理下载临时目录。传给 Python 的第一个参数是本次创建的目录路径。
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$download_work"' EXIT
mkdir -p "$wine_source"
aria2c -x 16 -s 16 -k 1M --file-allocation=none --dir="$download_work" --out=wine.tar.xz "$wine_url"
tar -xJf "$download_work/wine.tar.xz" --strip-components=1 -C "$wine_source"
curl -fL "https://github.com/wine-mirror/wine/compare/wine-12.0-rc2...$wine_ref.diff" | patch --no-backup-if-mismatch -d "$wine_source" -p1
shopt -s globstar
for stage in amd64-exception-flags wow64-apc-continue registry-output peb-affinity; do
    for patch_file in "$project_root/patches/wine/$stage"/**/*.patch; do
        patch --no-backup-if-mismatch -d "$wine_source" -p1 < "$patch_file"
    done
done
