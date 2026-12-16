# Wine 构建与部署

[使用指南](README.md) · [项目设计](../README.md)

## 构建隔离 Wine

当前源码固定为 Wine 上游 master 提交 `ebef8a7e271b403529f7f757c1e3e9e699165ff9`，版本标识为 12.0-rc2。Linux 构建机需要 C/C++、x86/x64 PE 交叉编译器、aria2 以及 Wine 的完整构建依赖。

从仓库根目录执行：

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

fetch 脚本并行下载官方 12.0-rc2 xz 源码包，应用 rc2 到该固定 master 提交的上游增量，再应用 `wine-wow64-context.patch` 与 `wine-amd64-unwind.patch`。已有源码由调用方管理替换，`WINE_SOURCE_URL` 可指定同一 rc2 源码包的镜像 URL。下载目录由本次 fetch 调用取得并在退出时释放。默认提交只在明确升级时更新，不跟随浮动 master 自动变化。

build 脚本完整编译同一份源码的 Unix 运行组件、wineserver 和两种 PE 模块，再安装到 `build/wine-context/install`。当前 Linux x86-64 平台的可选运行功能通过显式 with 选项启用，包括 X11/Wayland、OpenGL/Vulkan/OpenCL、ALSA/PulseAudio/OSS、VA-API/FFmpeg/GStreamer、打印、摄像与扫描、USB、智能卡、网络认证和 Win16；构建机提供对应开发依赖，镜像提供对应运行库。测试目标独立于运行功能，继续按需回归。当前固定源码配套 Wine Mono 11.3.0 和 Wine Gecko 2.47.4；build 脚本按源码中的配套版本下载两种 Gecko 架构和 Mono 的官方安装包，保存在正式运行目录的 share/wine/mono、share/wine/gecko，供干净前缀离线初始化和实际加载使用。不从 11.0 基础发行复制文件，不混装其它版本的 ntdll、wow64 或 server。替换旧版本时，先结束使用该目录的 Wine 进程并移除旧 obj、install，再从新源码构建；构建与安装期间不从该输出目录启动 Wine。

源码和工作目录可显式指定：

```sh
bash scripts/build-wine.sh src/third_party/wine build/wine-context
```

Wine 11.0 的原始缺陷与修复职责见[现场修复](../exception.md#wine-11-新-wow64-现场修复)和 [AMD64 展开栈槽读取](../exception.md#wine-11-amd64-展开栈槽读取)。两份补丁继续应用到当前固定源码；旧版本观察不自动成为新版本的运行结论。

## 启动 Windows Python

将[Windows 部署目录](windows.md#部署文件与-windows-启动)放到 Linux 的 `build/runtime`。已经装好 wheel 的 Windows Python 可以直接运行；需要在 Wine 中安装时，使用带 pip 的 Windows Python。Wine prefix 是保存该隔离 Windows 环境配置及文件的目录，由 `WINEPREFIX` 指定。以下命令从仓库根目录开始，创建并使用本项目的专用 prefix：

```sh
repo_root="$PWD"
wine_root="$repo_root/build/wine-context/install"
runtime_root="$repo_root/build/runtime"
export WINEPREFIX="$repo_root/build/wine-prefix"
export WINEARCH=win64

"$wine_root/bin/wineboot" -u
cd "$runtime_root"
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.2-py3-none-win_amd64.whl
"$wine_root/bin/wine" "$runtime_root/python-x64/python.exe" app/basic.py
```

同一 prefix 下安装并运行新 WoW64 x86：

```sh
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" -m pip install \
    wheels/unicorn-2.1.4+winuc.2-py3-none-win32.whl
"$wine_root/bin/wine" "$runtime_root/python-x86/python-host.exe" app/basic.py
```

使用已装好 wheel 的嵌入式 Python 时，直接执行对应的 `app/basic.py` 启动命令。

每个独立样本任务使用独立的 Python 进程。要结束整个隔离环境中的任务，对上述专用 prefix 执行：

```sh
"$wine_root/bin/wineserver" -k
"$wine_root/bin/wineserver" -w
```

这会结束该 prefix 的全部进程。需要重建 Windows 环境时，在这些进程结束后删除该 prefix 目录，再运行 `wineboot -u`。
