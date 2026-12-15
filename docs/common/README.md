# 公共类型与 Windows 平台能力

本文定义后端基础初始化、CONTEXT/XSTATE 布局、私有资源、错误值保护与致命路径。内部声明归 common.h；执行现场的所有者与交接时序见 [runtime](../runtime/README.md)。

## 阅读导航

| 能力 | 所属契约 |
|---|---|
| 后端初始化顺序、进程期状态、私有 NT 入口表 | [生命周期](lifecycle.md) |
| CONTEXT/XSTATE 布局、组复制、安装窗口与执行栈 | [系统现场](context.md) |
| 私有资源、错误值、完整地址访问与对象身份 | [资源与访问](access.md) |
| 固定故障行、最小故障通道与终止边界 | [失败处理](failure.md) |
| 共源 ABI、原生帧与 PE32 内的 AMD64 代码 | [WoW64 原生适配](wow64.md) |

具体 handler 继续按所属模块契约执行。
