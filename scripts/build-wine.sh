#!/usr/bin/env bash
# 完整构建同一固定源码的 Unix / server / x86 / x64 运行文件；旧版 obj/install 由调用方移除。
set -e
project_root=$(cd -- "$(dirname -- "$0")/.." && pwd)
wine_source=${1:-"$project_root/src/third_party/wine"}
wine_work=${2:-"$project_root/build/wine-context"}
wine_source=$(cd -- "$wine_source" && pwd)
mkdir -p "$wine_work/obj"
wine_work=$(cd -- "$wine_work" && pwd)
cd -- "$wine_work/obj"
"$wine_source/configure" --prefix="$wine_work/install" --enable-archs=i386,x86_64 --enable-win16 --disable-tests \
    --with-alsa --with-capi --with-cups --with-dbus --with-ffmpeg \
    --with-fontconfig --with-freetype --with-gettext --with-gphoto \
    --with-gnutls --with-gssapi --with-gstreamer --with-inotify --with-krb5 \
    --with-mingw --with-netapi --with-opencl --with-opengl --with-oss --with-pcap \
    --with-pcsclite --with-pthread --with-pulse --with-sane --with-sdl --with-udev \
    --with-usb --with-v4l2 --with-va --with-vulkan --with-wayland --with-x \
    --with-xcomposite --with-xcursor --with-xfixes --with-xinerama --with-xinput \
    --with-xinput2 --with-xrandr --with-xrender --with-xshape --with-xshm --with-xxf86vm
make -j "${JOBS:-4}"
make install
mono_version=$(sed -n 's/^#define MONO_VERSION "\(.*\)"$/\1/p' "$wine_source/dlls/appwiz.cpl/addons.c")
gecko_version=$(sed -n 's/^#define GECKO_VERSION "\(.*\)"$/\1/p' "$wine_source/dlls/appwiz.cpl/addons.c")
aria2c --continue=true --auto-file-renaming=false -x 16 -s 16 -k 1M --file-allocation=none \
    --dir="$wine_work/install/share/wine/mono" \
    "https://dl.winehq.org/wine/wine-mono/$mono_version/wine-mono-$mono_version-x86.msi"
for gecko_arch in x86 x86_64; do
    aria2c --continue=true --auto-file-renaming=false -x 16 -s 16 -k 1M --file-allocation=none \
        --dir="$wine_work/install/share/wine/gecko" \
        "https://dl.winehq.org/wine/wine-gecko/$gecko_version/wine-gecko-$gecko_version-$gecko_arch.msi"
done
