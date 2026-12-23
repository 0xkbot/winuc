# 架构、执行主线与状态所有权

本文面向维护者，说明 WinUc 的职责边界、整体执行主线、平台范围与状态归属。模块的详细契约从[文档入口](README.md#内部设计)进入；编写分析脚本先读 [Python 接口](python.md)。

## 项目定位

**WinUc 是对 Unicorn Engine 的封装，增加了 Windows API 复用能力，为 Python 分析脚本提供统一的使用入口。脚本通过 Uc 使用 UC 的执行控制、寄存器、上下文（context）、内存和钩子（hooks）接口。样本调用 Windows API 时，后端将执行交给真实 Windows；返回样本代码后，再由 UC 继续仿真。** 核心上下文切换、Windows 原生 API 复用和基础 handler 均集成在 Unicorn 内部。

需要适配的接口由 Uc 在 Windows 环境以同名 Python 方法接管，调用方式遵循鸭子类型，并复用 UC 已有能力。Python 封装和底层 Windows 适配共同完成一次调用。使用者始终操作同一个 Uc 对象，反复执行、停止、读取和修改状态，然后继续执行。底层负责衔接 CPU 状态、真实进程内存，以及继续 Windows 调用所需的现场。

Windows/Wine 的 `mem_map_ptr` 与 `mmio_map` 同名方法按真实地址模型直接从 Windows 分配内存，地址参数只作首选请求，返回最终分配地址；不建立原 UC 的外部缓冲别名或 MMIO 回调映射。完整参数、结果与回收契约见 [Python 内存接口](python.md#内存寄存器与-cpu-context)。

接口设计和修复以这条使用主线为准，不以补齐 WinUc 与普通 Uc 的全部差异为目标。封装不能裁剪 UC 能力、建立另一套执行控制模型，或要求脚本协调两套状态。

本项目供外部 Python 分析项目使用，主要用途是解密算法仿真和数据分析，运行环境为隔离的 Wine。[跨进程写入归档](modules/L2-runtime/handler/memory_hook.md#跨进程写入归档)是已确认的内置采集策略；其余脱壳策略、OEP 识别、导入恢复、内存 dump 和产物处理由仓库外的高层 Python 代码实现。其余分析策略的状态和专用采集、分析、恢复接口由外部代码维护。

Python 脚本通过同一个 `Uc` 对象装载样本、执行、停止及继续。构造只准备环境和装载映像，不调用目标映像的入口、初始 TLS callback 或 DllMain；普通依赖 DLL 的初始化由 Windows 装载流程完成。`run` 准备函数调用，`emu_start` 使用当前 CPU 和栈执行。面向脚本的参数、地址与返回行为完整定义在 [Python 接口](python.md)。

后端职责遵守 [Windows 机制复用](../AGENTS.md#windows-机制复用)；样本调用顺序与对象同步遵守[项目规范](../AGENTS.md#windows-对象同步与-handler-收尾)。Get/SetContext 的调用时机、同步和具体使用属于样本，目标在原生 Windows 调用中时同样如此。后端负责交接现场的正确保存、安装和恢复；同条件下真实 Windows 已有的不确定行为不要求后端另加同步、等待或补救。

## 功能整体与依赖层级

后端按 common、runtime、loader 三个完整功能整体分层。语义上强关联、共同维护实际现场和执行链的能力归同层；同层可以直接协作，handler 属于 runtime。

```mermaid
flowchart TD
    L["L3 loader<br/>INIT / PE·raw 装载 / RUN / 整体关闭"]
    R["L2 runtime<br/>执行、context、异常、内存、API 与 handler"]
    C["L1 common<br/>私有资源、TLS 定位、日志与诊断 IO"]
    L -->|交付现场、调用栈与寻址事实| R
    L -->|初始化与资源服务| C
    R -->|资源服务、最终日志文本| C
```

loader 解释 path、RVA、映像类型、初始 TLS、DllMain 与主模块身份，runtime 使用已交付的执行输入；common 的日志接口消费最终文本，不依赖 Uc、调用记录或 handler 私有策略。接口输入和可见性调整须连同完整声明及全部消费者一起设计。

### 跨层接口与状态归属

```mermaid
flowchart LR
    LOADER["loader<br/>映像原路径、模块引用与身份恢复"] -->|装载结果| EXEC["runtime 执行与线程接入"]
    API["api<br/>真实模块导出索引、静态 handler 与签名"] -->|按地址 / 服务号选择| CALL["call<br/>实际 ABI 准备与日志观察"]
    CALL -->|绑定的同原型入口| HANDLER["handler<br/>一个 API 的全部干预与原函数调用"]
    HARDWARE["hardware / time<br/>共用画像与时间视图"] -->|同一份数据| HANDLER
    HARDWARE -->|CPUID / TSC / 共享页| EXEC
    CALL -->|返回时格式化文本| TRACE["common trace"]
    HANDLER -->|干预动作文本| TRACE
    EXEC -->|分配、页面、NX 与失效发布| MEMORY["memory / region / cache<br/>自有元数据和叶锁"]
    HANDLER --> MEMORY
    LOADER --> MEMORY
```

函数索引保留 DLL → 导出名称 → 实际地址的关系，handler 和签名分别可为空。地址和服务号只选择监控与干预：没有 handler 或索引未命中时，原目标或服务号及原参数照常交 Windows 执行；签名只服务观察，不取消已有 handler 的干预，也不构成执行许可。详见 [API](modules/L2-runtime/api.md) 与[导出别名规则](modules/L2-runtime/handler/handler.md#定位)。

承载 ABI 的 API 名称、参数、结果和干预日志始终开启，void 返回同样记录。入口只保存原始实参值和指针地址，返回时才展开格式化；未返回的调用不补造返回日志。日志记录只承担观察，不控制栈恢复、执行续行或调用完成，日志自身失败不另设处理与补救。

## 术语

| 术语 | 含义 |
|---|---|
| ABI（应用二进制接口） | 一次实际调用的参数、返回值、寄存器及调用帧约定；调用目标和声明确定 ABI，HOST/GUEST 归属与 CPU 模式分别描述其执行环境 |
| C32 / C64 | 分别指使用 x86 C ABI / Windows AMD64 ABI 的代码；只表达所属端内部的调用方式，不表示 HOST/GUEST 线程上下文 |
| [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb) | Windows 在线程上维护的环境数据块；后端只按所属契约访问栈边界、TLS 定位及错误值等字段 |
| [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) | Windows 表示 CPU 现场的数据结构。后端使用与本次实际执行 ABI 相符的系统布局，见 [系统现场](modules/L2-runtime/context.md#context-访问) |
| guest / 样本 | 被仿真的目标程序，及其在真实进程中的地址、栈与环境内容 |
| 宿主 | 执行后端自身代码、持有 `uc_emu_start` 调用帧的本次线程上下文 |
| 接管实例 | `Uc` 构造经 uc_ctl 建立或后端为新线程建立的 Uc；只有它接入后端 |
| 执行域 / 域 | 所属 HOST 或 GUEST 真实线程上下文的简称；各自持有独立栈及所需错误值、异常环境；系统 TLS 原表共用，模块块按索引区分。env 表示 runtime 对这两端上下文环境的保存与恢复 |
| 真实执行 C 帧 | 一次公开执行调用或后端线程根函数在宿主栈上保留的 C 调用帧。后端通过该帧继续 HOST 执行，不为每次 Windows 回调另建执行层 |
| 受管范围 / region | 已登记给后端的地址范围，用于记录 guest 归属及执行权限。范围的划分或归属变化时，由实际完成点在系统实际完成的范围内发布缓存失效，各 Uc 在所属 HOST 执行边界消费，见 [变更失效发布](modules/L2-runtime/memory/memory.md#变更失效发布) |
| 去 X | 撤掉真实进程页的执行权限，使原生执行尝试产生执行访问违例（AV）；满足[我方 NX 归属条件](modules/L2-runtime/context.md#nx-交接)时，由后端接管 |
| landing | NX 处理器保存交接输入后进入的后端汇编落点；该落点恢复 HOST 环境和宿主续行，使后端能继续处理本次交接，见 [NX 交接](modules/L2-runtime/context.md#nx-交接) |
| 我方 NX | 后端按[完整归属条件](modules/L2-runtime/context.md#nx-交接)认领的执行 AV；不据此恢复样本保护或内容 |
| 原生执行 | 由真实线程直接运行机器指令，不经过 Unicorn 仿真；普通 Windows API 采用该路径 |
| 原生交接 | 从仿真切到真实 Windows 调用的一次环境切换，经 `context_transfer` 进入 |
| 宿主续行 | 进入 GUEST 前在真实 HOST 调用帧中捕获的 CONTEXT，配合切出时保存的 HOST 环境。返回时安装同一份续行，恢复 PC、SP 及 ABI 所需寄存器，沿原 C 调用链继续；存储由 context 唯一槽持有，真实调用帧保持存活 |
| 暂停 HOST 现场 | 原 Suspend 成功后采集的真实 HOST CONTEXT，由 context 配对环境唯一持有；Resume 安装以恢复被中断指令，包含硬件调试组，与普通调用帧的宿主续行区分 |
| handler / HOOK | 与目标函数同原型、在原调用前后执行自定义任务的内置 C 实现；模拟、重定向及结果改写以所属模块契约为准 |
| 干预 / 接管 | 后端对执行、参数或目标施加的动作；样本自身行为不构成干预 |

## 线程上下文基础

本节展开 [AGENTS.md 的核心概念](../AGENTS.md#核心概念真实线程上下文与-abi)。WinUc 在同一进程、同一真实线程上配对 HOST/GUEST 两套线程上下文。HOST 执行后端、Unicorn 和 Python；GUEST 承接样本的逻辑 CPU、独立栈及所需线程环境。两端的现场与环境服务各自续行，Windows CONTEXT 只表示其中的 CPU 现场。真实线程身份、CPU 模式、调用 ABI 和内部布局分别回答不同的问题。

### 执行要素及其消费者

| 要素 | 由什么确定 | 在本项目中决定什么 |
|---|---|---|
| 真实线程身份 | Windows 线程对象及后端配对记录 | 定位该线程唯一 Uc、配对环境及线程资源；HOST/GUEST 沿同一真实线程交接 |
| HOST/GUEST 归属 | 当前续行使用哪端的现场、独立栈和线程环境 | 谁的执行正在推进、切出时保存什么以及交回谁的续行；本端普通调用保持该归属 |
| 真实 CPU 执行模式 | 当前真实 CS 对应的处理器子模式 | 当前机器码怎样译码、实际指令如何寻址；本端 x86↔AMD64 按实际 ABI 交接 |
| GUEST 逻辑 CPU 模式 | 同一 Uc 内的 CS 描述符和架构状态 | Unicorn 如何解释样本指令；仿真样本的模式变化只更新该 CPU，HOST 继续执行仿真器 |
| 函数及系统调用 ABI | 实际目标与声明、调用点或系统门约定 | 参数、返回值、调用帧、对齐、shadow space 及外部结构布局；普通函数按地址绑定，直接系统调用按实际 ABI 和本进程模块解析出的服务号定位 |
| 内部布局与地址表示 | 承载 ABI 的对象布局与地址实际来源 | PE32 普通指针为4字节，原生 x64 为8字节；GUEST 地址与 CPU 数值独立保留真实宽度 |
| 对象所有权 | 真实取得、使用和回收关系 | 谁维护资源及其有效期；同一地址空间中的访问者可在当前所属端普通访问该对象 |

例如，PE32 HOST 正在仿真 AMD64 GUEST 时，硬件通常执行 x86 后端代码，样本的 AMD64 状态位于同一 Uc。只有需要原生续行并安装 GUEST 现场后，硬件才按目标 GUEST 模式继续系统调用。HOST 内部执行原生 SDK 操作仍属于 HOST，不改变 Uc 的逻辑模式。

### 执行模式、调用与跨端交接

PE32 后端由 32 位 Python 承载，保留原 x86 API 能力，并通过同一 Uc 的 CS 描述符及架构状态执行 WoW64 混合模式样本。PE32+ 后端继续服务原生 AMD64 样本。模式判断使用 `uc_win_x86_is_amd64`，不另存运行模式或全量 CPU 中转状态。

HOST/GUEST 只区分现场、栈和环境归属。同一端内部 x86↔AMD64 通过公用 ABI 汇编和具体原型适配连接；参数、对齐、保留寄存器和返回由真实调用帧承担。系统恢复按实际接口 ABI 交付现场，复用 Wine 的原生续行、工作帧与异常桥。当前统一 AMD64 `NtContinue` 安装 CS23 的后端路径仍须修正，不能通过修改 Wine 迁就该路径。完整依据见 [WoW64 设计](wow64-design.md)。

### WoW64 样本 API 调用的实际往返

下图以原 x86 HOST 调用链仿真 x86 GUEST、样本调用受监控的 x86 API 为例。各参与者是同一真实线程上的执行角色；TLS 记录和 Uc 是该线程已有的数据，不是额外线程或执行层。图中返回箭头表示真实返回分支，成功后不返回的系统服务沿其实际恢复或终止流程继续。AMD64 GUEST 沿相同 HOST/GUEST 交接，NX 来源按实际 SDK 布局保存。

```mermaid
sequenceDiagram
    participant H as HOST：原 x86 后端调用帧
    participant U as 同一 Uc：GUEST 逻辑 CPU
    participant C as context：现场与环境交接
    participant G as GUEST：实际 x86 Windows 帧
    H->>U: 仿真样本并维护实际逻辑模式
    H->>H: 按实际 x86 地址选择 handler 与签名，保存调用记录
    H->>C: 捕获本次 HOST 续行，交付 Uc 导出的 GUEST 现场
    C->>G: 安装目标模式、独立栈和线程环境
    G->>G: 按原 ABI 执行 handler 或真实 Windows 目标
    opt Windows 调用受管样本 callback
        G->>C: NX 保存实际 GUEST 有效现场
        C->>H: 恢复原 HOST x86 续行及环境
        H->>U: 合入现场，同一 Uc 仿真 callback
        H->>C: 准备 callback 的实际 GUEST 续行
        C->>G: 恢复 GUEST，沿原 Windows 调用帧继续
    end
    G->>G: 原目标按 Windows 原流程返回
    G->>C: 返回受管落点，NX 保存实际有效现场
    C->>H: 恢复原 HOST x86 续行及环境
    H->>U: 合入 GUEST 实际交回的有效组
    H->>H: 匹配实际返回，统一打印参数与结果，继续仿真
```

此图同样适用于本位数的普通 API 和直接 syscall；入口差异在实际 ABI 调用点处理。syscall 实际返回后仍在 GUEST，只有进入受管代码才经 NX 交回 HOST。Windows 维护真实调用帧、WoW64 工作帧及其返回、callback、异常分派与展开，函数返回不自动切回另一端。采集与安装见[线程上下文切换](modules/L2-runtime/context.md#线程上下文切换)，监控与返回观察见 [API](modules/L2-runtime/api.md#调用与返回控制流)。

Get/SetContext 对 Uc 的 CPU 任务以原 Windows 调用成功为前提。暂停目标的 HOST 现场采集和恢复覆盖硬件调试组，以被中断指令续行为准；普通 HOST 续行则按本构建 ABI 捕获。Suspend/Resume 与普通交接共用 context 唯一 HOST 槽，具体时序见[线程职责](modules/L2-runtime/handler/thread.md#线程职责)。

两种构建保留原有本位数监控。PE32 还按原生 ntdll 的实际地址登记 AMD64 NT handler 与签名，复用原 API 类型及待返回栈；监控元数据仍是 PE32 对象。两种 ABI 的 NX 与 SDK 转换归 context，标准未处理通知范围见[异常处理范围](modules/L2-runtime/exception.md#异常处理范围)。

## 执行边界

Windows 接管实例不支持在 Unicorn 用户 hook 中再次调用 `emu_start` 或通过 `run` 启动执行，包括同线程同步调用其它 Uc。hook 返回且本次执行调用结束后才能开始下一次执行；因此不设置执行嵌套层、外层定位保存恢复或相应保护状态。正常 Windows callback 仍属于同一执行循环和真实系统调用链。

跨端交接只恢复目标现场与线程环境，到达目标续行即完成切换；函数参数、shadow space、返回值及普通调用帧由恢复后的实际 ABI 调用点处理。异常投递、handler、日志和资源操作在所属环境中普通调用，不扩张切换端点或建立业务完成协议。输入的来源、保存位置及真实调用关系见[往返时序](#wow64-样本-api-调用的实际往返)、[函数控制流](#函数控制流交接图)和[资源关系](#状态与所有权)。

异常通知供 Python 获知、记录或尝试介入，不保证恢复，也不表示在途 Windows 调用完成或已展开。guest 对普通系统模块权限和字节的修改及其后果交 Windows 和 guest 处理；后端只负责自身施加的 NX、参数改写和重定向。后端自身无法维持交接时按[致命终止](modules/L1-common/trace.md#致命终止)处理。

## 执行主线

```mermaid
sequenceDiagram
    participant P as Python：同一个 Uc 对象
    participant L as loader
    participant U as Unicorn / runtime
    participant G as GUEST 真实调用栈
    P->>L: 构造与 UC_CTL_WIN_INIT
    L->>L: 进程 InitOnce；PE / raw 装载
    L-->>P: 构造返回（尚未调用目标入口）
    alt run(init=True)
        P->>L: 准备本次调用
        L->>U: 准备 TLS、DLL 初始化及目标的真实调用栈
    else emu_start 或 run(init=False)
        P->>U: 使用当前现场或已准备的目标调用
    end
    U->>U: uc_emu_start_internal → runtime_execute
    Note over U,G: run 的前置初始化与目标沿 PC / 返回地址执行<br/>原生往返见上方时序
    U-->>P: 原 UC 收尾、实际计时线程 join 后返回
    P->>U: 读写寄存器 / context / 内存；继续执行
    P->>L: 关闭 Uc
    L->>U: 释放实例资源，清唯一 Uc 槽及缓存登记
    Note over L,U: 线程配对环境和固定样本表保留至各自线程回收边界
```

构造和开始执行分别由脚本控制；依赖 DLL 的初始化归 Windows 装载流程。`run` 的入口选择、RVA / VA 和 DLL 仅初始化行为见 [Python 接口](python.md#run)，启动调用栈见 [RUN 线性启动](modules/L3-loader/init.md#run-线性启动与-dll-context)。普通进程退出沿 Windows 原流程，不保证返回 Python。

## 函数控制流交接图

实线表示调用或现场安装，虚线表示数据交付。HOST/GUEST 是同一真实线程上的执行归属，各自栈和异常环境服务本端续行；系统 TLS 原表及共享 DLL 环境仍由 Windows 维护。

```mermaid
flowchart TD
    INIT["HOST：UC_CTL_WIN_INIT → loader_init<br/>InitOnce：loader_backend_init"] --> BACKEND["common_init → trace_init → common_platform_init<br/>runtime 基础初始化、api_init"]
    BACKEND --> LOADER["loader_image_init<br/>image_pe_init / image_raw_init"]
    LOADER --> INSTANCE["实例持有自有栈分配<br/>Unicorn 持有逻辑 CPU"]
    SCRIPT["Python Uc：run / emu_start"] --> ENTRY["loader_run / uc_emu_start<br/>uc_emu_start_internal → runtime_execute"]
    INSTANCE -.-> ENTRY
    ENTRY --> LOOP["HOST：runtime_execute 内部循环 → uc->vm_start"]
    LOOP --> MEMORY["runtime_memory_query<br/>真实访存、改道或仿真故障"]
    MEMORY -->|取指离开受管范围| ADDRESS["按实际函数地址查询监控"]
    LOOP -->|系统调用指令退出| NUMBER["按服务号查询监控<br/>保留实际 syscall ABI"]
    ADDRESS --> CALL["call_prepare：统一调用准备与 handler 分发<br/>共用 call_pending_t 日志记录栈，未命中照常执行"]
    NUMBER --> CALL
    LOOP -->|故障退出| EXCEPTION["runtime_exception_convert<br/>或实例实际访存异常"]
    CALL --> TRANSFER["本端普通调用准备实际 CONTEXT"]
    EXCEPTION --> TRANSFER
    TRANSFER --> CONTEXT["捕获 HOST ABI 续行<br/>context_transfer<br/>安装 GUEST 环境及目标 CONTEXT"]
    CONTEXT --> GUEST["GUEST：真实 Windows API / syscall / handler<br/>按实际 ABI 执行；调用返回和展开归 Windows"]
    GUEST -->|受管 callback / 返回样本| NX["context_veh → NX landing"]
    NX --> RETURN["context_transfer：GUEST → HOST<br/>原 HOST 流程直接消费实际 CPU"]
    RETURN --> LOG["call_return：消费统一记录栈中真实返回的日志<br/>不控制栈恢复、续行或调用完成"]
    LOG --> LOOP
    GUEST -->|正常返回调用方| CALLER["真实调用方消费结果<br/>同一次 GUEST → HOST 切换"]
    CALLER --> OUT
    GUEST -->|异常| SYSTEM["Windows/Wine 原分派<br/>样本处理器、搜索与展开"]
    SYSTEM -->|处理成功| GUEST
    SYSTEM -->|标准系统未处理入口回调| UNHANDLED["同一次 context_transfer：GUEST → HOST<br/>正常返回 UC_ERR_EXCEPTION 通知 Python<br/>保留 pending 与在途 GUEST 帧"]
    UNHANDLED --> OUT
    SYSTEM -->|系统实际终止| TERMINATE["保持 Windows 原终止行为<br/>不保证返回 Python"]
    LOOP -->|本次执行停止或完成| OUT["保留 TLS Uc，结束本次 HOST 帧<br/>原 UC 收尾及计时线程 join → Python"]
    CHANGE["实际写入 / 内存变更 / 缓存刷新"] --> CACHE["runtime_cache_invalidate / runtime_cache_flush<br/>→ 所属 HOST runtime_cache_sync"]
    CACHE --> LOOP
    WINDOWS["Windows 新线程首次受管 NX"] --> ROOT["context_first_landing：VEH 外 runtime_thread_open<br/>准备独立 HOST 栈及首次现场<br/>context_transfer 恢复本位数 HOST → 取得唯一 Uc"]
    ROOT --> ENTRY
```

| 继续追踪的边界 | 所属模块内的函数图 |
|---|---|
| 初始化、系统资源与诊断终止 | [common](modules/L1-common/core.md#函数控制流交接图) |
| PE/raw、依赖、TLS 载体与失败回收 | [loader](modules/L3-loader/image.md#函数控制流交接图) |
| 执行、线程根、停止与资源关闭 | [runtime](modules/L2-runtime/execute.md#函数控制流交接图) |
| 现场生产、安装、正常续行与线程环境恢复 | [context](modules/L2-runtime/context.md#函数级现场交接图) |
| 访存、region 发布与脚本内存 | [memory](modules/L2-runtime/memory/memory.md#函数控制流交接图) |
| TB/TLB 失效事件与执行循环跳转 | [translation](modules/L2-runtime/memory/cache.md#缓存同步控制流) |
| 故障生产、Windows 搜索/展开与结果消费 | [exception](modules/L2-runtime/exception.md#函数控制流交接图) |
| syscall 服务号与实际 ABI 入口差异 | [指令与原参数位置](modules/L2-runtime/api.md#指令种类与原参数位置) → [统一调用流程](modules/L2-runtime/api.md#调用与返回控制流) |
| 模块登记、COM 方法获取与地址查询 | [api](modules/L2-runtime/api.md#函数控制流交接图) |
| 调用准备、返回日志与范围消费 | [dispatch](modules/L2-runtime/api.md#调用与返回控制流) |
| 同步日志与后端诊断 | [trace](modules/L1-common/trace.md#函数控制流交接图) |
| 各策略的原 API、输出、callback 与自有资源 | [handler 各功能模块](modules/L2-runtime/handler/handler.md) |

首次接入的独立 HOST 栈和现场见[线程自有 HOST 栈](modules/L2-runtime/thread.md#线程自有-host-栈)；已有 Uc 的真实 callback 复用当前循环。

## 数据访问与执行上下文

项目普通自有结构、对象指针、函数指针与 SDK 借用类型按承载 ABI 定义，PE32 使用32位指针，PE32+ 使用64位指针。GUEST 地址和 CPU 寄存器为数值数据，gaddr_t / uint64_t 保留必要宽度，不因此扩大普通 C 指针。两种构建的进程内对象相互独立；32 位后端不访问64位进程地址，也不需要跨位数对象视图。

资源、Uc 或模块 TLS 的归属决定维护与生命周期，不要求为了访问对象切换 HOST/GUEST。普通接口按实际调用 ABI 传参，持久对象按承载 ABI 排列；同一构建内的消费者按对象的真实字段宽度和偏移读取同一存储。外部系统布局按[真实调用边界](modules/L2-runtime/context.md#统一内部接口与外部调用边界)解释，不创建对象副本或业务调用包。

唯一 Uc 定位、已建立 CPU 的数据读写和型号查询可在当前 HOST/GUEST 普通访问；这些接口不执行 Uc 或用户 hook，目标同步和寿命由样本维持。region、reservation 与缓存事件元数据按叶锁契约共享，Unicorn 缓存操作只由所属 HOST 边界执行；资源分配、格式化、日志及归档 IO 使用本次真实调用帧的 ABI。

后端内部取址错误沿来源、位数、上下文和有效期根除，不通过可读性预检、guard 处理、false、默认值、不可读文本或 required-copy 包装隐藏。guest 实际指令故障、真实 Windows API 错误及资源/IO 失败继续由各自明确的语义边界消费，不能用来重新分类后端 bug。

## 两种执行 ABI 的实现归属

| 内容 | ABI 与状态规则 |
|---|---|
| 构建及样本 | PE32 与 PE32+ 独立构建；PE32 内嵌必要的同源 AMD64 代码，服务同一 Uc 的混合模式执行 |
| 编译条件 | `_WIN64` 表示实际 SDK ABI；`WINUC_WOW64_NATIVE` 表示 PE32 内的 AMD64 同源单元 |
| 业务源码 | 每模块一份；AMD64 NT 业务复用原 x64 函数体，ABI 汇编只适配具体原型 |
| 内部对象 | PE32 Uc、线程、API 和内存元数据保持原布局；AMD64 消费者按 PE32 编译器交付的字段偏移及宽度访问唯一存储 |
| GUEST 地址与 CPU | 数值按实际需要保存，不将数值宽度等同于 C 指针宽度 |
| Windows 参数及现场 | 外部 SDK 按实际接口解释；WoW64 环境唯一 HOST/GUEST 两槽均使用 AMD64 SDK 布局，直接与同一 Uc 转换 |
| 系统操作 | x86 保留普通 Windows API；AMD64 内部依赖闭合到本进程原生 ntdll，不另装 kernelbase64 |
| HOST/GUEST 切换 | context_transfer 保存来源环境并恢复目标模式、现场和独立栈；到达目标续行即完成 |
| 原生代码 | 同源 AMD64 COFF 合并为 PE32 可链接容器，保留重定位及展开信息；context 按原初始化边界登记展开表 |
| handler 链接 | 使用普通内部函数符号，实际参数遵循准确函数原型 |

两种 ABI 都会取得或释放的对象类别完整迁到 `common_shared_alloc/free`，通过系统地址约束取得 PE32 可寻址的低地址 VM；只在 PE32 使用的对象保留原堆。原生局部临时对象使用原生 VM，资源不增加来源标签。共享元数据保持原唯一所有者和叶锁，不能持锁执行 Unicorn、切换或访问 guest 内容。

## 状态与所有权

```mermaid
flowchart TD
    TLS["HOST 后端模块静态 TLS<br/>runtime_host_tls_t：唯一线程元数据"]
    GUEST["GUEST"] -.->|common_thread_tls 借用定位| TLS
    TLS -->|record 定位| RECORD["全局线程记录<br/>身份句柄、唯一 Uc 槽、缓存登记节点"]
    RECORD -.->|存活期间借用| UC["Uc<br/>GUEST 逻辑 CPU、hooks、翻译缓存、自有栈"]
    PUBLIC["公开构造：context_init / runtime_init 按交接需要 prepare"] -->|取得存储；不捕获CPU、不建Uc| ENV["唯一 context 环境<br/>两端 TEB32/TEB64 值<br/>HOST/GUEST 两个 AMD64 SDK 槽"]
    FIRST["未接入线程首次认领NX"] -->|系统来源借用期内 prepare 后立即保存| ENV
    TLS -->|PE32不透明指针| ENV
    TLS --> VIEW["固定样本 TLS 寻址数组"]
    TLS --> LOG["call_state_t / pending、线程日志句柄"]
    TRACE["common trace"] -.->|借用句柄写文本| LOG
    HOST["实际 HOST 调用帧"] -->|切出前捕获续行；恢复后消费| ENV
    SYS["Windows 维护并回收<br/>系统 TLS 根、索引、模块块、GUEST 原栈"]
    VIEW -.->|槽 0 / 样本索引借用同一块| SYS
    FRAMES["GUEST 真实调用帧<br/>在途调用、callback、异常展开、DLL 启动 CONTEXT"] -->|由系统维持实际调用关系| SYS
```

```mermaid
flowchart LR
    PREPARE["公开构造按需准备环境与两槽<br/>或首次认领 NX 在来源借用期内 prepare 并保存"] --> PAIR["建立线程配对"]
    PAIR --> LIVE["发布唯一记录<br/>必要时取得自有 HOST 栈"]
    LIVE --> OPEN["建立唯一 Uc<br/>登记缓存；持有实例资源"]
    OPEN --> STOP["执行 / 停止 / 返回 / 继续<br/>保留同一 Uc、配对与未返回 pending"]
    STOP --> CLOSE["Uc 关闭<br/>先撤销缓存登记、清 Uc 槽<br/>再释放 CPU、实例栈、pending 和脚本内存"]
    CLOSE --> KEEP["保留记录、身份句柄、配对环境<br/>固定样本表、线程日志句柄"]
    KEEP -->|后续再次构造| OPEN
    STOP --> DETACH["DLL_THREAD_DETACH<br/>清 Uc 槽及缓存登记<br/>仅关闭线程创建且无公开调用方的 Uc"]
    KEEP --> DETACH
    DETACH --> FREE["结束线程资源消费者<br/>释放自有 HOST 栈、样本数组，关闭日志"]
    FREE --> UNPAIR["context_env_close<br/>摘链后释放环境、两SDK槽与记录<br/>关闭身份句柄"]
```

固定样本表每线程建立一次，只供仿真 TEB 寻址，不安装进真实 TEB，后续系统 TLS 扩容不重建该表。系统模块块按模块索引区分，其他 DLL 共用实际系统 TLS 环境；动态 TLS / FLS 继续沿系统存储、回调和生命周期。线程布局、配对及回收见 [thread](modules/L2-runtime/thread.md#后端线程-tls-统一布局) 与 [context](modules/L2-runtime/context.md#配对环境建立与回收)。

```mermaid
flowchart LR
    LOADER["loader 装载成功"] -->|引用保留进程期，Uc 关闭不释放| IMAGE["样本映像、依赖、原路径、TLS 载体"]
    MEMORY["memory<br/>唯一 reservation 记录，借用 owner Uc"] -->|Uc 关闭释放| ALLOC["脚本分配的真实地址范围"]
    CHANGE["内存变更实际完成点"] -->|分配、改权、映射、release / unmap| REGION["region<br/>guest 归属与 current_x / allocation_x"]
    CHANGE -->|实际完成点发布变更范围| CACHE["cache<br/>记录节点、事件和消费游标"]
    WRITE["公开 UC 写入 / 系统指令缓存刷新"] -->|发布范围或全清事件| CACHE
    CACHE -->|所属 HOST 消费| TB["Unicorn TB / TCG arena / PageDesc"]
    API["api<br/>模块导出与服务号监控索引"] -->|真实模块移除时撤销、释放| INDEX["函数项、别名及定义引用"]
    COMMON["common<br/>进程期日志目录、诊断文件与平台事实"] -.->|初始化后借用| RUNTIME["runtime 各模块"]
```

完整布局和接口按所属主题维护：[实例字段](modules/L2-runtime/execute.md#实例状态)、[loader](modules/L3-loader/image.md#状态)、[memory](modules/L2-runtime/memory/memory.md#脚本分配归属)、[region](modules/L2-runtime/memory/region.md#region-状态与发布)、[cache](modules/L2-runtime/memory/cache.md#跨实例变更与所有权)、[API 索引](modules/L2-runtime/api.md#系统调用索引与登记)、[系统现场格式](modules/L2-runtime/context.md#context-访问)、[日志](modules/L1-common/trace.md#职责与输出)。

## 对象状态

后端只保存 Windows 无法直接回答、但策略必须跨调用识别的事实。模块装卸通知提供的范围服务符号索引；真实模块、文件、section 和线程句柄的生命周期继续归 Windows。句柄副本仍指向同一线程记录，关闭样本句柄不结束配对。

```mermaid
flowchart LR
    SERVICE["WMI 查询 / GetObject"] -->|建立并交付| COM["wbem 自有 COM 身份<br/>枚举器、结果对象、已完成调用结果"]
    PLAN["只读查询计划与固定 schema"] -->|对象引用期间使用| COM
    COM -->|最后 Release| FREE["wbem 释放对象及其自有资源"]
    DIALOG["UI 模态真实调用帧<br/>原回调、确认请求"] -.->|线程私有定位| CALLBACK["实际窗口回调"]
    WINDOWS["Windows"] -->|管理窗口、调用返回与异常展开| DIALOG
```

对象内部关系与接口分别见 [WMI](modules/L2-runtime/handler/wbem/wbem.md#wmi-对象的状态与所有权) 和 [UI](modules/L2-runtime/handler/ui.md#dialogbox-调用与状态)。时间与硬件画像由各自模块持有，系统查询、CPUID / TSC、WMI 和设备 handler 使用同源数据，见 [time](modules/L2-runtime/time.md#时间视图公共声明)、[hardware](modules/L2-runtime/handler/hardware/hardware.md#必需硬件画像) 与 [system](modules/L2-runtime/handler/system.md#系统信息与处理器查询)。

## 平台范围

平台范围为 Windows 10、Windows 11 的 x64 与 WoW64 x86，以及固定 Wine 12.0-rc2 的 x64 与新 WoW64 x86；Wine 固定源码及部署方式见[运行指南](guide.md#wine-构建与运行)。不扩展系统版本兼容范围或维护额外的版本探测与兼容分支。后端与承载进程的 PE 位数相同；在 Wine 中也使用同位数的 Windows Python。分析 x86 EXE/DLL 样本时，使用 PE32 格式的后端 DLL、32 位 Windows Python 和 `UC_MODE_32`。Wine 是一等平台，四种平台分别评价；x86 接管只面向 WoW64。

PE32 后端以 `UC_MODE_32` 创建同一逻辑 CPU，运行模式随实际 CS 描述符及架构状态变化，公开寄存器/context、停止及继续均操作同一 Uc。PE32+ 后端以 `UC_MODE_64` 服务原生 AMD64 样本。PE32 混合模式的原生依赖限定为 ntdll；原 x86 和独立 x64 监控完整保留，新增 AMD64 NT 覆盖不扩展为全部 Win64 DLL 的监控。见 [API](modules/L2-runtime/api.md#注册与填表)、[context](modules/L2-runtime/context.md#线程上下文切换) 及 [WoW64 设计](wow64-design.md)。

宿主执行策略和系统现场要求见 [exception 平台约束](modules/L2-runtime/exception.md#平台约束)。后端不提供跨运行恢复。Unicorn 保存的 context 也不是 Windows 栈、对象或进程状态的快照。内核驱动和 guest fiber 不在当前后端范围内。

## 源码目录

源码按 common、runtime、loader 三个功能整体组织。`runtime.h` 统一维护执行主线、Unicorn 集成边界、真实线程记录、唯一后端 TLS 组合布局和跨模块执行协作声明；各模块头文件及实际消费者见 [runtime 的源码声明归属](modules/L2-runtime/runtime.md#源码声明归属)。

```text
src/backend/
├── common/                       系统资源、PE读取与日志
│   ├── common.h
│   └── core.c / pe.c / trace.c
├── runtime/
│   ├── runtime.h
│   ├── execute.c                  原UC执行、退出和停止继续
│   ├── uc_context.c / uc_context.h 同一Uc与实际SDK现场直接转换
│   ├── wow64/                     公用ABI汇编及具体原型适配
│   ├── thread.c                   唯一Uc、独立栈、TLS环境及线程身份
│   ├── time.c                     时间基准、共享页及仿真TSC
│   ├── exception.c                UC故障转换、系统投递和未处理通知
│   ├── context/                   唯一线程上下文切换与必要现场格式转换
│   │   └── context.h / context.c / context_state.c / context_veh.c / context_x86.asm / context_x64.asm
│   ├── memory/                    真实内存、页面访问、region与缓存协作
│   │   └── memory.h / memory.c / uc_memory.c / region.c / access.c / atomic.c / cache.c
│   ├── api/                       全导出函数索引、签名、调用和系统门分发
│   │   └── api.h / api.c / call.c
│   └── handler/                   总领具体API的完整动态干预
│       ├── hardware/              唯一画像、拓扑、设备身份、目录和固定IO生成
│       │   └── hardware.h / hardware.c / hardware_topology.c / hardware_query.c
│       ├── wbem/                  WMI 服务、固定画像、查询、枚举和结果对象
│       │   └── wbem.h / wbem_int.h / wbem.c / wbem_profile.c / wbem_query.c / wbem_enum.c / wbem_view.c
│       ├── dxgi.h / dxgi.c        DXGI 方法登记与描述输出
│       └── 具体API实现            memory_hook、thread、time、process、system等
└── loader/
    ├── loader.h / image.c / init.c
    └── loader_x86.asm / loader_x64.asm  装载、InitOnce、GUEST 线性 RUN 及其实际 ABI 调用点
```

runtime/time.c 维护共用时间基准，handler/time.c 完成实际时间 API；runtime/thread.c 维护线程环境和身份，handler/thread.c 完成线程 API，两者按实际职责直接协作。每个实际 API 是完整动态干预单元，普通真实调用、callback 和异常展开交 Windows 处理。

文档按同样的三个功能整体组织，具体主题、子文档及阅读路径见[统一入口](README.md#内部设计)。源码目录承载实现分工，文档主题连续说明完整职责和协作；例如 `api/api.c` 与 `api/call.c` 的索引、调用、系统调用及日志共同归 [API 主题](modules/L2-runtime/api.md)，WMI 的固定类、属性、实例路径与取值归 [wbem_profile](modules/L2-runtime/handler/wbem/wbem_profile.md)。

## 协作与规范

全项目通用规则、审计流程、编码规范与验证要求见 [AGENTS.md](../AGENTS.md)。
