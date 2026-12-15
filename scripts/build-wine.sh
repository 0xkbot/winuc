#!/usr/bin/env bash
# Linux 隔离构建：bash scripts/build-wine.sh [源码目录 [工作目录 [同发行 Wine 11.0 基础目录]]]。
set -e
project_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
wine_source=${1:-"$project_root/src/third_party/wine"}
wine_work=${2:-"$project_root/build/wine-context"}
wine_base=${3:-/opt/wine-stable}
wine_source=$(cd -- "$wine_source" && pwd)
wine_base=$(cd -- "$wine_base" && pwd)
mkdir -p "$wine_work/obj"
wine_work=$(cd -- "$wine_work" && pwd)
cd -- "$wine_work/obj"
"$wine_source/configure" --prefix="$wine_work/install" --enable-archs=i386,x86_64 --disable-tests
make -j "${JOBS:-4}" dlls/ntdll/ntdll.so dlls/wow64/x86_64-windows/wow64.dll \
    dlls/ntdll/x86_64-windows/ntdll.dll
mkdir -p "$wine_work/install/lib/wine"
cp -a "$wine_base/bin" "$wine_base/share" "$wine_work/install/"
cp -a "$wine_base/lib/wine/x86_64-unix" "$wine_base/lib/wine/x86_64-windows" \
    "$wine_base/lib/wine/i386-windows" "$wine_work/install/lib/wine/"
install -m 755 dlls/ntdll/ntdll.so "$wine_work/install/lib/wine/x86_64-unix/ntdll.so"
install -m 644 dlls/ntdll/x86_64-windows/ntdll.dll "$wine_work/install/lib/wine/x86_64-windows/ntdll.dll"
install -m 644 dlls/wow64/x86_64-windows/wow64.dll "$wine_work/install/lib/wine/x86_64-windows/wow64.dll"
