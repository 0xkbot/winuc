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

维护者先读 [AGENTS.md 的核心概念](../AGENTS.md#核心概念真实线程上下文与-abi)和[架构中的线程上下文基础](architecture.md#线程上下文基础)，再沿完整执行主线进入所属模块。模块主文档说明职责与协作，具体实现文档给出完整类型、接口、时序和失败边界，并标明声明头文件、实现源文件及实际消费者；文件私有类型也在所属文档中完整定义。

| 审计内容 | 所属主题中的表达要求 |
|---|---|
| 调用与交接 | 优先函数控制流图、时序图，标明状态、交接、所有权及实际失败边界 |
| 结构体、联合体、枚举 | 完整定义；内部、文件私有、临时和跨 ABI 对象均包含在内 |
| 接口及汇编入口 | 真实原型与必要使用约束，不以概述代替 |
| 源码归属 | 标明类型定义、接口声明、实现源文件及实际消费者；源码链接用于定位，完整契约仍在文档中定义 |

类型、字段和接口的必要说明写在相应 C 定义或原型的代码注释中，不另列说明表。注释只补充声明看不出的语义；常量的生命周期、普通局部值的回收等显而易见的信息不写。导航、调用流程和场景行为仍用图表组织。

文档按三个完整功能整体组织，职责及服务方向见[架构分层](architecture.md#功能整体与依赖层级)。各层同名文档说明职责与依赖，串联本层模块的功能链路、数据交付及结果消费，并提供实现索引；完整类型和接口在对应实现文档中定义；各实现文件按基本名对应文档，附属脚本随功能说明。

| 层级 | 目标源码归属 | 层内导航 |
|---|---|---|
| L1 common（含 trace） | `src/backend/common/` | [common](modules/L1-common/common.md) |
| L2 runtime（含内存、API 分发及全部 handler） | `src/backend/runtime/` | [runtime](modules/L2-runtime/runtime.md) |
| L3 loader | `src/backend/loader/` | [loader](modules/L3-loader/loader.md) |

runtime 按完整模块集中维护：[现场与交接](modules/L2-runtime/context/context.md)、[内存与缓存](modules/L2-runtime/memory/memory.md)、[API 分发](modules/L2-runtime/api/api.md)、[handler](modules/L2-runtime/handler/handler.md)。多文件模块按源码文件拆为同名子目录中的主文档与子文档：[context](modules/L2-runtime/context/context.md) 含 context_carrier；[memory](modules/L2-runtime/memory/memory.md) 含 region、uc_memory、access、atomic、cache；[api](modules/L2-runtime/api/api.md) 含 call、syscall；handler 下 [硬件画像](modules/L2-runtime/handler/hardware/hardware.md) 含 hardware_topology、hardware_query，[WMI](modules/L2-runtime/handler/wbem/wbem.md) 含 wbem_query、wbem_enum、wbem_view。

Python 使用契约归 [python.md](python.md)，不另立后端依赖层。

维护边界以[唯一环境切换契约](modules/L2-runtime/execute.md#唯一环境切换契约)为准：每个真实线程只有一个 Uc，唯一槽在同一全局线程记录中，HOST 后端 TLS 持有记录定位与配对环境；记录期限覆盖配对，Uc 关闭保留线程环境及固定样本寻址表。系统 TLS 交 Windows 维护；固定样本表的结构、寻址和回收归 [thread](modules/L2-runtime/thread.md#静态-tls-寻址视图)，非 TLS 环境交接归 [context](modules/L2-runtime/context/context.md#配对环境建立与回收)。沿函数流程从[架构函数总图](architecture.md#函数控制流交接图)进入各模块图；图描述设计接口、所属环境内的普通调用和真实完成边界。

WoW64 只监控 x86 API 和系统调用；天堂之门的 x64 指令、原生接口和门执行及返回仍保留，但不进入 x64 handler、签名、API 日志或干预。原生 x64 后端继续监控其承载 ABI，范围见[项目平台](architecture.md#平台范围)。

### 执行机制阅读路径

位数、API、HOST/GUEST 和数据布局沿不同机制起作用。先从架构中的[执行要素及其消费者](architecture.md#执行要素及其消费者)和[一次 API 往返](architecture.md#wow64-样本-api-调用的实际往返)建立执行关系，再进入所属模块；下面的“返回”和“模式变化”均按真实控制流解释。

| 要理解的关系 | 连续阅读 |
|---|---|
| HOST/GUEST、真实 CPU 与 Uc 逻辑 CPU | [架构基础](architecture.md#线程上下文基础) → [执行边界](modules/L2-runtime/execute.md#唯一环境切换契约) → [现场交接](modules/L2-runtime/context/context.md#线程上下文切换) |
| 天堂之门与 WoW64 原 x86 服务 | [模式影响](windows/wow64.md#天堂之门的影响与调用责任) → [系统服务往返](windows/wow64.md#一次-x86-系统服务的完整往返) → [内部与外部调用边界](modules/L2-runtime/context/context.md#统一内部接口与外部调用边界) |
| 实际地址、handler ABI 与静态登记 | [API 绑定](modules/L2-runtime/api/api.md#注册与填表) → [静态登记](modules/L2-runtime/handler/api_exports.md#静态登记宏) → [PE32 承载](modules/L2-runtime/context/context_carrier.md#pe32-内的原生代码承载) |
| NT 函数指针调用与直接系统调用 | [两类登记与服务号索引](modules/L2-runtime/api/api.md#系统调用索引与登记) → [实际 ntdll 编号解析](modules/L2-runtime/api/syscall.md#服务号解析接口) → [门准备与覆盖范围](modules/L2-runtime/api/syscall.md#运行期编号来源与覆盖范围) |
| 暂停恢复时的真实线程上下文与 Uc 逻辑 CPU | [线程身份](modules/L2-runtime/thread.md#线程身份索引) → [线程 handler](modules/L2-runtime/handler/thread.md#线程职责) → [系统现场](modules/L2-runtime/context/context.md#context-访问) |
| 原参数、TLS 匹配数据与返回日志 | [调用记录](modules/L2-runtime/api/call.md#待返回记录与范围) → [返回打印](modules/L2-runtime/api/call.md#返回时统一打印) → [系统调用门](modules/L2-runtime/api/syscall.md#原生门代码与返回出口) |
| callback、异常和实际续行 | [真实调用](modules/L2-runtime/execute.md#真实调用返回与异常) → [NX 交接](modules/L2-runtime/context/context.md#nx-交接) → [异常投递与通知](modules/L2-runtime/exception.md#函数控制流交接图) |

## handler 契约

共同边界在[handler 整体](modules/L2-runtime/handler/handler.md)，完整契约按策略主题组织，单篇直接放在同层目录中，多篇才保留主题目录。handler 按真实原型在 Windows 调用帧中完成既定干预、日志及自有资源收尾。具体导出登记由[内置导出登记](modules/L2-runtime/handler/api_exports.md#内置登记)集中列出，公共调用时序由[调用与返回记录](modules/L2-runtime/api/call.md#同原型-hook-完成一次调用)定义。

| 主题 | 范围 |
|---|---|
| [内存 API 与写入归档](modules/L2-runtime/handler/memory_hook.md#内存-api-与写入归档) | 分配释放、保护查询、映射与跨进程源数据归档 |
| [线程控制](modules/L2-runtime/handler/thread.md#线程控制) | Windows 线程创建、Suspend/Resume 的 HOST 现场保存恢复（含硬件调试组）、Get/SetThreadContext |
| [进程与反调试](modules/L2-runtime/handler/process.md#进程与反调试) | 主模块身份、进程查询、反调试和退出 |
| [时间](modules/L2-runtime/handler/time.md#时间视图与纯延时) | 纯延时、时间查询、CRT 时间与共享页 |
| [硬件画像](modules/L2-runtime/handler/hardware/hardware.md#硬件画像与处理器) | 固定字段、处理器拓扑、CPUID、API 输出及专项方法登记 |
| [DXGI](modules/L2-runtime/handler/dxgi.md) | GetDesc 系列同原型方法与固定描述输出 |
| [系统信息](modules/L2-runtime/handler/system.md) | 系统信息、内存和处理器查询的入口与输出协议 |
| [注册表](modules/L2-runtime/handler/registry.md) | 注册表路径与画像值输出 |
| [设备](modules/L2-runtime/handler/device.md) | SetupAPI 与设备 IO |
| [卷](modules/L2-runtime/handler/volume.md) | 卷信息与磁盘空间 |
| [显示设备](modules/L2-runtime/handler/display.md) | 显示设备枚举 |
| [WMI](modules/L2-runtime/handler/wbem/wbem.md) | 查询与回调、枚举和对象、固定属性与传感器 |
| [系统加密](modules/L2-runtime/handler/crypto.md#系统加密) | SystemFunction033 平台适配 |
| [UI 自动确认](modules/L2-runtime/handler/ui.md#ui-自动确认) | 提示框、模态对话框、原回调与确认策略 |

## Windows 参考资料

Windows 机制分析独立于 WinUc 设计，以总览串联按系统机制组织的子文档，并保留注明的平台与版本观察依据。WinUc 当前实现的行为以内部设计文档为准。

| 文档 | 范围 |
|---|---|
| [Windows 系统机制总览](windows.md) | 术语、平台与版本依据、机制关系及子文档导航 |
| [线程环境、TLS 与对象身份](windows/thread.md) | 静态与动态 TLS、FLS、系统更新和回收、线程句柄 |
| [内存访问与动态代码](windows/memory.md) | 页故障、栈增长、guard 页与指令缓存 |
| [WoW64 执行与架构转换](windows/wow64.md) | 跨模式执行、系统服务、APC、回调及异常往返 |
| [异常投递、分派与搜索](windows/exception.md) | 异常记录、调试机会、向量链与帧搜索 |
| [异常展开与现场恢复](windows/unwind.md) | 清理、嵌套与碰撞展开、现场安装 |
| [未处理异常、错误报告与终止](windows/termination.md) | UEF、WER、fast-fail 与进程终止 |

协作、编码与文档维护要求见 [AGENTS.md](../AGENTS.md)。
