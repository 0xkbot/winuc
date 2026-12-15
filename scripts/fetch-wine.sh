#!/usr/bin/env bash
# 直接展开 Wine 11.0 发布源码并应用补丁；已有源码由调用方管理。
set -e -o pipefail
project_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
wine_source=${1:-"$project_root/src/third_party/wine"}
wine_url=${WINE_SOURCE_URL:-https://dl.winehq.org/wine/source/11.0/wine-11.0.tar.xz}
mkdir -p "$wine_source"
curl -fL "$wine_url" | tar -xJ --strip-components=1 -C "$wine_source"
patch -d "$wine_source" -p1 < "$project_root/patches/wine-wow64-context.patch"
patch -d "$wine_source" -p1 < "$project_root/patches/wine-amd64-unwind.patch"
