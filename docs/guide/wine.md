# Wine 构建与部署

[使用指南](README.md) · [项目设计](../README.md)

## 构建隔离 Wine

Linux 构建机需要准备 Wine 的构建依赖、x86/x64 PE 编译器和链接器，以及与待构建源码同为 Wine 11.0 的基础运行目录。基础目录的默认位置为 `/opt/wine-stable`。

从仓库根目录执行：

```sh
bash scripts/fetch-wine.sh
bash scripts/build-wine.sh
```

输出为 `build/wine-context/install`。脚本从基础发行复制运行文件，再安装本项目修改的 `ntdll.so`、`wow64.dll` 和 AMD64 `ntdll.dll`。修复范围见 [Wine 现场修复](../exception.md#wine-11-新-wow64-现场修复)和 [AMD64 展开栈槽读取](../exception.md#wine-11-amd64-展开栈槽读取)。构建期间不使用该输出目录运行 Wine。

源码目录、工作目录和基础运行目录也可以通过参数显式指定：

```sh
bash scripts/build-wine.sh src/third_party/wine build/wine-context /opt/wine-stable
```

已有 Wine 源码由调用方管理更新。首次获取时，可以通过 `WINE_SOURCE_URL` 指定 Wine 11.0 发布包的镜像 URL。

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
