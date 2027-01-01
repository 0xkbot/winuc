# WinUc 架构

## 项目定位

WinUc 将 Unicorn 仿真与真实 Windows 执行衔接在同一进程、同一真实线程上。Python 脚本通过同一个 `Uc` 装载、执行、停止、读写状态并继续，沿用 Unicorn 的同名接口和鸭子类型调用。在 Windows/Wine 的 Python 中可接管 `Uc`，非 Windows 使用原始 Unicorn。真实 Windows API 在样本自己的调用环境中执行。构造、执行和真实地址内存方法的使用见 [Python 接口](python.md)。

外部 Python 项目负责样本专用的脱壳、OEP、导入恢复、dump 和产物处理。后端内置的采集策略为[跨进程写入归档](modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)。

## 功能整体与依赖层级

L0 patches 按依赖组织补丁设计。[Unicorn 补丁](modules/L0-patches/unicorn/unicorn.md) 说明 UC 接口和引擎适配，[Wine 补丁](modules/L0-patches/wine/wine.md) 说明固定 Wine 的平台适配。WinUc 后端的实现职责和依赖如下。

| 层 | 职责与交付 | 依赖 |
|---|---|---|
| [L3 loader](modules/L3-loader/loader.md) | 解释路径、映像类型、基址、RVA 与启动要求，交付执行输入并负责整体关闭 | runtime、common |
| [L2 runtime](modules/L2-runtime/runtime.md) | 运行同一 Uc，处理上下文、线程、内存、异常、API 分发与 handler，向 loader 交付执行结果 | common |
| [L1 common](modules/L1-common/common.md) | 交付系统资源、PE 读取、平台事实、日志与致命诊断服务 | 系统接口 |

同层模块可按实际职责直接协作。runtime 使用 loader 交付的输入，loader 私有状态由 loader 管理。handler 在 runtime 内负责一个实际 API 的完整干预。common 的日志接口消费调用方准备好的最终文本。

## 执行主线

```mermaid
flowchart TD
    INIT["Python 构造 Uc → loader 接管并按请求装载"] -->|交付实例与装载结果| READY["同一 Uc 交给脚本"]
    READY -->|"run：loader 准备本次调用<br/>emu_start：使用当前现场"| HOST["HOST · runtime_execute<br/>Unicorn 执行 GUEST 逻辑 CPU"]
    HOST -->|普通原生目标或 syscall| CALL["api · 准备原生执行与观察"]
    HOST -->|原 hook 未消费的仿真故障| FAULT["exception · 准备系统投递"]
    CALL --> ENTER["context · 保存 HOST 续行并安装 GUEST 现场与环境"]
    FAULT --> ENTER
    ENTER --> GUEST["GUEST · 真实 Windows 调用帧<br/>原生目标、handler 或故障投递"]
    GUEST -->|受管 callback 或续行触发我方 NX| NX["context · 保存实际 GUEST 现场并恢复 HOST"]
    NX -->|同一 Uc 导入现场，API 按返回条件观察| HOST
    GUEST -->|RUN 启动帧完成或系统交付未处理通知| BACK["context · 恢复 HOST"]
    GUEST -->|系统实际终止| EXIT["Windows · 线程或进程终止"]
    BACK --> OUT["原 UC 执行收尾"]
    HOST -->|本次仿真停止或完成| OUT
    OUT -->|RUN 正常完成| WAIT["loader · 使用剩余预算等待受管工作线程"]
    OUT -->|其他公开返回| PY["执行返回 Python"]
    WAIT --> PY
    PY -->|继续：emu_start| HOST
    READY -->|关闭| CLOSE["loader 和 runtime 关闭实例"]
    PY -->|关闭| CLOSE
```

构造完成时，目标入口、初始 TLS callback 与目标 DllMain 尚未执行。普通依赖 DLL 由 Windows 装载初始化。系统调用实际返回后在 GUEST 沿原控制流继续，进入受管代码时触发图中的 NX 交回。未处理异常通知须实际进入已登记的系统回调并满足消费条件。 [RUN 启动](modules/L3-loader/init.md#run-线性启动与-dll-context) · [API 调用与返回](modules/L2-runtime/api.md#调用与返回控制流) · [异常通知](modules/L2-runtime/exception.md#未处理异常通知)

开始、返回与继续由 [execute](modules/L2-runtime/execute.md#停止与继续) 定义。首次受管 NX 的接入和 RUN 正常完成后的等待分别见[首次线程接入](modules/L2-runtime/thread.md#首次线程接入与资源回收)与[工作线程等待](modules/L2-runtime/thread.md#运行结束时等待工作线程)。

## 线程上下文基础

同一真实线程配对 HOST 和 GUEST 两套线程上下文。HOST 执行后端、Unicorn 和 Python，GUEST 使用样本 CPU 现场、独立栈及其续行所需的线程环境。HOST 仿真 AMD64 样本时，AMD64 逻辑 CPU 仍由 Uc 表示。需原生执行时，`context_switch` 保存来源现场与环境并安装目标现场与环境。到达目标续行即完成切换。同一端内的 x86↔AMD64、helper、原生调用与返回遵循该调用点的实际 ABI。 [切换契约](modules/L2-runtime/context.md#线程上下文切换)

### 执行要素及其消费者

| 要素 | 确定依据 | 消费者及用途 |
|---|---|---|
| 真实线程身份 | Windows 线程对象与后端配对记录 | thread 定位唯一 Uc、配对环境及身份资源 |
| HOST/GUEST 归属 | 当前使用的现场、栈与线程环境 | context 决定保存的来源与安装的目标 |
| 真实 CPU 模式 | 真实 CS 对应的处理器子模式 | 处理器译码、寻址以及系统交接入口 |
| GUEST 逻辑 CPU 模式 | 同一 Uc 中的 CS 描述符和逻辑状态 | Unicorn 选择样本指令的解释方式 |
| 函数或指令 ABI | 实际目标与函数声明、调用点或系统门 | 调用方与目标解释寄存器、参数、对齐、shadow space 和返回值 |
| 内部对象布局 | 承载对象的 ABI 及其声明 | 数据消费者按实际字段宽度、偏移和原生指针访问 |
| 对象所有权 | 真实取得、使用与回收关系 | 所属模块维持资源与借用期限 |

### 术语

| 术语 | 含义 |
|---|---|
| C32 / C64 | 同一端内部使用 x86 C ABI / Windows AMD64 ABI 的代码 |
| TEB / CONTEXT | Windows 的线程环境数据块与 CPU 现场表示。context 按实际布局解释本次使用的字段。 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb) · [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) |
| 受管范围 / 去 X | 后端登记的 guest 地址范围。后端撤掉真实页的执行权限，使原生取指产生执行访问违例。 [region](modules/L2-runtime/memory/region.md#region-状态与发布) |
| 我方 NX / landing | 满足归属条件的执行访问违例由后端 VEH 认领。系统恢复到 landing，继续实际 HOST 现场交接。 [NX 交接](modules/L2-runtime/context.md#nx-交接) |
| 宿主续行 | 存活的 HOST 调用帧所对应的继续执行现场及环境，由 context 在切出时保存。 [HOST 唯一槽](modules/L2-runtime/context.md#host-现场的唯一存储) |

## 执行边界

用户 hook 可以观察或干预当前仿真。再次调用 `emu_start` 或 `run` 须等 hook 和本次执行调用返回，同线程通过其它 Uc 启动也适用。Windows 调用受管 callback 时，沿原 GUEST 系统调用帧触发 NX，由同一线程 Uc 继续仿真。 [用户 hooks](python.md#用户-hooks) · [NX 交接](modules/L2-runtime/context.md#nx-交接)

Windows/Wine 维护真实调用帧、系统转换、callback、异常分派与展开。样本决定对象同步、调用顺序及自行修改系统模块的后果。后端负责自身施加的 NX、参数改写、重定向及已定义的仿真转换。 [项目边界](../AGENTS.md#项目边界) · [Windows 机制](windows.md)

## 数据访问与执行上下文

普通对象和函数指针按承载 ABI 存储，PE32 指针为 4 字节，PE32+ 指针为 8 字节。GUEST 地址和 CPU 寄存器按实际所需宽度存为数值。PE32 的高地址访问通过固定原型进入 AMD64 HOST，在该处用本机指针直接访问。PE32 对象仍由原所有者或按其真实布局访问。 [高地址访问](modules/L2-runtime/memory/uc_memory.md#amd64-host-地址访问) · [外部调用边界](modules/L2-runtime/context.md#统一内部接口与外部调用边界)

已配对线程的 Uc 定位和已建立 CPU 的数据操作可在当前端普通调用，样本负责目标同步和寿命。region、reservation 和缓存事件的叶锁保护后端共享元数据，Unicorn 缓存由所属 HOST 执行边界消费。内部地址错误沿来源和有效期处理。guest 指令故障、Windows API 结果和资源失败沿各自接口交付。 [线程定位](modules/L2-runtime/thread.md#后端-tls-定位) · [内存发布](modules/L2-runtime/memory/memory.md#变更失效发布) · [致命诊断](modules/L1-common/trace.md#致命终止)

## 状态与所有权

| 资源 | 所有者与期限 |
|---|---|
| GUEST 逻辑 CPU、hooks、实例栈及缓存 | Uc 持有实例资源。停止、返回及继续沿用同一 Uc。关闭撤销 Uc 槽与缓存登记并释放自有资源。 [实例状态](modules/L2-runtime/execute.md#实例状态) |
| 进程级用户 hook 登记 | WinUc 持有转发参数，安装脚本持有登记句柄并发起卸载。各 Uc 持有本地 hook，Python 绑定持有回调引用。 [进程级用户 hook](modules/L0-patches/unicorn/hook.md#进程级用户-hook) |
| 线程记录与身份句柄 | HOST 后端静态 TLS 内嵌记录，全局身份链在配对期间借用，GUEST 借用同一 TLS 定位。解除配对时摘链并关闭身份句柄。 [线程登记与回收](modules/L2-runtime/thread.md#线程登记与回收) |
| 两端环境和唯一 HOST 现场 | context 配对环境持有。普通交接保存实际 HOST 续行，Suspend 成功后保存被中断现场。 [配对环境](modules/L2-runtime/context.md#配对环境建立与回收) · [HOST 现场](modules/L2-runtime/context.md#host-现场的唯一存储) |
| 固定样本 TLS 寻址数组 | 每线程按需建立一次，供仿真 TEB 使用，跨 Uc 关闭保留。Windows 持有系统 TLS 根、索引和模块块，动态 TLS、FLS 沿系统期限。 [静态 TLS 寻址视图](modules/L2-runtime/thread.md#静态-tls-寻址视图) |
| 映像与脚本内存 | 映像引用由 loader 保留进程期。脚本 reservation 由 memory 记录归属并随 Uc 关闭释放。 [装载状态](modules/L3-loader/image.md#状态) · [脚本分配](modules/L2-runtime/memory/memory.md#脚本分配归属) |
| API 索引与日志状态 | API 随模块登记维护索引。线程的 call 状态持有待返回记录，common 持有日志资源。 [API 所有权](modules/L2-runtime/api.md#状态所有权与期限) · [日志所有权](modules/L1-common/trace.md#状态所有权与期限) |

## 对象状态

后端保存策略需要跨调用识别的事实，系统管理真实模块、文件、section、线程和样本持有的句柄。线程句柄副本可定位同一身份记录，样本句柄关闭与线程配对回收各沿自己的期限。WMI 结果对象及引用归 wbem，模态对话框的自有状态随实际调用帧保留。时间和硬件画像各有唯一来源，供指令、共享页和 handler 按实际需求读取。 [线程身份](modules/L2-runtime/thread.md#线程身份索引) · [WMI 对象](modules/L2-runtime/handler/wbem/wbem.md#wmi-对象的状态与所有权) · [UI 状态](modules/L2-runtime/handler/ui.md#dialogbox-调用与状态) · [时间](modules/L2-runtime/time.md#时间视图公共声明) · [硬件画像](modules/L2-runtime/handler/hardware/hardware.md#必需硬件画像)

## 平台范围

支持 Windows 10/11 x64 与 WoW64 x86、固定 Wine 12.0-rc2 x64 与新 WoW64 x86。分别使用位数配套的 Windows Python、后端和样本，四种平台分别评价。 [Wine 构建与运行](guide.md#wine-构建与运行)

| 构建 | 原生与仿真范围 |
|---|---|
| PE32 / `UC_MODE_32` | 同一 Uc 按逻辑 CS 仿真 x86 与 AMD64。按 GUEST 目标模式切出、按 NX 来源模式交回。PE32 另外承载 AMD64 专用对象及本机展开表，支持本进程 AMD64 ntdll 的 NT 观察与干预、直接 syscall、高地址 HOST 内存、故障投递及系统发布 PE32 模块 TLS 后的首次 AMD64 受管 NX。普通 x86 系统转换由 Windows/Wine 维护。 |
| PE32+ / `UC_MODE_64` | 使用本构建的 AMD64 仿真、监控、原生调用和异常交接路径。 |

具体现场与平台约束见 [AMD64 原生往返](modules/L2-runtime/context.md#已配对线程的-amd64-原生往返)、[WoW64 源码及资源](modules/L2-runtime/runtime.md#wow64-源码与资源入口)和[异常平台约束](modules/L2-runtime/exception.md#平台约束)。当前范围不含内核驱动、guest fiber 或跨运行恢复。Unicorn context 表示逻辑 CPU 状态，Windows 栈与系统对象沿原生命周期。

## 源码目录

| `src/backend/` 下的路径 | 设计与源码入口 |
|---|---|
| `common/` | 基础资源、PE 读取、日志与诊断。 [common 实现索引](modules/L1-common/common.md#实现索引) |
| `runtime/` | 执行、上下文切换、线程、内存、异常、时间、API 和 handler。 [源码声明归属](modules/L2-runtime/runtime.md#源码声明归属) |
| `runtime/wow64/` | PE32 的 AMD64 专用 ABI 调用、现场及 VEH、NT 入口、高地址访问。 [WoW64 源码入口](modules/L2-runtime/runtime.md#wow64-源码与资源入口) |
| `loader/` | 接管构造、映像装载、RUN 与关闭。 [loader 实现索引](modules/L3-loader/loader.md#实现索引) |
