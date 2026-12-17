# WinUc 文档

WinUc 用 Unicorn 仿真样本指令，在同一进程中复用真实 Windows/Wine API。第一次使用从 [README](../README.md) 的完整示例开始；本页按使用、接口、内部设计与平台参考组织文档。

## 使用与接口

已经安装 wheel 的读者可直接阅读 Python 接口；从源码部署时先构建，再按平台安装。Python 接口文档同时包含方法参考和完整脚本示例。

| 文档 | 解决的问题 |
|---|---|
| [项目介绍与快速开始](../README.md) | 能做什么、怎样运行第一个函数、执行原理是什么 |
| [Python 接口与示例](python.md) | 如何装载、调用函数、传参、读写状态、使用 hooks、停止继续与关闭 |
| [构建、部署与运行指南](guide.md) | 源码与 wheel 构建、Windows/Wine 安装、任务启动、日志归档及 Docker 部署 |
| [已知问题](known-issues.md) | 不修复的问题描述与样本 hash |

## 内部设计

维护者先读架构的完整执行主线，再按所修改的职责进入相应主题。每篇设计文档在本地完整定义所属接口、状态、时序和失败边界；源码文件名用于定位实现。

| 主题 | 契约范围 |
|---|---|
| [架构与状态所有权](design/architecture.md) | 项目边界、执行主线、ABI 分工、平台范围和状态所有者 |
| [执行交接与线程资源](design/runtime.md) | C 控制接口、HOST/GUEST、NX、callback、停止继续、实例关闭与线程回收 |
| [CPU 现场与 WoW64](design/context.md) | CPU 表示、CONTEXT/XSTATE、安装原语、原生 AMD64 帧及代码承载 |
| [初始化、资源与失败处理](design/common.md) | 初始化顺序、私有资源、错误值、完整地址辅助访问与致命终止 |
| [样本装载](design/loader.md) | PE/raw、基址请求、导入、主模块身份及真实 TLS 通知 |
| [内存模型与访存](design/memory.md) | region 归属和逻辑 X、脚本内存、元数据发布、GUEST 探测及原子操作 |
| [代码与翻译缓存](design/translation.md) | 代码变更、TB/TLB、指令能力与执行循环跳转 |
| [异常交接](design/exception.md) | 仿真故障投递、栈增长、guard、断点单步及平台约束 |
| [系统调用门](design/syscall.md) | 门种类、真实参数与返回适配、服务号表 |
| [符号与绑定](design/api.md) | 导出解析、模块通知、符号索引与同原型 HOOK 绑定 |
| [调用与返回记录](design/dispatch.md) | 调用准备、内存效果完成点、参数观察和待返回记录 |
| [日志与签名](design/trace.md) | 输出生命周期、可见格式、ABI 取值和 SDK 签名生成 |

## handler 契约

所有策略集中在[内置 Windows API 策略](handlers.md)，下表定位同一文档的各章。handler 按真实原型在 Windows 调用帧中完成既定干预、日志及自有资源收尾。具体导出登记由[符号与绑定](design/api.md#内置登记)集中列出，公共调用时序由[调用与返回记录](design/dispatch.md#同原型-hook-完成一次调用)定义。

| 主题 | 范围 |
|---|---|
| [内存 API 与写入归档](handlers.md#内存-api-与写入归档) | 分配释放、保护查询、映射与跨进程源数据归档 |
| [线程控制](handlers.md#线程控制) | 创建登记、Suspend/Resume、Get/SetThreadContext |
| [进程与反调试](handlers.md#进程与反调试) | 主模块身份、进程查询、反调试和退出 |
| [时间](handlers.md#时间视图与纯延时) | 纯延时、时间查询、CRT 时间与共享页 |
| [硬件画像](handlers.md#硬件画像与处理器) | 固定字段、处理器拓扑、CPUID、API 输出及专项方法绑定 |
| [系统与设备查询](handlers.md#系统与设备查询) | system、registry、device、volume、display 的入口和输出协议 |
| [WMI](handlers.md#wmi-查询与对象) | 查询与回调、枚举和对象、固定属性与传感器 |
| [系统加密](handlers.md#系统加密) | SystemFunction033 平台适配 |
| [UI 自动确认](handlers.md#ui-自动确认) | 提示框、模态对话框、原回调与确认策略 |

## Windows 参考资料

Windows 机制集中在一篇参考文档中，独立于 WinUc 设计，并保留注明的平台与版本观察依据。WinUc 当前实现的行为以内部设计文档为准。

| 文档 | 范围 |
|---|---|
| [Windows 执行与异常机制](windows.md) | 天堂之门、WoW64 系统服务、APC 与回调，以及异常投递、搜索、展开、恢复与终止 |

协作、编码与文档维护要求见 [AGENTS.md](../AGENTS.md)。
