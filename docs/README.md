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

维护者先读 [AGENTS.md 的核心概念](../AGENTS.md#核心概念真实线程上下文与-abi)和[架构中的线程上下文基础](architecture.md#线程上下文基础)，再沿完整执行主线进入所属模块。模块文档用图交付执行流、交接和所有权关系，集中维护完整类型、接口及必要使用条件。声明组织见[编码规范](../AGENTS.md#编码规范)，文档表达要求见[文档维护](../AGENTS.md#文档维护)。

文档按三个完整功能整体组织，职责及服务方向见[架构分层](architecture.md#功能整体与依赖层级)。各层同名文档说明职责与依赖，串联本层模块的功能链路、数据交付及结果消费，并提供实现索引；完整类型和接口在对应实现文档中定义；各实现文件按基本名对应文档，附属脚本随功能说明。

| 层级 | 目标源码归属 | 层内导航 |
|---|---|---|
| L1 common（含 trace） | `src/backend/common/` | [common](modules/L1-common/common.md) |
| L2 runtime（含内存、API 分发及全部 handler） | `src/backend/runtime/` | [runtime](modules/L2-runtime/runtime.md) |
| L3 loader | `src/backend/loader/` | [loader](modules/L3-loader/loader.md) |

runtime 按完整模块集中维护：[现场与交接](modules/L2-runtime/context.md)、[内存与缓存](modules/L2-runtime/memory/memory.md)、[API 分发与调用](modules/L2-runtime/api.md)、[handler](modules/L2-runtime/handler/handler.md)。context 与 API 各在层目录单篇维护完整主题；API 索引、调用、系统调用和日志集中在 `api.md`，源码仍归 `src/backend/runtime/api/` 的 `api.c` 与 `call.c`。多篇完整主题保留同名子目录：[memory](modules/L2-runtime/memory/memory.md) 含 region、uc_memory、access、atomic、cache；handler 下 [硬件画像](modules/L2-runtime/handler/hardware/hardware.md) 含 hardware_topology、hardware_query，[WMI](modules/L2-runtime/handler/wbem/wbem.md) 含 wbem_profile、wbem_query、wbem_enum、wbem_view。

Python 使用契约归 [python.md](python.md)。普通函数与 syscall 共用 [API 主题](modules/L2-runtime/api.md#调用准备与日志)的调用准备、handler、日志记录栈及返回观察；服务号定位、编号解析和 syscall 实际 ABI 差异也集中在同一篇。

从[架构函数总图](architecture.md#函数控制流交接图)进入各模块流程；执行边界归[唯一环境切换契约](modules/L2-runtime/execute.md#唯一环境切换契约)，线程记录、固定样本表及回收归 [thread](modules/L2-runtime/thread.md)，非 TLS 环境交接归 [context](modules/L2-runtime/context.md#配对环境建立与回收)。

Python、后端与样本位数配套。PE32 支持[同一 Uc 的混合位数仿真](modules/L2-runtime/execute.md#同一-uc-的逻辑执行模式)。PE32 支持[普通 AMD64 原生调用及 NX 交回](modules/L2-runtime/context.md#已配对线程的-amd64-原生往返)、[AMD64 原生故障投递](modules/L2-runtime/context.md#amd64-仿真故障的原生投递)和[首次 AMD64 受管 NX 接入](wow64-design.md#104-输入保存交回和结果消费)，并按[同一套 API 流程](modules/L2-runtime/api.md)处理实际位数的 NT 观察与干预。系统调用监控见[项目平台](architecture.md#平台范围)。

[WoW64 跨模式扩展设计](wow64-design.md)涵盖[原生异常与实际 ABI](wow64-design.md#22-实际函数调用边界)、[进程初始化时解析 x64 ntdll、注册异常处理器及关联签名](wow64-design.md#12-初始化与模块协作)、[首次受管 NX 接入](wow64-design.md#104-输入保存交回和结果消费)、[恢复本次实际 HOST 续行](wow64-design.md#32-分模式的-host-槽与实际续行)、[PE32 TLS 与 TEB 环境字段](wow64-design.md#33-teb-视图与环境消费)、[region 分表、枚举与回收](wow64-design.md#8-region-分表与回收)和[按目标 CS 选择 NtContinue](wow64-design.md#105-按目标-cs-选择-ntcontinue)。

PE32 通过[AMD64 HOST 内存入口](modules/L2-runtime/memory/uc_memory.md#amd64-host-地址访问)访问高地址，由[双表元数据接口](modules/L2-runtime/memory/region.md#双表元数据接口)登记范围。PE32+ 使用本构建的表。

### 执行机制阅读路径

位数、API、HOST/GUEST 和数据布局沿不同机制起作用。先从架构中的[执行要素及其消费者](architecture.md#执行要素及其消费者)和[一次 API 往返](architecture.md#wow64-样本-api-调用的实际往返)建立执行关系，再进入所属模块；下面的“返回”和“模式变化”均按真实控制流解释。

| 要理解的关系 | 连续阅读 |
|---|---|
| HOST/GUEST、真实 CPU 与 Uc 逻辑 CPU | [架构基础](architecture.md#线程上下文基础) → [执行边界](modules/L2-runtime/execute.md#唯一环境切换契约) → [现场交接](modules/L2-runtime/context.md#线程上下文切换) |
| 32 位程序的 WoW64 系统服务 | [系统服务往返](windows/wow64.md#一次-x86-系统服务的完整往返) → [内部与外部调用边界](modules/L2-runtime/context.md#统一内部接口与外部调用边界) |
| 实际地址、handler ABI 与静态登记 | [API 绑定](modules/L2-runtime/api.md#注册与填表) → [静态登记](modules/L2-runtime/handler/api_exports.md#静态登记宏) |
| NT 函数指针调用与直接系统调用 | [两类登记与服务号索引](modules/L2-runtime/api.md#系统调用索引与登记) → [实际 ntdll 编号解析](modules/L2-runtime/api.md#服务号解析接口) → [监控与执行范围](modules/L2-runtime/api.md#运行期编号来源与覆盖范围) |
| 暂停恢复时的真实线程上下文与 Uc 逻辑 CPU | [线程身份](modules/L2-runtime/thread.md#线程身份索引) → [线程 handler](modules/L2-runtime/handler/thread.md#线程职责) → [系统现场](modules/L2-runtime/context.md#context-访问) |
| 普通调用与 syscall 的统一日志 | [共用调用记录栈](modules/L2-runtime/api.md#待返回状态与接口) → [返回打印](modules/L2-runtime/api.md#返回时统一打印) → [统一调用与返回](modules/L2-runtime/api.md#调用与返回控制流) |
| callback、异常和实际续行 | [真实调用](modules/L2-runtime/execute.md#真实调用返回与异常) → [NX 交接](modules/L2-runtime/context.md#nx-交接) → [异常投递与通知](modules/L2-runtime/exception.md#函数控制流交接图) |

## handler 契约

共同边界在[handler 整体](modules/L2-runtime/handler/handler.md)，完整契约按策略主题组织，单篇直接放在同层目录中，多篇才保留主题目录。handler 按真实原型在 Windows 调用帧中完成既定干预、日志及自有资源收尾。具体导出登记由[内置导出登记](modules/L2-runtime/handler/api_exports.md#内置登记)集中列出，公共调用时序由[调用与返回记录](modules/L2-runtime/api.md#同原型-hook-完成一次调用)定义。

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
