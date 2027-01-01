# WinUc 文档

## 使用与接口

| 需要 | 阅读 |
|---|---|
| 安装后运行第一个示例 | [项目介绍与快速开始](../README.md) |
| 编写 Python 分析脚本 | [Python 接口与示例](python.md) |
| 查询 WinUc 定制接口 | [接口速查](python.md#winuc-定制接口速查) · [DLL 监控](python.md#监控加载的-dll) · [判断执行结果](python.md#如何判断执行结果) · [继续原调用](python.md#从-run-的暂停点继续) |
| 构建、安装、部署或运行回归 | [构建、部署与运行指南](guide.md) |
| 查询已知限制 | [已知问题](known-issues.md) |

## 内部设计

从[架构执行主线](architecture.md#执行主线)进入跨层流程。协作与编码要求见 [AGENTS.md](../AGENTS.md)。

| 模块入口 | 查找内容 |
|---|---|
| [L0 patches · Unicorn](modules/L0-patches/unicorn/unicorn.md) | UC 接口语义、引擎适配与增强 |
| [L0 patches · Wine](modules/L0-patches/wine/wine.md) | AMD64 软件异常分派、WoW64 APC 续行、注册表失败输出、PEB 亲和性 |
| [L1 common](modules/L1-common/common.md) | 系统资源、PE 读取、日志与诊断 |
| [L2 runtime](modules/L2-runtime/runtime.md) | 执行、上下文、线程、异常、内存、API 与 handler |
| [L3 loader](modules/L3-loader/loader.md) | 接管初始化、映像装载、启动与关闭 |

### 按调用路径阅读

| 要追踪的路径 | 入口 |
|---|---|
| UC 的构造、运行和真实地址分配控制项 | [UC 入口与 Python 绑定](modules/L0-patches/unicorn/binding.md#c-控制接口) |
| 逻辑模式、寄存器和 CPU 快照 | [x86 逻辑 CPU](modules/L0-patches/unicorn/x86.md#同一-uc-的逻辑执行模式) |
| 翻译块、仿真停止和指令提交 | [TCG 执行与访存](modules/L0-patches/unicorn/tcg.md#执行入口与退出) |
| 用户 hook 的登记、自动安装和卸载 | [进程级用户 hook](modules/L0-patches/unicorn/hook.md#进程级用户-hook) |
| 附加 DLL 名单、驻留接管与原生装载 hook | [附加 DLL 监控](modules/L0-patches/unicorn/module-monitoring.md) |
| 固定 Wine 的补丁与系统入口 | [Wine 补丁应用顺序与实现索引](modules/L0-patches/wine/wine.md#补丁应用顺序与实现索引) |
| 构造、装载与 RUN 启动 | [loader 功能链路](modules/L3-loader/loader.md#功能链路) |
| 执行、停止与恢复同一 Uc | [停止与继续](modules/L2-runtime/execute.md#停止与继续) |
| Windows callback、NX 认领和 HOST 续行 | [NX 交接](modules/L2-runtime/context.md#nx-交接) |
| 线程首次接入、身份与 TLS | [线程契约](modules/L2-runtime/thread.md) |
| Suspend/Resume 与 Get/SetContext | [线程职责](modules/L2-runtime/handler/thread.md#线程职责) |
| 普通 API、直接 syscall、干预及返回日志 | [调用与返回控制流](modules/L2-runtime/api.md#调用与返回控制流) |
| 仿真故障、Windows 展开与未处理通知 | [异常控制流](modules/L2-runtime/exception.md#函数控制流交接图) |
| 内存权限、region、缓存失效 | [内存协作与所属接口](modules/L2-runtime/memory/memory.md) |
| PE32 的 AMD64 交接、高地址操作与 NT 入口 | [WoW64 源码与资源入口](modules/L2-runtime/runtime.md#wow64-源码与资源入口) |

## Windows 参考资料

[Windows 机制导航](windows.md#机制导航)收录线程与 TLS、内存、WoW64、异常分派、展开和终止的系统依据。
