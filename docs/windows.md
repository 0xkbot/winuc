# Windows 系统机制

本文档组独立分析 x64 Windows 及其 WoW64 环境中的线程环境、内存访问、跨模式执行，以及异常投递、搜索、展开、恢复、报告与终止。各篇按系统机制组织，保留公开语义与指定平台、版本的系统模块观察。

本组文档中的 x86/x64、CONTEXT、TEB 和 WoW64 CPU 层按 Windows 的系统架构与真实调用帧解释。WinUc 的 HOST/GUEST 是项目对执行归属及续行环境的划分，同一端可以经过系统模式转换；将本组依据用于项目分析时，从[架构执行要素](architecture.md#执行要素及其消费者)确认对应关系，不将两个架构视图分别当作 HOST/GUEST。

## 机制导航

| 文档 | 系统机制与分析边界 |
|---|---|
| [线程环境、TLS 与对象身份](windows/thread.md) | 静态 TLS 模板、模块索引与数据块期限、系统表扩容和回收，私有缓冲观察，动态 TLS、FLS 和线程句柄 |
| [内存访问与动态代码](windows/memory.md) | 页故障消解、栈增长、guard 页和指令缓存责任 |
| [WoW64 跨模式执行、系统服务与异常转换](windows/wow64.md) | CPU 模式、系统模块、初始化、服务往返、APC、回调和异常架构转换 |
| [异常投递、分派与搜索](windows/exception.md) | 异常记录、调试机会、VEH/VCH、x86/x64 帧搜索和语言处理器 |
| [异常展开与现场恢复](windows/unwind.md) | 真实展开、清理、嵌套与碰撞、NtContinue 和 RtlRestoreContext |
| [未处理异常、错误报告与终止](windows/termination.md) | 启动帧、UEF、第二次机会最终处理、WER、fast-fail 和进程终止 |

## 机制之间的关系

线程环境提供栈、TLS 和架构视图；内存管理先尝试消解页故障，不能消解的结果再进入异常投递。异常分派搜索处理方式：请求继续时安装异常现场，选定处理块时执行真实展开，未处理时沿实际启动帧和系统错误处理路径继续。WoW64 在相应边界转换架构现场及参数，x86 与 x64 各自保留所属的调用帧和搜索方式。

```mermaid
flowchart TD
    T[线程环境：栈、TLS 与架构视图] --> X[实际执行]
    X --> M[内存管理：页故障与栈增长]
    M -->|消解成功| X
    M -->|需要投递| E[异常分派与帧搜索]
    X -->|其它硬件异常或软件抛出| E
    E -->|继续执行| R[现场恢复]
    E -->|选定处理块| U[真实展开与清理]
    U --> R
    R --> X
    E -->|未处理| F[默认过滤、报告与最终处理]
    F -->|系统接受续行| R
    F -->|终止| P[进程终止]
    W[WoW64：执行、系统服务与异常架构转换] -.-> X
    W -.-> E
    W -.-> R
```

图示只串联机制职责。UEF 可在搜索到实际启动帧时执行；第二次机会不保证追加调用应用 UEF。具体分支及适用版本见各篇分析。

## 术语

本文档组的“调用帧”（frame）指一次函数调用在栈上保留的返回关系和局部存储；scope 指函数内部受异常处理保护的代码作用域。语言处理器根据编译器元数据解释这些作用域。UEF 是顶层异常过滤逻辑（Unhandled Exception Filter）；PC 和 SP 分别指当前架构的指令指针与栈指针。

## 平台与版本依据

Microsoft 文档定义公开语义；内部调用关系、栈布局和分支由下列真实 Microsoft 系统模块的机器代码与匹配的公开 PDB 符号说明。内部函数名和 RVA 用于定位对应版本，不是跨版本接口。

| 标识 | 平台与模块 | 文件版本 |
|---|---|---|
| K23 | Windows 11 23H2，x64 `ntoskrnl.exe` | `10.0.22621.6199` |
| N23-64 / N23-32 | Windows 11 23H2，System32 / SysWOW64 `ntdll.dll` | `10.0.22621.6060` |
| B23-64 / B23-32 | Windows 11 23H2，System32 / SysWOW64 `KernelBase.dll` | 分别为 `10.0.22621.6060` / `10.0.22621.6133` |
| W23 / C23 | Windows 11 23H2，x64 `wow64.dll` / `wow64cpu.dll` | `10.0.22621.2506` |
| N26 / B26 / K3226 | Windows 11 build 26300.9974，x64 `ntdll.dll` / `KernelBase.dll` / `kernel32.dll` | 三者均为 `10.0.26100.9974` |

OS build 与单个 DLL 的文件版本分别记录，不能互相替代。各机制文档使用上表的模块标识，其结论只覆盖注明的架构与版本；Wine、ARM64 和历史 Windows 的内部实现不由这些观察推导。

跨模式执行与系统服务转换还参考 [WoW64 internals](https://wbenny.github.io/2018/11/04/wow64-internals.html) 的 Windows 10 build 18247 模块观察，以及 [Mandiant 的 WoW64 模块分析](https://cloud.google.com/blog/topics/threat-intelligence/wow64-subsystem-internals-and-hooking-techniques/)。公开语义引用 Microsoft 文档，指令语义引用 Intel 手册。内部函数名、段选择子数值、TLS 槽位、偏移和服务号均不作为跨版本 ABI。

