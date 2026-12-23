#!/usr/bin/env bash
# 从官方 rc2 源码和固定上游增量取得 master，再应用项目补丁；已有源码由调用方管理替换。
set -e -o pipefail
project_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
wine_source=${1:-"$project_root/src/third_party/wine"}
wine_ref=ebef8a7e271b403529f7f757c1e3e9e699165ff9
wine_url=${WINE_SOURCE_URL:-https://dl.winehq.org/wine/source/12.0/wine-12.0-rc2.tar.xz}
download_work=$(mktemp -d)
trap 'python3 -c "import shutil,sys; shutil.rmtree(sys.argv[1])" "$download_work"' EXIT
mkdir -p "$wine_source"
aria2c -x 16 -s 16 -k 1M --file-allocation=none --dir="$download_work" --out=wine.tar.xz "$wine_url"
tar -xJf "$download_work/wine.tar.xz" --strip-components=1 -C "$wine_source"
curl -fL "https://github.com/wine-mirror/wine/compare/wine-12.0-rc2...$wine_ref.diff" | patch --no-backup-if-mismatch -d "$wine_source" -p1
patch --no-backup-if-mismatch -d "$wine_source" -p1 < "$project_root/patches/wine-amd64-exception-flags.patch"
patch --no-backup-if-mismatch -d "$wine_source" -p1 < "$project_root/patches/wine-wow64-apc-continuation.patch"
patch --no-backup-if-mismatch -d "$wine_source" -p1 < "$project_root/patches/wine-registry-output.patch"
patch --no-backup-if-mismatch -d "$wine_source" -p1 < "$project_root/patches/wine-peb-affinity.patch"
