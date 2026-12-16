# Docker 部署环境

[使用指南](README.md) · [项目设计](../README.md)

本页定义可选 Docker 部署环境的配置和任务生命周期，供部署方实现镜像及任务编排使用。仓库提供 [Wine 构建](wine.md)和 [Windows Python / wheel 安装入口](windows.md)，不直接提供本页所述镜像或容器编排程序。

镜像采用 Ubuntu 24.04 `linux/amd64`，安装当前固定 Wine 版本的 Linux 运行依赖，并按 [Wine 指南](wine.md)放入修补版 Wine。同时放入 x64 和 x86 两套完整的 Windows Python 目录，在各自目录安装对应 wheel；x86 目录使用 `python-host.exe` 启动。两种位数共用镜像和 win64 prefix；任务启动时选择对应解释器，x86 使用新 WoW64。构建镜像时以运行账户初始化干净 prefix，不装入样本。

干净 prefix 保留默认 Wine Mono 初始化，并通过真实 msiexec 静默安装两种架构的配套 Gecko MSI，使任务直接使用镜像中已安装的 HTML 引擎。安装失败使本次镜像构建失败，沿构建进程的退出状态和输出返回。

Wine 编译产物按版本固定复用。后续 WinUc 更新只替换对应 wheel 和运行文件，不重复编译 Wine；Wine 本身升级时才重新构建其运行目录。 宿主只保留 Wine 指南指定的正式修补运行目录；Docker 构建时将它复制到本次临时构建上下文，构建结束删除该副本，不在部署目录长期保存第二份 Wine。正式镜像从干净 prefix 构建，不继承安装第三方应用的试验前缀。

镜像构建阶段在一次独立的 Wine Python 进程中访问配置的常见国内网站，通过真实 Winsock 解析取得当时的 IPv4 地址，保留原始 HTTP 状态和访问错误记录。构建结果将域名到地址的映射固化为最终镜像的 WINUC_DNS_CACHE 环境配置；不保存构建进程的内存，也不把访问网站后的 Wine prefix 装入正式镜像。

部署入口从选定镜像读取这份配置，为任务生成 Docker --add-host 参数；Docker 将固定记录放入本容器的 /etc/hosts。两种 Windows Python 启动时由 sitecustomize 对固化域名逐项调用真实 DnsQuery_W，以 DNS_QUERY_NO_WIRE_QUERY 查询 A 记录并释放返回记录，Wine 自然建立本进程的 DNS 缓存。样本任务继续使用 network none，不重新访问外部 DNS 或网站。查询失败在已可用的 stderr 输出实际 DNS_STATUS 并终止 Python 启动；调用方沿容器退出与日志导出流程返回失败。

当前固定 Wine 的 DnsQuery_W hosts 查询在首条匹配记录处结束，因此缓存中的 A 记录采用该域名的首个固定地址；其余真实解析地址仍保留在镜像配置和容器 hosts 中。这是 Wine 12.0-rc2 固定提交的实际运行行为，对应上游 [do_query_hosts](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/dnsapi/query.c)，不由后端改写 DNS 返回内容。

镜像入口通过 `xvfb-run -a -s '-screen 0 1920x1080x24 -nolisten tcp'` 启动任务，为 Wine 提供 1920×1080、24 位色深的真实 X11 屏幕。显示模式和屏幕尺寸由 Wine 的 DirectDraw `GetDisplayMode`、`EnumDisplaySettings`、`GetSystemMetrics` 等原接口返回，后端不另设分辨率画像或改写这些查询。

## 目录与权限

每个样本任务使用独立容器和独立 Docker 命名卷，容器内以固定普通用户 `1000:1000` 运行。

| 容器路径 | 内容与访问方式 |
|---|---|
| `/opt/wine` | 修补版 Wine，随只读镜像提供 |
| `/opt/runtime` | 两种 Windows Python、WinUc 与运行库，随只读镜像提供 |
| `/input` | 分析脚本、样本及依赖，只读挂载本任务输入目录 |
| `/work/prefix` | 本任务 Wine prefix，位于本任务命名卷 |
| `/work/home` | 本任务用户目录，位于同一命名卷 |
| `/work/run` | Python 工作目录，后端在其下建立 `trace`，位于同一命名卷 |
| `/work/out` | 外部分析脚本写出的产物，位于同一命名卷 |
| `/tmp` | 容器独立 tmpfs，容量 256 MiB |

镜像内的 `/work` 预置上述目录、运行账户权限和干净 prefix。每次挂载新建的空卷，由 Docker 将镜像中 `/work` 的内容复制到卷；每个任务使用自己的卷，后续任务不复用该卷。该复制行为与卷生命周期见 [Docker volumes](https://docs.docker.com/engine/storage/volumes/)。运行环境设置 `WINEPREFIX=/work/prefix`、`WINEARCH=win64`、`HOME=/work/home`。

## 运行配置

使用普通 Docker Engine，保留默认 seccomp 和 `docker-default` AppArmor。权限、资源及日志参数如下，参数语义见 [Docker container run](https://docs.docker.com/reference/cli/docker/container/run/) 和 [local 日志驱动](https://docs.docker.com/engine/logging/drivers/local/)。

| 配置 | 参数 |
|---|---|
| 根文件系统 | `--read-only`，任务卷和临时目录另行挂载 |
| 权限 | `--user 1000:1000 --cap-drop ALL --security-opt no-new-privileges=true` |
| 网络 | `--network none` |
| 子进程回收 | `--init` |
| CPU | `--cpus=2` |
| 内存 | `--memory=4g --memory-swap=4g`，内存与 swap 总额为 4 GiB |
| PID/线程数量 | `--pids-limit=1024` |
| stdout/stderr | `--log-driver local --log-opt max-size=10m --log-opt max-file=3` |

容器使用自身的进程、网络和 IPC 命名空间，不挂载 Docker socket、宿主设备或宿主用户目录。命名卷默认没有容量配额；内存限制和 stdout/stderr 轮转不限制卷内文件及 `trace` 的总磁盘占用。

## 任务生命周期

部署方创建本任务的卷和容器，在 `/work/run` 中调用 `/opt/wine/bin/wine`，由选定的 Windows Python 执行 `/input` 中的分析脚本。样本执行顺序及产物处理仍由外部 Python 脚本安排。

Python 返回后，入口保存其退出状态，按 [Wine 进程结束命令](wine.md#启动-windows-python)结束本 prefix 的 Wine 进程，随后以保存的状态退出。任务默认超时为 180 秒（3 分钟），部署方可按单次任务覆盖。任务时限和人工取消由容器外的调用方执行 `docker stop`；使用有限的停止等待时间，等待结束后由 Docker 强制结束容器。

创建阶段收到人工取消时，调用方等待当前 Docker 资源操作返回，再回收本任务已取得的资源，以取消状态返回；运行阶段的取消先停止容器，再导出文件和回收资源。容器启动前，任务尚未产生运行日志，调用方不在该阶段读取运行日志。

容器停止后，部署方导出 `/work/run/trace`、`/work/out` 和容器日志，再删除本任务容器及命名卷。`docker cp` 支持从已停止容器导出文件，见 [Docker container cp](https://docs.docker.com/reference/cli/docker/container/cp/)。实际导出失败时保留容器和卷，向调用方返回失败。
