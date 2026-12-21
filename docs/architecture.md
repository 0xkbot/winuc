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

后端按 common、runtime、loader 三个完整功能整体分层。语义上强关联、共同维护实际现场和执行链的能力归同层；同层可以直接协作。handler 已并入 runtime，层内不再按状态、算法、API 策略或执行步骤划分新的依赖层。

| 层级 | 完整职责 | 向上层提供的能力 |
|---|---|---|
| L1 common | 私有资源、地址与布局基础声明、TLS 定位、业务无关的日志与诊断 | 系统资源和基础定位、同步日志及后端实际失败记录 |
| L2 runtime | 同一Uc的执行、线程环境与上下文交接、异常、内存、region、缓存、API索引、签名、调用记录及全部动态handler | 原UC执行与状态能力、真实Windows调用、动态API干预及其实际结果 |
| L3 loader | 进程初始化组合、Windows接管构造、PE/raw装载、TLS载体、RUN及整体关闭 | 原Uc控制入口所需的装载、启动和资源收尾结果 |

```mermaid
flowchart TD
    L["L3 loader：装载、初始化组合、RUN与关闭"] --> R["L2 runtime：执行、现场、异常、内存、API及handler整体"]
    R --> C["L1 common：系统资源、基础定位、日志与诊断"]
    L --> C
```

runtime 内的硬件画像、时间API、CPUID/TSC和共享页使用同一份数据并直接协作，不需要跨层回调。具体API仍按导出函数项动态关联 handler：没有 handler 的函数直接进入真实 Windows 目标；没有签名的已识别导出仍记录名称。syscall 按服务号选择同样的监控与干预，无 handler 或索引未命中时保持原服务号、寄存器、SP 与参数区交 Windows 执行；签名为空不取消已有 handler 的模拟、重定向、结果改写等干预，也不阻止原调用；执行不依赖日志签名或已知 C 原型。一个实际API的全部干预在同一个handler中完成，不按反调试、画像、时间或日志拆成多份。

符号索引覆盖所有模块的全部导出函数，按 DLL → 固定导出表 → 导出函数项组织。每条导出名称和所属模块关系保留，handler和签名分别可为空。索引契约见[API索引](modules/L2-runtime/api.md)，导出别名与 handler 共用规则见[handler 规范](modules/L2-runtime/handler/handler.md#定位)。

日志是按可用契约使用的基础设施，承载 ABI 的 API 名称、参数、结果和干预日志始终开启，不设计日志自身失败的处理与补救。API 入口将逻辑实参值保存在线程 TLS 待返回队列，实际返回时与结果统一打印；入口不为参数日志展开指针目标，void 返回同样消费记录并打印参数，未返回的调用不补造返回日志。common只消费最终文本，不查询Uc、pending或具体策略。loader解释路径、实际基址、RVA、初始TLS、DllMain及主模块身份；runtime消费已交付的现场和寻址事实，不反向读取loader私有状态。首次线程NX接入留在runtime，不再次进入loader构造。

### 跨层接口与状态归属

| 现有能力或状态 | 所属整体与真实消费者 |
|---|---|
| trace_init、trace_log/vlog、common_failure_record/fatal 及日志句柄 | 日志初始化、格式化与 IO 归 common；common 持有进程期目录与诊断文件，runtime 线程 TLS 直接持有线程日志句柄并负责取得、关闭，trace 借用写入，不读取 Uc 或 pending |
| 真实计数器与 HOST 后端模块 TLS 块定位 | common 的通用系统和寻址能力；保留实际所需的既有接口，runtime 安装配对关系，common 日志只定位本单元字段，不依赖 runtime 执行实现 |
| 唯一 Uc、CPU、配对环境、线程身份索引及静态 TLS 寻址视图 | runtime 内的唯一状态；现场、访存、异常和线程接入直接协作，不建立独立 state 对象或复制资源 |
| reservation、region 表与锁、实际页面/NX、缓存事件 | runtime 内部协作；层内 handler 与 loader 使用实际需要的分配、查询、改权完成和失效发布接口，不取得内部表根或锁 |
| api_register_module、api_match、API_EXPORT 宏、api_export_t | runtime 内部模块登记、函数索引与动态干预的关联；静态 handler 与签名编译期登记，COM 方法由 api_init 主动获取 |
| 签名图、call_state_t、call_pending_t | runtime 的统一调用解释与日志记录；普通调用和 syscall 的入口共用一个记录栈，保存名称、实参值及返回边界，真实返回按返回地址匹配后统一打印参数与结果；这些记录不控制执行、栈恢复、续行选择或调用完成。handler 只写动作行，common 只接收最后形成的文本 |
| 具体 API 的静态 handler 表、同原型入口、多项干预及原函数调用 | handler 的一个完整处理过程；内部各项功能的顺序和依赖在该 handler 内解决，不拆成多个功能处理器 |
| INIT/RUN 的 path、RVA、映像初始化与整体关闭 | loader 的实际控制输入与编排；runtime 只执行已经准备好的现场和调用栈，不解释映像类型或反向调用 loader |
| 映像原路径、进程期模块引用与身份恢复责任 | loader 唯一管理；运行时所需的实际寻址事实由装载交付，后续执行和首次线程接入直接使用已交付数据 |

层级合并不增加接口数量、调用包装或状态副本。现有接口按实际生产者和消费者归属；需要调整输入或可见性时，必须连同完整声明及全部消费者一起设计。handler 的内部完整调用流程保持集中，公共能力不能反向读取 handler 的私有策略状态。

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
| 真实 CPU 执行模式 | 当前真实 CS 对应的处理器子模式 | 当前机器码怎样译码、实际指令如何寻址；后端只维护本构建位数的执行 |
| GUEST 逻辑 CPU 模式 | 同一 Uc 内的 CS 描述符和架构状态 | Unicorn 如何解释样本指令；仿真样本的模式变化只更新该 CPU，HOST 继续执行仿真器 |
| 函数及系统调用 ABI | 实际目标与声明、调用点或系统门约定 | 参数、返回值、调用帧、对齐、shadow space 及外部结构布局；普通函数按地址绑定，直接系统调用按实际 ABI 和本进程模块解析出的服务号定位 |
| 内部布局与地址表示 | 承载 ABI 的对象布局与地址实际来源 | PE32 普通指针为4字节，原生 x64 为8字节；GUEST 地址与 CPU 数值独立保留真实宽度 |
| 对象所有权 | 真实取得、使用和回收关系 | 谁维护资源及其有效期；同一地址空间中的访问者可在当前所属端普通访问该对象 |

例如，HOST 正在仿真一个 x64 GUEST 时，硬件执行的是 HOST 后端代码，样本的 x64 状态位于 Uc。只有需要原生续行并安装 GUEST 现场后，硬件才按目标 GUEST 模式继续样本调用。两端都使用本构建位数，系统调用及异常回调按该 ABI 执行。

### 固定位数、调用与跨端交接

每个接管进程只执行一种位数：32 位 Python、PE32 后端与 x86 样本配套，64 位 Python、PE32+ 后端与 AMD64 样本配套。HOST/GUEST 的区别是现场、栈和环境归属；两端使用本构建的同一 ABI。项目不支持天堂之门或运行中跨位数执行，不在 PE32 中加入 AMD64 代码。Windows/Wine 为 x86 API 维护的 WoW64 系统服务转换仍由系统完成。

| 实际流程 | 保存责任与结果 |
|---|---|
| HOST 仿真 GUEST | 同一 Uc 保存本位数的逻辑 CPU，真实线程执行 HOST 后端代码 |
| 当前线程 HOST/GUEST 交接 | context_transfer 保存来源环境，恢复目标本位数的 CPU、独立栈与环境 |
| x86 API 的 WoW64 系统转换 | Windows/Wine 维护转换、工作栈与返回，后端沿原 x86 调用帧继续 |
| 所属端普通函数调用 | 调用点按本构建 ABI 交付参数并维护真实调用帧 |

### WoW64 样本 API 调用的实际往返

下图以原 x86 HOST 调用链仿真 x86 GUEST、样本调用受监控的 x86 API 为例。各参与者是同一真实线程上的执行角色；TLS 记录和 Uc 是该线程已有的数据，不是额外线程或执行层。图中返回箭头表示真实返回分支，成功后不返回的系统服务沿其实际恢复或终止流程继续。WoW64 的 NX 接管只处理 x86 异常，图中的 callback 与返回落点均为 x86。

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

HOST/GUEST 交接恢复本构建位数的目标 PC/SP 及独立环境；32 位后端的 HOST 续行来自仍存活的 x86 调用帧，64 位后端来自 AMD64 调用帧。采集、系统格式和完成边界见[线程上下文切换](modules/L2-runtime/context.md#线程上下文切换)。

承载 ABI 的受监控 handler 在原函数前后执行任务，参数错误、句柄权限及原返回结果由真实原入口处理；Get/SetContext 对 Uc 的自定义 CPU 任务以原调用成功为前提。Suspend 先由 Windows 暂停目标真实线程，将真实 HOST CONTEXT 保存到目标 context 唯一槽，再安装 Uc 表示的 GUEST 现场及环境；Resume 先从同一槽恢复 HOST CONTEXT 及既有 HOST 环境，再调用原入口。暂停交接覆盖硬件调试寄存器，保存范围以恢复被中断指令为准，与普通函数 HOST 续行的 ABI 范围区分。Windows 实际恢复后继续 HOST 中的仿真器执行，见[线程职责](modules/L2-runtime/handler/thread.md#线程职责)。

两种构建分别按本位数的真实函数地址登记 handler 和签名，并处理自身异常。PE32 静态登记保存 x86 入口，PE32+ 静态登记保存 AMD64 入口；API、日志和异常路径与实际调用 ABI 一致。完整范围见[异常处理范围](modules/L2-runtime/exception.md#异常处理范围)。

syscall 是 ABI 不同的特殊函数调用，源码合入 `call.c`；[API 单篇主题](modules/L2-runtime/api.md)连续维护索引登记、服务号定位、编号解析、实际 ABI 差异、统一调用准备、handler 分发、日志及返回观察。源码仍由 `api/` 目录中的 `api.c` 与 `call.c` 分工。普通 API 与 syscall 共用 `call_pending_t`、`call_state_t` 日志记录栈和 `call_return`，不保留独立 syscall 状态、日志队列或重复调用层。两种入口共用 HOST/GUEST 交接、实际 GUEST 调用和 NX 返回主线。必要参数差异只在实际 ABI 调用点处理，调用、返回、callback、异常搜索、分派、展开及 WoW64 工作帧由 Windows/Wine 沿真实流程维护。系统调用实际返回到调用点下一条后仍属于 GUEST；进入受管代码时由既有 VEH 保存现场，经同一上下文切换恢复 HOST，再由同一 Uc 继续仿真。后端不另建固定 gate、专用返回出口或执行返回匹配队列。

承载 ABI 的名称、原始入口实参和返回边界只保存为本线程 TLS 日志记录，实际返回后打印；日志记录不承担栈恢复、续行选择或调用完成判定，不作为切换业务参数，也不用于改写原参数区。handler 为空或索引未命中时照常交 Windows 执行；签名仅决定参数观察和格式化，不能成为执行许可。

## 执行边界

Windows 接管实例不支持在 Unicorn 用户 hook 中再次调用 `emu_start` 或通过 `run` 启动执行，包括同线程同步调用其它 Uc。hook 返回且本次执行调用结束后才能开始下一次执行；因此不设置执行嵌套层、外层定位保存恢复或相应保护状态。正常 Windows callback 仍属于同一执行循环和真实系统调用链。

执行、接口和结构体设计均遵循[线程上下文基础](#线程上下文基础)。HOST 执行 Unicorn、脚本 hooks 及后端自身的系统调用；样本的真实 Windows 调用、handler 与其中的异常处理属于 GUEST。Windows 的参数转换、异常分派和系统保存状态沿原调用流程执行；后端跨端操作只使用线程上下文切换。自有对象的数据操作留在当前上下文，详见[数据访问与执行上下文](#数据访问与执行上下文)。

每个真实线程只有一个存活的接管 Uc，并与一对 HOST/GUEST 环境配对。身份句柄、唯一 Uc 槽和缓存登记节点放在同一条全局线程记录中；唯一 HOST 现场由 context 配对环境持有；环境、调用记录和视图由 HOST 后端模块 TLS 持有。执行开始、停止和返回不改变配对，Windows 的真实 callback 也复用同一 Uc。Uc 关闭只清槽及缓存登记，线程记录、身份句柄及 context 唯一 HOST 存储保留至解除配对。GUEST 通过 `common_thread_tls()` 定位同一份 HOST 后端存储；Windows 维护真实系统 TLS 表及模块块，不按 HOST/GUEST 另建系统表，定位见[后端 TLS 定位](modules/L2-runtime/thread.md#后端-tls-定位)。

Uc 持有 GUEST 的唯一逻辑 CPU，以及确实由该 Uc 取得的栈分配。两端线程环境则属于真实线程，不因 Uc 使用 CPU 或栈而转移所有权。Windows 在途调用、callback 和展开状态保留在 GUEST 的真实调用帧中。HOST 在实际切出前把恢复续行保存到配对环境的唯一槽；恢复后结束本次现场有效期，原调用帧仍由真实调用链维持。

`run` 的初始 TLS、DLL 初始化、改写后的自动启动入口与目标沿真实 GUEST 调用栈顺序执行，下一步由 PC 和返回地址表达。暂停后继续同一 CPU 与栈，不保存启动阶段枚举或由 HOST 逐步派发；调用时序及参数有效期见 [RUN 线性启动](modules/L3-loader/init.md#run-线性启动与-dll-context)。

后端通过同一套环境切换完成跨端交接：先保存来源端的即时环境，再安装调用方提供的目标现场与环境，最后从目标续行继续。NX 的来源是 Windows 已捕获的现场，必要值在系统记录的借用期内保存；HOST 续行由真实调用帧捕获；仿真进入 GUEST 的输入则从同一 Uc 导出。这些输入来源不同，但不需要不同的执行对象、往返协议或上下文切换机制。

异常投递、handler、日志、初始化与资源释放都是所属环境内部的行为；它们通过普通函数参数取得输入、返回实际结果或沿本帧异常边界展开。x86/AMD64 的系统布局与函数原型差异在实际边界处理；跨端时由同一次线程上下文切换恢复目标现场和环境，具体顺序归 [context](modules/L2-runtime/context.md#线程上下文切换)。业务不扩张切换端点，不建立业务载荷、完成标记、收尾状态或专用消费者。

```text
真实线程
├── HOST 后端 TLS：唯一 Uc 引用、线程资源、配对 HOST/GUEST 环境
│   ├── call_state_t：普通调用和 syscall 共用的 call_pending_t 日志记录栈
│   └── runtime 缓存：登记节点及事件游标
├── GUEST 定位：common_thread_tls() 借用上述同一后端存储
├── Uc：唯一逻辑 CPU、原 UC hooks 与缓存
├── HOST 实际调用帧：原调用关系与续行；CPU 现场保存在 context 唯一槽
└── GUEST 实际调用帧：Windows 在途调用、callback、展开、局部参数与续行
```

| 跨域交接 | 数据与时序 |
|---|---|
| 唯一环境切换 | 保存来源端的即时环境，安装目标端环境和现场；恢复后从目标续行继续普通控制流 |
| NX 输入 | 在 Windows 现场的借用期内保存 HOST 随后实际需要的有效组，再通过统一切换交回；不建立另一套执行对象或往返协议 |
| 同步调用 | 调用方的真实帧保存恢复续行，实际消费者通过指针、复制值或结构体参数取得输入和结果 |
| 仿真进入 GUEST | 从本线程唯一 Uc 导出 CPU，为当前目标准备系统现场 |
| 当前上下文内的数据操作 | 按普通接口与承载对象布局访问唯一存储，不建立 HOST 服务调用 |
| 样本发起且可能回调样本的 Windows 操作 | 留在 GUEST；真实返回、异常搜索、展开交系统，不建立 callback leave/post 协议 |
| 域内业务 | 异常投递、handler、日志、初始化和资源释放都是所属环境的普通调用；返回实际结果或沿本帧异常边界展开 |
| 域内 ABI | x86/AMD64 系统布局与调用要求不成为第三种环境或独立执行控制层 |
| 禁止扩张切换 | 不因业务参数、完成标记或收尾扩大端点；不以业务载荷判断现场范围；不增加只服务于中转的结构、状态和消费者 |
| 状态定位 | HOST 直接访问所属模块 TLS；GUEST 经 common_thread_tls() 借用同一 HOST 后端存储，不复制状态；不聚合统一实例或执行对象，不包裹端点、环境包或 ABI 桥，CONTEXT 恢复后沿原 C 帧继续 |
| 样本异常 | Windows/Wine 先分派并调用样本处理器；处理成功沿系统现场继续，系统未处理入口回调才经同一切换向 Python 返回 UC_ERR_EXCEPTION |
| 未处理异常通知 | Python 可获知、记录错误或尝试介入。通知不表示 Windows 调用已经完成或已展开，因此保留 pending，也不主动取消调用；系统实际终止时不保证返回 Python |

完整接口与有效期见 [runtime 唯一环境切换契约](modules/L2-runtime/execute.md#唯一环境切换契约)和[现场存储](modules/L2-runtime/context.md#现场存储)。

| 职责 | 所有者 |
|---|---|
| Python 执行与分析入口、需要适配的方法 | WinUc 封装；通过同一对象访问 UC 能力，见 [Python 绑定](python.md#平台与对象) |
| guest 指令、寄存器、翻译缓存、原有 hooks | Unicorn，由 WinUc 调用；执行协作见 [runtime](modules/L2-runtime/execute.md#执行入口与宿主续行) |
| 执行域切换、TEB 与错误值交接 | 当前真实线程的配对 HOST/GUEST 环境；本次续行由实际调用帧捕获，Windows 回调共用当前执行循环 |
| guest 执行权限与我方 NX 对应关系 | Windows 后端 region；提交、R/W 和 guard 由 Windows 提供 |
| 普通 API、模块装载、资源、调度及异常分派 | Windows；固定画像查询与回调按[硬件画像直接应答](modules/L2-runtime/handler/hardware/hardware.md#固定画像直接应答)处理 |
| 系统静态 TLS 与样本寻址 | Windows 维护系统原表、模板初始化、模块索引、扩容和模块块回收；样本与宿主模块块不同，其他 DLL 共用环境；thread 只建立固定样本表供仿真寻址，见 [thread](modules/L2-runtime/thread.md#静态-tls-寻址视图) |
| 内存与线程控制、反调试、时间与硬件画像 | 内置同原型 handler |
| WMI、DXGI、传感器及一致硬件画像 | 内置 handler、API 导出函数项与 COM 方法登记 |
| 普通 API 名称识别、参数格式化及我方干预记录 | api 在模块登记时关联名称、handler 和签名；dispatch 按实际地址查两级索引并格式化，trace 写文本 |

guest 修改普通系统模块的权限或内容，以及由此引发的异常，仍由 Windows 和 guest 处理。后端只处理自身施加的 NX、参数改写和重定向。无法维持这些交接时，按[致命终止](modules/L1-common/trace.md#致命终止)处理。

## 执行主线

进程内首次调用 `UC_CTL_WIN_INIT` 时，先完成[后端初始化](modules/L3-loader/init.md#后端生命周期)，之后才能进入下列执行主线。图中展示的是会返回的原生调用；普通进程退出仍执行 Windows 的退出流程，不转换为库调用返回。

```mermaid
sequenceDiagram
    participant P as Python 分析脚本
    participant F as Uc
    participant E as uc_emu_start 控制 / env
    participant U as Unicorn 内层执行
    participant H as dispatch / 同原型 handler
    participant W as Windows
    P->>F: emu_start(begin, until, timeout, count)
    F->>E: uc_emu_start
    E->>E: 建立本次真实 C 帧
    E->>U: 执行当前 Uc CPU
    U-->>E: 内层退出，准备原生交接
    E->>H: 保存 HOST 续行，context_transfer 安装 GUEST 现场与环境
    H->>W: 按真实原型执行原 API 或具体策略
    opt 原 API 回调 guest
        W->>E: 我方 NX；保存实际 GUEST 现场并进入 landing
        E->>U: 恢复 HOST 续行，同层内部循环执行回调
        U-->>E: 回调交回 Windows
        E->>W: context_transfer 继续原 Windows 调用帧
    end
    W-->>H: 原返回值、输出及 Windows 错误值
    H-->>E: 按原 ABI 返回，受管落点经 NX
    E->>U: landing 恢复 HOST 续行，导入实际现场并继续仿真
    U-->>E: 公开执行调用的停止条件
    E-->>F: 保留 TLS Uc，沿原调用帧返回 uc_err
    F-->>P: 返回本次执行结果
    P->>F: 寄存器 / context / 内存读取和修改
    P->>F: emu_start，继续样本执行
```

执行入口约束、Windows 回调与停止条件见 [runtime](modules/L2-runtime/execute.md#执行入口与宿主续行)；handler 完成调用的时序见 [dispatch](modules/L2-runtime/api.md#同原型-hook-完成一次调用)。

## 函数控制流交接图

下图给出模块协作的设计边界。HOST/GUEST 表示真实线程上下文，C32/C64 表示实际调用 ABI；异常环境与栈按所属端续行保存，系统 TLS 原表和共享 DLL 环境由 Windows 维护。实线表示调用或现场安装，虚线表示数据传递。跨端经过同一线程上下文切换，恢复目标执行模式及独立环境后继续原调用链。

```mermaid
flowchart TD
    INIT["HOST：UC_CTL_WIN_INIT → loader_init<br/>InitOnce：loader_backend_init"] --> BACKEND["common_init → trace_init → common_platform_init<br/>runtime 基础初始化、api_init"]
    BACKEND --> LOADER["loader_image_init<br/>image_pe_init / image_raw_init"]
    LOADER --> INSTANCE["实例持有自有栈分配<br/>Unicorn 持有逻辑 CPU"]
    SCRIPT["Python Uc：run / emu_start"] --> ENTRY["loader_run / uc_emu_start<br/>uc_emu_start_internal → runtime_execute"]
    INSTANCE -.-> ENTRY
    ENTRY --> LOOP["HOST：runtime_execute 内部循环 → uc->vm_start"]
    LOOP --> MEMORY["runtime_tlb_page / runtime_access_result<br/>真实访存、改道或仿真故障"]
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
    WINDOWS["Windows 新线程首次受管 NX"] --> ROOT["context_first_landing：VEH 外 runtime_thread_open<br/>准备独立 HOST 栈及首次现场<br/>context_transfer 恢复 HOST x86 → 取得唯一 Uc"]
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

首次 HOST 入口取得唯一 Uc 后，进入原 UC 执行核心 `uc_emu_start_internal`，再到 `runtime_execute`；沿用原执行限制和正常收尾，不直接绕过核心进入执行循环。已有 Uc 的 Windows callback 复用当前 Uc 和循环，不再次建立首次入口。首次接入和公开执行都使用真实 HOST 调用帧；线程 TLS 持有环境与唯一 HOST 现场，Uc 持有逻辑 CPU，各 Windows 栈和实际调用帧的临时安装 CONTEXT 按其取得、使用关系归属，不建立中间执行层。首次接入取得的 HOST 栈仅归[线程模块 TLS](modules/L2-runtime/thread.md#线程自有-host-栈)，不并入 Uc 自有样本栈或 Windows 原 GUEST 栈的所有权。

## 数据访问与执行上下文

项目普通自有结构、对象指针、函数指针与 SDK 借用类型按承载 ABI 定义，PE32 使用32位指针，PE32+ 使用64位指针。GUEST 地址和 CPU 寄存器为数值数据，gaddr_t / uint64_t 保留必要宽度，不因此扩大普通 C 指针。两种构建的进程内对象相互独立；32 位后端不访问64位进程地址，也不需要跨位数对象视图。

资源、Uc 或模块 TLS 的归属决定维护与生命周期，不要求为了访问对象切换 HOST/GUEST。普通接口按实际调用 ABI 传参，持久对象按承载 ABI 排列；同一构建内的消费者按对象的真实字段宽度和偏移读取同一存储。外部系统布局按[真实调用边界](modules/L2-runtime/context.md#统一内部接口与外部调用边界)解释，不创建对象副本或业务调用包。

| 实际动作 | 执行边界 |
|---|---|
| 运行 Unicorn、JIT 或 Python 用户 hook | HOST；实际执行与真实 Windows 回调经既有环境交接 |
| 样本 Windows API、handler 及其系统异常分派 | GUEST；保留本次真实调用帧和 Windows 环境 |
| HOST 自身的系统调用及本端模式变化 | HOST；按实际入口 ABI 和本端调用帧继续，模式变化不改归属 |
| 唯一 Uc 定位、已建立 CPU 的数据读写、型号查询 | 当前 HOST/GUEST；使用统一内部接口和指针，不因访问 Uc 切位数，不执行 Uc、不调用 hook，样本维持目标线程同步与寿命 |
| region、reservation 归属、缓存事件发布 | 当前 HOST/GUEST；唯一数据与叶锁不复制，UC 缓存操作仍由所属 HOST 执行边界完成 |
| 私有资源取得释放、格式化、日志、归档 IO | 实际调用帧；使用所属 ABI 与唯一资源，不因资源在 HOST 初始化而跨端 |

后端内部取址错误沿来源、位数、上下文和有效期根除，不通过可读性预检、guard 处理、false、默认值、不可读文本或 required-copy 包装隐藏。guest 实际指令故障、真实 Windows API 错误及资源/IO 失败继续由各自明确的语义边界消费，不能用来重新分类后端 bug。

## 两种执行 ABI 的实现归属

| 内容 | ABI 与状态规则 |
|---|---|
| 构建及样本 | x86 与 AMD64 独立构建，Python、后端和样本位数一致 |
| 编译条件 | 仅用 `_WIN64` 选择本构建的系统布局与汇编；不生成另一位数对象 |
| 业务源码 | 每模块一份，分别生成本构建的 handler、签名与系统门入口 |
| 内部对象 | 普通 C 原生布局；同进程 HOST/GUEST 使用唯一存储和普通指针 |
| GUEST 地址与 CPU | 数值按实际需要保存，不将数值宽度等同于 C 指针宽度 |
| Windows 参数及现场 | CONTEXT、TEB、回调、栈与系统输出均按本构建 ABI 解释 |
| 系统操作 | 使用本构建的普通 Windows API，x86 的系统 WoW64 转换由 Windows/Wine 完成 |
| HOST/GUEST 切换 | context_transfer 保存来源环境并恢复同位数目标的现场和独立栈；完成后沿真实调用帧继续 |
| 原生代码 | 随本位数后端正常编译链接，不嵌入另一位数代码或转换 COFF 容器 |
| handler 链接 | 使用普通内部函数符号，实际参数遵循准确函数原型 |

## 状态与所有权

| 状态 | 权威所有者与契约 |
|---|---|
| HOST 后端线程 TLS 元数据 | `runtime_host_tls_t` 是 HOST 模块静态 TLS 中的单一元数据对象，采用承载 ABI 布局；GUEST 定位借用，不另建 GUEST 模板块（[完整布局](modules/L2-runtime/thread.md#后端线程-tls-统一布局)） |
| 全局线程记录 | `runtime_thread_record_t` 服务身份定位、唯一 Uc 关联及缓存登记；包含身份句柄、唯一 Uc 槽和缓存节点；配对建立发布，解除配对摘链并释放自有存储，Uc 关闭保留（[线程身份索引](modules/L2-runtime/thread.md#线程身份索引)） |
| 系统静态 TLS | Windows 唯一维护真实根、模块块及后续更新；context 不保存、安装或回收系统 TLS（[系统边界](modules/L2-runtime/context.md#系统-tls-的寻址边界)） |
| 内层退出输入（目标、门、故障） | `uc_struct` 的 `win_exit`，runtime_execute 消费；全部 `uc_struct` 后端成员见 execute 与 loader init 两处（[实例状态](modules/L2-runtime/execute.md#实例状态)） |
| 公开执行调用、CPU、翻译缓存、用户 hooks | Unicorn 实例，见 [runtime](modules/L2-runtime/execute.md#执行入口与宿主续行) |
| 样本映像、原文件完整路径与 TLS 载体 | [loader 状态](modules/L3-loader/image.md#状态) |
| 脚本真实 reservation 的基址、范围与 Uc 归属 | memory 唯一记录，owner 直接借用 `uc_engine *`，不经过统一 runtime 实例对象；提交和保护归 Windows，见 [脚本分配归属](modules/L2-runtime/memory/memory.md#脚本分配归属) |
| 执行帧、线程资源、静态 TLS 寻址视图与终止回收 | [runtime 线程状态](modules/L2-runtime/thread.md#线程状态与交接接口)与[登记回收](modules/L2-runtime/thread.md#线程登记与回收) |
| 主 EXE 的静态 TLS 寻址别名 | HOST 后端 TLS 的 `runtime_tls_view` 持有每线程一次建立的固定样本表，仅槽 0 和样本实际索引借用同一个系统样本块；跨公开 Uc 关闭保留，见 [静态 TLS 寻址视图](modules/L2-runtime/thread.md#静态-tls-寻址视图) |
| HOST 续行、GUEST 安装现场、NX 输入与样本 TEB 视图 | [runtime 现场存储](modules/L2-runtime/context.md#现场存储)、[线程环境字段](modules/L2-runtime/context.md#线程环境字段)及 [NX 交接](modules/L2-runtime/context.md#nx-交接) |
| DLL 启动参数 CONTEXT | 本次 GUEST 调用帧持有；DLL 返回后消费启动字段即失效，见 [loader init](modules/L3-loader/init.md#dll-启动-context) |
| 线程 Suspend/Resume 与 Get/Set | [thread](modules/L2-runtime/handler/thread.md#控制流操作时序)；Get/Set 读写唯一 Uc 的 GUEST 逻辑 CPU；Suspend 成功后将 HOST CONTEXT 保存到配对环境的唯一 HOST 槽，再安装 GUEST；Resume 从同一槽恢复 HOST 后调用原入口，覆盖硬件调试组，保留 Uc 修改；非 CPU 环境复用既有字段 |
| Windows/Wine 平台事实 g_platform_wine | [common 平台事实](modules/L1-common/core.md#平台事实声明)；init 第 3 步唯一写入，exception、call、thread 与 crypto 只读借用 |
| CONTEXT/XSTATE 布局与 CPU 转换 | [context](modules/L2-runtime/context.md#context-访问)；布局状态和存储接口由 context 唯一持有并初始化，调用方持有本次存储 |
| 私有分配器与内部辅助调用 | [common](modules/L1-common/core.md#私有资源接口) |
| 受管范围与 guest 当前/分配执行权限 | [region](modules/L2-runtime/memory/region.md#region-状态与发布) |
| 翻译块、页内 TB 成员及失效链 | Unicorn 的 TB / TCG arena 与 PageDesc；变更驱动失效见[代码一致性](modules/L2-runtime/memory/cache.md#代码一致性) |
| 跨线程 Uc 缓存变更事件与消费游标 | 同一全局线程记录持有缓存登记节点；事件由实际变更发布，所属 HOST 边界消费，cache 叶锁保护节点及事件元数据，不保存可切换执行线程，见[代码一致性](modules/L2-runtime/memory/cache.md#跨实例变更与所有权) |
| 模块范围、导出表与函数项、静态 handler 表与 COM 方法位置 | [api](modules/L2-runtime/api.md#注册与填表) / [方法绑定与地址查询](modules/L2-runtime/api.md#方法绑定与地址查询) |
| WMI 计划、枚举对象、本地对象与已完成调用结果 | [WMI 状态与接口](modules/L2-runtime/handler/wbem/wbem.md#wmi-对象的状态与所有权) |
| UI 模态调用帧、原回调和确认请求 | [ui 的调用与状态](modules/L2-runtime/handler/ui.md#dialogbox-调用与状态)；当前真实 C 帧拥有，线程私有定位，Windows 管理窗口 |
| 待返回日志 calls / pending | HOST 后端 TLS 的唯一 `call_state_t` 持有普通调用和 syscall 共用的 `call_pending_t` 栈，仅 HOST 读写，由 `call_return` 按返回 PC 仅消费日志，不参与执行或完成判定；停止及未处理异常通知保留，Uc 关闭时回收，见 [call](modules/L2-runtime/api.md#待返回状态与接口) |
| 后端初始化编排 | loader 的[唯一 InitOnce 回调及存储](modules/L3-loader/init.md#进程期初始化入口)，实际顺序归[后端生命周期](modules/L3-loader/init.md#后端生命周期) |
| 系统调用服务号索引 | api 所有，复用 `api_export_t` 与两类静态登记；实际 ntdll 登记时按名称匹配 syscall 定义并解析编号，按 ABI 和服务号建立另一查找空间，实际移除时撤销并释放。普通项保留真实地址；两类入口共用 handler 主体和签名；索引仅供监控，未命中不阻止执行，签名不驱动调用，见[索引与登记](modules/L2-runtime/api.md#系统调用索引与登记) |
| 系统地址空间元数据、时间视图与硬件画像 | [system](modules/L2-runtime/handler/system.md#系统信息与处理器查询) / [time](modules/L2-runtime/time.md#时间视图公共声明) / [hardware](modules/L2-runtime/handler/hardware/hardware.md#必需硬件画像) |
| 日志目录与诊断文件 | [trace](modules/L1-common/trace.md#职责与输出) |
| 每线程参数日志文件句柄 | [runtime 取得和回收](modules/L2-runtime/thread.md#线程登记与回收)，trace 借用写入 |

## 对象状态

后端只保存 Windows 无法直接回答、但策略又必须跨调用识别的事实。内存保护、文件和 section 的来源，以及对象的实际内容，都由 Windows 持有；模块装卸通知提供的范围仅在 api 中作为已确认的符号查询索引，不承担 Windows 模块生命周期管理。

| 状态 | 键 | 所有者 | 建立 | 释放 |
|---|---|---|---|---|
| 唯一 Uc 引用 | 全局线程记录的 `runtime_thread_uc` | runtime；本线程经 HOST 后端 TLS 的 `record` 定位 | 本线程 Uc 建立时 | Uc 关闭清槽，记录至解除配对才释放；执行返回保留 |
| 线程私有资源 | HOST 后端 TLS | 所属模块 | [首次登记](modules/L2-runtime/thread.md#线程登记与回收) | 本线程 DLL_THREAD_DETACH 通知中回收 |
| 受管地址范围 | 地址 | region | [登记来源](modules/L2-runtime/memory/region.md#归属与登记) | release 或解除映射 |
| WMI 枚举器 | 自有 IEnumWbemClassObject 身份 | wbem | [查询与枚举](modules/L2-runtime/handler/wbem/wbem.md#wmi-的固定序列与回调) | 最后 Release |
| WMI 结果对象 | 自有 IWbemClassObject 身份 | wbem | [对象交付](modules/L2-runtime/handler/wbem/wbem_view.md#画像实例对象) | 最后 Release |
| WMI 已完成调用结果 | 自有 IWbemCallResult 身份 | wbem | [GetObject](modules/L2-runtime/handler/wbem/wbem.md#固定对象路径) | 最后 Release |

线程句柄的副本仍指向同一条记录，关闭句柄也不会结束该记录的生命周期。WMI 对象按自身的 COM 身份管理引用。其余真实对象的创建、复制、关闭和终止由 Windows 负责，后端不维护通用的对象关系表。

## 平台范围

平台范围为 Windows 10、Windows 11 的 x64 与 WoW64 x86，以及固定 Wine 12.0-rc2 的 x64 与新 WoW64 x86；Wine 固定源码及部署方式见[运行指南](guide.md#wine-构建与运行)。不扩展系统版本兼容范围或维护额外的版本探测与兼容分支。后端与承载进程的 PE 位数相同；在 Wine 中也使用同位数的 Windows Python。分析 x86 EXE/DLL 样本时，使用 PE32 格式的后端 DLL、32 位 Windows Python 和 `UC_MODE_32`。Wine 是一等平台，四种平台分别评价；x86 接管只面向 WoW64。

平台分别支持独立的 x86 与 AMD64 执行，不支持天堂之门、混合位数 CPU 或跨位数原生续行。`UC_MODE_32` 与32位后端配套，`UC_MODE_64` 与64位后端配套；寄存器、context、停止及继续均使用同一个本位数 Uc。API、系统调用、NX 与异常处理在各自构建内完整保留，见 [API](modules/L2-runtime/api.md#注册与填表)、[context](modules/L2-runtime/context.md#线程上下文切换) 与 [调用与 syscall ABI](modules/L2-runtime/api.md#系统调用门与服务号索引)。

宿主执行策略和系统现场要求见 [exception 平台约束](modules/L2-runtime/exception.md#平台约束)。后端不提供跨运行恢复。Unicorn 保存的 context 也不是 Windows 栈、对象或进程状态的快照。内核驱动和 guest fiber 不在当前后端范围内。

## 源码目录

目标源码和文档采用相同的三个功能整体。common、runtime、loader 保持三个完整功能整体。runtime.h 维护执行主线与 Unicorn 集成边界；context、memory、api、hardware、wbem 使用所属目录的模块头交付必要声明，跨文件共享声明可由同一模块头统一交付，不要求按对外或内部接口分拆。runtime_int.h 只集中真实线程记录、唯一后端 TLS 组合布局和跨模块执行协作；单文件状态、类型与算法留在所属 .c。目录和声明迁移不改变 ABI、对象布局、执行时序或资源期限。

```text
src/backend/
├── common/                       系统资源、PE读取与日志
│   ├── common.h
│   └── core.c / pe.c / trace.c
├── runtime/
│   ├── runtime.h / runtime_int.h
│   ├── execute.c                  原UC执行、退出和停止继续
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

handler 合入 runtime 的依赖层级，仍保留 handler 子目录和内部功能组织。runtime/time.c 维护共用时间基准，handler/time.c 完成实际时间 API；runtime/thread.c 维护线程环境和身份，handler/thread.c 完成线程 API，两者按实际职责直接协作，不合并成平铺文件或复制状态。每个实际API仍是完整动态干预单元，普通真实调用、callback和异常展开交Windows处理。

文档以 docs/modules/L1-common、L2-runtime、L3-loader 为层级容器。单篇主题直接放在层目录，完整声明、数据交付和结果消费在同篇文档内连续维护；context 集中在 context.md，API 的索引、调用、系统调用及日志集中在 api.md，不保留 API 文档子目录。多篇完整主题放在同名子目录：主文档承担模块概述、子文档索引并维护同名源文件，其余子文档各自维护完整声明与流程（memory 拆为 memory/memory.md 及 region、uc_memory、access、atomic、cache；handler 下的 hardware 与 wbem 按各自完整主题拆分，WMI 的固定类、属性、实例路径与取值集中在 wbem_profile.md）。源码仍按实际实现职责保留 context、api、memory 目录，其中 api/api.c 与 api/call.c 的归属不变；文档合并不改变源码依赖层级。各层同名页提供完整模块的协作链和索引；附属脚本随使用它们的功能说明。Python 接口、操作指南、Windows 依据与已知问题通过[统一入口](README.md#内部设计)定位。

## 协作与规范

全项目通用规则、审计流程、编码规范与验证要求见 [AGENTS.md](../AGENTS.md)。
