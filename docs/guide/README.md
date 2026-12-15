# 使用指南

本目录按使用任务组织 WinUc 的构建、部署和 Python 示例。项目定位、执行主线与状态所有权见 [项目设计](../README.md)，模块完整契约由对应设计文档定义。

## 选择阅读路径

| 当前任务 | 阅读顺序 |
|---|---|
| 已有 wheel，准备在 Windows 运行 | [Windows 安装与启动](windows.md) → [Python 使用与示例](python.md) |
| 从源码构建 | [构建 DLL 与 wheel](build.md) → 对应平台的安装指南 |
| 在 Linux 上运行 Windows 样本 | [Wine 构建与部署](wine.md) → [Python 使用与示例](python.md) |
| 部署隔离任务环境 | [Docker 部署环境](docker.md) |
| 了解输出与归档 | [阅读日志](logs.md) |
| Linux/macOS 原生 Python 使用原始 UC | [非 Windows 原生 Python](python.md#非-windows-原生-python) |

## 环境与目录

Unicorn 固定为 **2.1.4**。构建得到的后端是 Windows DLL，在 Windows 或 Wine 中，由与它同位数的 Windows Python 加载。

| 目标 | Python 宿主 | 后端产物 | 初始化模式 |
|---|---|---|---|
| Windows / Wine x64 | x64 Windows Python | x64 `unicorn.dll` | `UC_MODE_64` |
| Windows WoW64 / Wine 11 新 WoW64 x86 | x86 Windows `python-host.exe` | x86 `unicorn.dll` | `UC_MODE_32` |

x86 Python 宿主按 [Windows 安装指南](windows.md#x86-python-宿主)生成。宿主在 DEP、异常分派和 CET 方面的要求见[平台约束](../exception.md#平台约束)。Wine 环境使用包含本项目现场修复的 Wine 11.0。x64 和新 WoW64 x86 任务使用同一套 Wine 安装目录；其中的 Unix 组件为 x64，Windows 组件同时包含两种位数。

各构建命令从仓库根目录执行，运行命令使用各平台指南约定的部署目录。Python 使用章节提供部署目录中 `app/basic.py` 和 `app/dll_init.py` 的完整内容。
