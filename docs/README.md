# WinUc 文档

## 使用与接口

| 需要 | 阅读 |
|---|---|
| 安装后运行第一个示例 | [项目介绍与快速开始](../README.md) |
| 编写 Python 分析脚本 | [Python 接口与示例](python.md) |
| 构建、安装、部署或运行回归 | [构建、部署与运行指南](guide.md) |
| 查询已知限制 | [已知问题](known-issues.md) |

## 内部设计

从 [WinUc 架构](architecture.md) 了解项目边界、分层、执行主线、状态归属和平台范围。协作与编码要求见 [AGENTS.md](../AGENTS.md)。

| 模块入口 | 查找内容 |
|---|---|
| [L1 common](modules/L1-common/common.md) | 系统资源、PE 读取、日志与诊断 |
| [L2 runtime](modules/L2-runtime/runtime.md) | 执行、上下文、线程、异常、内存、API 与 handler |
| [L3 loader](modules/L3-loader/loader.md) | 接管初始化、映像装载、启动与关闭 |

### 执行机制阅读路径

| 要追踪的路径 | 阅读 |
|---|---|
| 执行、停止与继续，HOST/GUEST 现场交接 | [执行入口](modules/L2-runtime/execute.md#唯一环境切换契约) → [线程上下文切换](modules/L2-runtime/context.md#线程上下文切换) |
| 线程身份、TLS、Suspend/Resume 与 Get/SetContext | [线程契约](modules/L2-runtime/thread.md) → [线程控制](modules/L2-runtime/handler/thread.md#线程职责) |
| 样本 callback、NX 和异常 | [NX 交接](modules/L2-runtime/context.md#nx-交接) → [异常投递与通知](modules/L2-runtime/exception.md) |
| 内存、region、权限与代码缓存 | [内存模块索引](modules/L2-runtime/memory/memory.md#子文档索引) |
| 普通 API、直接 syscall、日志与干预 | [API 分发与调用](modules/L2-runtime/api.md) → [handler 实现索引](modules/L2-runtime/handler/handler.md#实现索引) |
| PE32 的 x86/AMD64 交接与实测场景 | [WoW64 源码与模块索引](modules/L2-runtime/runtime.md#wow64-源码与资源入口) → [对象承载](guide.md#amd64-对象承载) → [功能回归](guide.md#wow64-功能回归) |

## Windows 参考资料

[Windows 机制导航](windows.md#机制导航)收录线程与 TLS、内存、WoW64、异常分派、展开和终止的系统依据。
