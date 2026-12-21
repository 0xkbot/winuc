# WoW64 跨模式执行：结构、接口与协作草案

本文用于人工审阅本次 WoW64 扩展，尚未成为已实施契约。本次只修改设计文档；通过审阅后，再将具体变更纳入所属模块契约并实施代码。

本方案只有 HOST 和 GUEST 两套线程上下文。后端对真实线程现场的保存和恢复只属于两者之间的上下文切换，由 TLS 中唯一的 64 位 `context_thread_env` 管理。同一端内部的普通函数、helper、handler 及 x86↔x64 调用均按实际 ABI 交接，不另建线程上下文。同一 Uc 持有 GUEST 逻辑 CPU；AMD64 在执行中实时进入，不另建 AMD64 初态。涉及 x64 的原生恢复进入 AMD64 `NtContinue`，由目标系统现场中的 CS 决定恢复后执行 x86 还是 AMD64。AMD64 handler 的系统依赖直接连接原生 ntdll，跨 ABI 共享对象保持 PE32 布局及固定的分配释放配对。

现有架构和模块文档用于定位已有功能、调用链、资源所有者及失败边界。其中“PE32 只执行 x86”“同一 Uc 模式固定”等范围由本次目标扩展。本文定义扩展所需的系统格式、调用边界和协作变化；完整结构及生命周期仍归 context、thread、exception，不建立另一套 HOST/GUEST 模型。

## 1. 目标和执行模型

PE32 Python、Unicorn 和普通后端代码继续以 x86 HOST 执行。同一 Uc 的 GUEST 从 x86 创建，沿当前 CS 描述符及架构状态执行 x86 或 AMD64 指令；停止、继续和公开 context 保存恢复始终消费同一个逻辑 CPU。独立编译的 AMD64 OBJ 承载必要的原生代码，原生 x64 后端继续复用共用实现。

| 要素 | 决定的事情 | 权威来源 |
|---|---|---|
| HOST/GUEST 归属 | 当前推进谁的续行、独立栈和线程环境 | 既有 context 交接流程 |
| 真实 CPU 模式 | 当前机器码的译码、寄存器及实际寻址能力 | 真实 CS 描述符和架构状态 |
| GUEST 逻辑模式 | Unicorn 如何解释样本当前指令 | 同一 Uc 的 CS 描述符和架构状态 |
| 调用 ABI | 实参、返回值、寄存器和调用帧的交付方式 | 实际调用方、目标入口及其原型 |
| 对象布局 | 指针宽度、字段偏移和对齐 | 对象实际承载 ABI |

HOST 仿真 AMD64 指令时，硬件仍执行 x86 Unicorn；GUEST 的逻辑模式不是 HOST 调用方的 ABI。HOST 调用 AMD64 helper 仍属于 HOST，GUEST 自身远转移仍属于 GUEST。两者都不因改变代码模式而产生 HOST/GUEST 交接。

HOST/GUEST 是线程上下文的唯一划分，x86/AMD64 是各端内部实际执行和 ABI 的区别。普通调用按 ABI 自然使用寄存器及真实调用帧；后端不因这种调用额外保存、安装或恢复线程上下文。Unicorn 的指令执行、公开寄存器及 context 接口继续操作同一逻辑 CPU，不建立另一份后端寄存器副本。

x86 和 AMD64 延续当前端的 CPU 现场。远转移按处理器指令语义改变 CS、PC 等状态，不自动打包寄存器、转换函数参数或保存另一模式的环境。完整 GPR、XMM/YMM 高寄存器及 x87 状态保留在同一 Uc 中，不增加第二套逻辑 CPU。

WoW64 下保留全部 x86 监控；AMD64 只接入现有 NT 函数的 handler、签名和日志，覆盖普通 NT 函数入口及直接 syscall。不将其他 64 位 DLL 的加载、装卸通知或导出监控纳入本方案，也不据此承诺其装载和执行行为。原生 x64 后端继续保留原有完整能力，不受这一 WoW64 范围限制。没有 handler、没有签名或索引未命中均不阻止原调用沿既有执行路径继续，签名只服务观察和格式化。

## 2. 模式变化、函数调用与上下文切换

### 2.1 三类动作及其完成边界

| 动作 | 实际输入与消费者 | 完成边界 |
|---|---|---|
| CPU 模式变化 | 远转移或系统现场恢复消费目标 CS、PC 及相应架构状态 | CPU 到达目标指令；所属 HOST/GUEST 由原执行链决定 |
| 函数 ABI 适配 | 实际调用方与函数原型消费参数、栈、非易失寄存器及返回值 | 普通返回到本次调用帧；不返回的系统函数沿其原语义继续 |
| HOST/GUEST 上下文切换 | context 消费来源保存值及目标现场、独立栈和必要线程环境 | 到达目标端续行；之后的调用、返回和展开由实际 ABI 与系统承担 |

HOST 中的 x86 Unicorn 仿真 AMD64 指令时，实际 CPU 没有进入 AMD64 GUEST。HOST 为高地址访问调用 AMD64 helper，按本端实际函数 ABI 交接；GUEST 自身执行远转移也只推进同一逻辑 CPU。只有 HOST↔GUEST 才切换线程上下文，x86↔x64 不构成第三种线程上下文切换。

```mermaid
flowchart LR
    H32["HOST：x86 Python / Unicorn"] -->|具体函数的 ABI 适配| H64["HOST：AMD64 helper"]
    H64 -->|本次函数返回| H32
    H32 -.->|仿真指令，更新同一逻辑 CPU| U["同一 Uc：GUEST x86 / AMD64"]
    H32 -->|context：保存 HOST，安装 GUEST| G["GUEST：真实 Windows 调用链"]
    G -->|NX 等既有交回边界：保存 GUEST，恢复 HOST| H32
    G -->|样本远转移或实际函数调用| G
```

### 2.2 实际函数调用边界

只有实际调用双方 ABI 不一致时才适配；一致时直接调用。判断跟随真实调用点，不能只看函数名称、HOST/GUEST 归属、目标位数、对象所有者或地址是否超过 4 GB。

| 实际场景 | 处理方式 |
|---|---|
| x86 HOST 调用 x86 后端函数或 x86 API | 直接使用原 x86 ABI |
| x86 HOST 调用 AMD64 helper | 在该调用边界适配参数、调用帧及返回值 |
| AMD64 helper 调用 AMD64 系统 API 或其他 AMD64 helper | 直接使用 AMD64 ABI，不绕回 PE32 入口 |
| AMD64 GUEST 调用 NT handler，handler 调用同 ABI 的原 NT 函数 | 保持原生调用链 |
| 系统 AMD64 异常分派调用 AMD64 VEH | 按系统交付的原型直接进入 |
| 原生 syscall 执行 | 消费原系统调用 ABI；只有转入不同 ABI 的 handler 时才适配对应差异 |
| GUEST 自身 x86/AMD64 远转移 | 执行样本原指令及其已有约定，不自动转换参数 |
| HOST/GUEST 交接 | context 恢复目标现场与环境；涉及 x64 时使用原生恢复路径，具体函数调用仍按该处实际 ABI 连接 |

固定汇编入口服务具体原型，只处理这次调用实际不同的参数位置、栈对齐、shadow space、寄存器使用及返回值。普通 ABI 要求的寄存器保留属于真实调用帧，不扩大为线程上下文保存；不增加通用函数调用包、备用栈或自动回切协议。

本端 helper 使用本次真实调用帧完成参数交付和返回。不能因进入 AMD64 就借用系统 WoW64 服务工作栈或 R14 中的私有栈约定，也不能先恢复另一个 HOST64 续行再把结果交给 HOST32。实际调用点的栈地址和原型必须适合被调用 ABI；同源编译的 AMD64 函数直接连接其 AMD64 依赖，不能把 PE32 符号地址当成同 ABI 函数调用。

x86 HOST 的本端 helper 从原低地址 HOST 栈进入 AMD64；这不能反向证明 AMD64 GUEST 可以调用 PE32 依赖。GUEST 的 RSP 可以高于 4 GB，x86 调用者无法在该地址形成实际栈帧。本方案不为这种调用另配 ABI 栈或切回 HOST；该路径的必要依赖必须在其实际可执行 ABI 内闭合，不能仅留下“增加固定适配”的说明。

参数声明区分对象地址和地址数值：PE32 对象指针按真实 32 位地址传入 AMD64；`gaddr_t` 地址值保留完整 64 位。句柄按具体 Windows 接口解释，伪句柄保留其约定值；不能把所有 32 位参数统一按无符号地址扩展。返回值也按真实原型交付，例如 NTSTATUS 保留系统状态，不能通过通用窄化规则处理。

需要判断 GUEST 当前模式时，查询同一 Uc，不保存持久模式副本：

```c
/* HOST 普通帧，只查询同一逻辑 CPU；不运行 Uc 或 hook，
 * 不改变 HOST/GUEST 归属。 */
bool uc_win_x86_is_amd64(uc_engine *uc);
```

ABI 适配只交付具体原型的参数、调用帧和返回值，不隐式调用 context、导出 Uc 或捕获现场。实际调用目标可以是 context 的现场转换或系统现场接口；这时转换、保存、安装是该显式操作本身的职责，适配入口不附带另一轮保存和恢复。`NtContinue`、Get/SetContext 的 CONTEXT 由实际调用方准备。HOST/GUEST 实际交接的位置和完整时序见 [context](modules/L2-runtime/context.md#线程上下文切换)。

### 2.3 一次执行的实际主线

```mermaid
sequenceDiagram
    participant H as x86 HOST 原执行帧
    participant U as 同一 Uc
    participant C as context / TLS 64 位 context_thread_env
    participant G as GUEST 原 Windows 调用链
    H->>U: vm_start，按逻辑 CS 仿真
    U-->>H: 原生目标 / syscall / 未消费故障退出
    H->>H: 按实际模式选择监控，保存日志实参
    Note over H,U: 有 handler 只选择其入口；无 handler 保留原 PC 或服务号
    H->>C: 同一 Uc 直接导出至 GUEST 槽，捕获 HOST 续行至 HOST 槽
    C->>C: 保存 HOST 环境，安装 GUEST 环境
    C->>G: 原生 NtContinue；涉及 x64 时使用 AMD64 入口
    G->>G: 真实调用、callback、返回、异常搜索及展开
    G->>C: 受管入口 NX；系统现场按有效组保存至 GUEST 槽
    C->>C: landing 保存 GUEST 环境，安装 HOST 环境
    C->>H: 恢复唯一 HOST 槽，到原捕获点续行
    C->>U: GUEST 槽的本次来源有效组直接合入同一 Uc
    H->>H: call_return 观察实际返回
    H->>U: 继续同一逻辑 CPU
```

这条主线的三处边界不能互相替代：函数返回只推进 GUEST 真实调用链；NX 交回产生实际输入；HOST 恢复后才由原执行循环更新 Uc、观察返回及处理已有 UC hook。停止和继续沿该循环的原边界处理，不丢弃尚未返回的 Windows 帧或日志。WoW64 的 AMD64 扩展不增加未处理异常过滤器注册及对应通知路径；既有 x86 和原生 x64 后端保持原契约。

本端高地址 helper 不经过这条交接：x86 HOST 按具体原型进入 AMD64 实现，在原 HOST 栈形成实际调用帧，返回本次 x86 调用者。它不改 Uc 的 CS，不写 NX 输入，不捕获 HOST 续行，也不安装 GUEST 环境。真正的仿真故障投递以及需要 GUEST 环境的访问由 context 恢复 GUEST 后执行原固定调用点，不能用普通 HOST memcpy 替代。

原 `runtime_execute` 在仿真退出后按下表取得调用事实；表项是本次实际入口的 ABI 位置，不是另一套执行参数存储：

| 入口 | 索引与寄存器 | 栈参数锚点 | 日志返回边界 |
|---|---|---|---|
| x86 普通函数 | 原 x86 地址索引，按目标签名读取 | 原 ESP+4 | 原 ESP 处的 4 字节返回地址 |
| AMD64 普通 NT 函数 | AMD64 NT 地址索引，RCX/RDX/R8/R9 等按签名读取 | 原 RSP+0x28 | 原 RSP 处的 8 字节返回地址 |
| x86 syscall | 原 x86 服务号索引，原门及签名位置 | 保留现有 SYSENTER 的 EDX+8、INT 2E 的 EDX 规则 | 原 syscall 退出事实中的下一 PC |
| AMD64 syscall | AMD64 服务号索引，R10/RDX/R8/R9 | 原 RSP+0x28 | 原 syscall 退出事实中的下一 PC |

返回地址和参数读取经过实际地址宽度的 memory 路径，不使用 HOST `uintptr_t` 或 `sizeof(void *)` 决定 GUEST 字段宽度。索引未命中时不为无消费者的日志预读栈；原调用仍照常执行。

## 3. 数据归属、TLS 与共享对象

### 3.1 既有状态与共享元数据

ABI 适配只消费本次函数调用的实参、调用帧和返回值，不取得或保存 GUEST CPU，不新增线程上下文。静态 TLS 块及其生命周期仍由原 thread/context 所有者管理；PE32 TLS 保留唯一 `context` 引用，指向按 AMD64 布局定义的 `context_thread_env`。其他后端元数据保持各自原 PE32 布局，不能将整个 TLS 块改按 AMD64 布局解释。

HOST/GUEST 切换统一使用该环境对象持有的 HOST 槽、GUEST 槽及两端环境字段，系统大小、对齐和扩展布局由原生 SDK 入口确定。HOST 槽保存实际 HOST 续行；GUEST 槽在 HOST 切出时接收同一 Uc 的安装现场，在 NX 交回时接收实际系统来源，恢复 HOST 后直接合入 Uc。两种用途处于同一次交接的不同边界，不并行保留安装副本和 NX CPU 副本，不再使用通用 CPU 中间结构。

| 数据 | 所有者及使用方式 |
|---|---|
| GUEST 寄存器、段状态和当前逻辑模式 | 同一 Uc 持有；公开接口、监控及实际现场转换按需读取 |
| HOST/GUEST 线程上下文与系统槽 | TLS 的 64 位 `context_thread_env` 唯一持有；context 保存、安装和恢复 |
| 本次 GUEST 安装输入 | 同一 Uc 直接导出到环境对象的 GUEST 系统槽，切换安装消费 |
| NX 交回输入 | 系统实际来源写入同一 GUEST 槽，来源有效组事实随槽保存，HOST 恢复后直接合入 Uc |
| 后端 TLS、线程记录、唯一 Uc 引用 | PE32 thread 唯一定义；TLS 以原生 PE32 指针引用唯一的 64 位环境对象，保持原线程资源责任 |
| x86 模块索引、AMD64 NT 索引及签名 | PE32 HOST 的 API 所有者维护；AMD64 只登记 NT 入口及服务号 |
| call 记录 | 原 HOST call 唯一栈；只保存日志需要的名称、实参值和返回边界 |
| region 表及读者计数 | 原 PE32 region 所有者维护，AMD64 读侧借用同一份 |
| 系统 TEB、TLS/FLS 根、WoW64 CPU area 和转换帧 | Windows/Wine 继续管理 |

x64 OBJ 需要访问 PE32 元数据时，使用对象实际字段宽度及偏移。PE32 TLS 模块索引、外层记录指针和 TLS 表项继续按 PE32 布局读取，不能重编译整份结构后按 x64 指针布局解引用。低地址 PE32 对象在 AMD64 中可被寻址，不意味着其指针字段变成 8 字节。

固定入口优先传入本次具体操作所需的实参；确需取得线程身份时，通过既有 TLS 定位。Uc、线程记录、call、region 和策略状态都不因代码由 AMD64 编译而复制。R12–R15 属于 GUEST 可使用的寄存器，不能作为跨 GUEST 执行后仍成立的后端定位。

### 3.2 唯一 HOST 槽与实际续行

本方案的 PE32 WoW64 构建中，TLS 唯一引用的 `context_thread_env` 按 AMD64 布局定义，内部 HOST 和 GUEST 槽固定使用 AMD64 SDK 布局，即使目标 CS 是 x86。布局在原 context 初始化时确定，不随 GUEST 当前模式重建存储或切换格式；x86 系统交回输入仍按其实际来源格式解释。PE32 代码借用低地址的不透明对象和系统存储，AMD64 实现按真实 SDK 字段操作。普通交接与 Suspend/Resume 共用唯一 HOST 槽，不另建 HOST32/HOST64 槽、bridge 或中间 HOST 续行。

普通捕获服务真实 HOST 调用帧：保存返回 PC/SP、ABI 非易失现场、浮点控制及恢复后实际系统转换继续消费的原生寄存器。固定 Wine 的 x86 服务入口实际消费 R13、R14；它们在 AMD64 GUEST 中可被样本使用，回 HOST 时必须从 HOST 自己的捕获值恢复，不能从 Uc 或 GUEST 的 NX 输入取得。捕获和恢复继续由原 `context_host_capture` 与 `context_transfer` 承担，ABI 适配入口不顺带建立另一份现场。

Suspend 的来源是被中断的真实 HOST 指令，系统采集覆盖该指令续行所需现场及调试组，不以普通调用 ABI 的保存范围缩减。Resume 只消费同一 HOST 槽，不把暂停时安装到真实线程的 GUEST 值反向覆盖 Uc。

```mermaid
flowchart LR
    TLS["PE32 后端 TLS.context<br/>唯一引用"] --> ENV["64 位 context_thread_env"]
    ENV --> HS["HOST 系统槽"]
    ENV --> GS["GUEST 系统槽"]
    HC["HOST 实际调用点 / 已暂停 HOST"] -->|捕获或系统采集| HS
    HS -->|原生恢复入口，目标可为 x86 CS| H["原 HOST 续行"]
    U["同一 Uc：GUEST 逻辑 CPU"] -->|切换时直接导出| GS
    GS -->|同一次 context 切换安装| G["GUEST 原生续行"]
    N["Windows NX 有效现场"] -->|来源借用期内保存| GS
    GS -->|HOST 恢复后按来源有效组直接导入| U
```

### 3.3 TEB 视图与环境消费

TEB32/TEB64 是同一真实线程的系统视图，不分别对应 HOST/GUEST。context 保持每端必要环境值的唯一所有权；ABI 适配不保存或安装这些值。实际字段访问与仿真改道共同使用所属视图的地址、宽度及偏移：

| 实际消费者 | 视图与字段 | 保存、安装和仿真消费 |
|---|---|---|
| x86 普通代码及 x86 SEH | TEB32：4 字节栈地址、4 字节错误值及 ExceptionList | context 在来源有效时保存，恢复该端所需环境时安装；仿真访问按 TEB32 字段改道 |
| AMD64 普通代码、系统调用及展开 | TEB64：8 字节栈地址、4 字节错误值 | context 在来源有效时保存，恢复该端所需环境时安装；仿真访问按 TEB64 字段改道 |
| 后端线程元数据 | PE32 后端模块静态 TLS | AMD64 经实际 TEB 关系定位 TEB32，再读 4 字节系统表项及 PE32 字段，不更换系统 TLS 根 |
| 样本静态 TLS 寻址 | PE32 样本固定表及 TEB32 根字段 | 保留原 4 字节表项；TEB64 系统根不指向该表 |

字段范围沿 context 的栈边界、DeallocationStack、GuaranteedStackBytes、LastError、LastStatus 和 x86 SEH 契约，不复制整个 TEB，也不交接 x64 ExceptionList、系统 TLS/FLS 根或 CPU area。相同字段名不能证明两种视图中的值可以合并；每次交接明确来源字段、目标字段及实际消费者，完整布局归 context。两种视图的环境保存与恢复都属于同一次 `context_transfer`，不因多访问一个视图形成第二次切换。

以下为 WoW64 的完整环境声明，只在 AMD64 context 编译单元定义；`CONTEXT` 使用该编译单元的真实 SDK 类型。段描述符类型继续服务平台事实和同一 Uc 的段缓存，不组织整份寄存器传输值：

```c
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;

/* context 保存的必要字段值，不是 SDK TEB 镜像，也不持有系统栈。 */
typedef struct context_teb32_values {
    uint32_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
    uint32_t exception_list;
} context_teb32_values_t;

typedef struct context_teb64_values {
    gaddr_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
} context_teb64_values_t;

/* WoW64：由 PE32 TLS.context 唯一引用，实际对象按 AMD64 布局定义。
 * HOST/GUEST 各有一份必要环境及一个系统现场槽；不是按模式另建上下文。
 * allocation 持有原生系统要求的完整容量，context 借用其中的 SDK 定位地址。 */
typedef struct context_thread_env {
    context_teb32_values_t host_teb32, guest_teb32;
    context_teb64_values_t host_teb64, guest_teb64;
    void *host_allocation;
    CONTEXT *host_context;
    void *guest_allocation;
    CONTEXT *guest_context;
    DWORD guest_source_flags;
    uint64_t guest_source_xstate;
} context_thread_env_t;
```

PE32 头文件只前置声明环境类型，保持外层后端 TLS 的 PE32 承载布局。以下交付其完整组合声明；`runtime_thread_record_t`、`runtime_tls_view_t` 和 `call_state_t` 分别沿原 thread 与 call 的完整定义使用：

```c
typedef struct context_thread_env context_thread_env_t;

/* PE32 thread 唯一定义；AMD64 定位时读取 PE32 指针字段及其实际偏移。
 * context 是低地址不透明引用，不在 PE32 编译单元重定义其内部布局。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;
    runtime_thread_record_t *record;
    runtime_tls_view_t runtime_tls_view;
    gaddr_t runtime_thread_host_stack_allocation;
    context_thread_env_t *context;
    call_state_t call;
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

环境对象及两个 SDK 槽属于线程 TLS 的自有资源。context 在原线程装载初始化边界准备它们：进程初始化线程在 `context_init` 内取得，后续线程在后端 `DLL_THREAD_ATTACH` 路径取得；公开构造沿本线程已有对象继续。此时只分配存储、初始化系统布局和发布 TLS 引用，不捕获 GUEST 寄存器、不建立 Uc。两槽在该线程首次 NX 前可用，VEH 只在已有槽中保存实际来源，不分配。首次 NX 的身份配对及 Uc 建立仍留在原 VEH 外的接入流程。

存储通过第 5.5 节的共享分配取得，环境和系统槽保持 PE32 可传递的地址；SDK 内部指针仍使用 AMD64 宽度。线程退出时，原 thread 消费者结束后由 context 先归还两槽的 allocation，再释放唯一环境对象并清除 TLS 引用。Uc 关闭不释放这些线程资源。原生 x64 后端仍使用自身完整环境布局，保持相同 HOST/GUEST 职责。

```mermaid
flowchart LR
    INIT["context_init / 后端 DLL_THREAD_ATTACH"] -->|取得并初始化存储| ENV["TLS.context 唯一引用<br/>64 位 context_thread_env"]
    ENV --> HOST["host_allocation / host_context"]
    ENV --> GUEST["guest_allocation / guest_context"]
    NX["系统 NX 来源；借用期内"] -->|保存实际有效组| GUEST
    GUEST -->|恢复 HOST 后直接导入| UC["同一 Uc"]
    EXIT["原线程退出；消费者结束"] -->|context 归还两槽及环境对象| RELEASE["清除 TLS 引用"]
```

两组 TEB 值服务两组不同的真实字段，归并在原环境对象中；不按 x86/AMD64 执行模式各存一套 HOST/GUEST。`context_env_open` 在真实线程接入时保存实际来源端的环境，另一端新栈的边界由实际取得栈的原所有者交付。后续在进入和交接时保存当前端、恢复目标端，不为 AMD64 另造一组初态。系统原生工作栈仍归系统，不能把 TEB32 栈值直接扩宽后当作 TEB64 值，也不能因普通 ABI 调用临时改变 SP 就重写这些保存值。首次接入的来源保存及执行顺序见第 10.4 节。

真实 `environment_save/install` 以及 `runtime_redirect_read/write` 一起迁移以上字段。仿真改道按实际线性地址落在哪个 TEB 字段选择对象，不按当前 CS 选择整套 TEB；因此 AMD64 代码显式访问 TEB32 时仍读写其 4 字节字段。TLS/FLS 根及未纳入环境隔离的字节沿原系统存储消费。

GUEST 槽中的 NX 来源从保存至 HOST 导入 Uc 期间有效；`guest_source_flags` 保留实际来源体系及有效组，`guest_source_xstate` 保留其有效扩展特性。两字段只表达本次输入，消费结束后不作为持久模式或执行状态使用。AMD64 来源按 SDK 有效组复制；x86 来源在其真实 SDK 边界直接转换到 GUEST 槽，槽内 `ContextFlags` 按 AMD64 SDK 表示填写，原 x86 flags 只作为来源事实保存，不能直接写入该字段。导入时仍只更新来源实际表示的寄存器和浮点字段。FXSAVE/x87 的语义转换继续归 context，不经通用 CPU 值结构往返，也不将 CONTEXT32 强转为 AMD64 CONTEXT。

## 4. AMD64 OBJ、SDK 接口和构建

### 4.1 直接复用现有 x64 实现

以现有 x64 后端的 context、异常、访存和 NT handler 实现为基础，沿原模块修改后独立编译 AMD64 OBJ。原函数继续完成原来的工作，不再增加一组 `context_native_*` 转发函数或统一原生调用层；实际跨 ABI 的入口和共享数据访问仍须给出明确接口。

共用部分修改 PE32 承载所需的符号连接、共享对象的真实字段访问，以及调用双方 ABI 不一致的具体调用点；接口边界见第 10 节。AMD64 内部调用和系统调用 AMD64 异常处理器时直接使用原 ABI。确有 x86 调用者的操作才增加固定汇编适配，适配不另存线程上下文。

原 x64 实现直接使用 SDK CONTEXT 和异常类型，保留原返回值及实际失败处理边界。PE32 只传递明确的存储地址或定位必要代码符号，不声明 AMD64 系统字段镜像。复用代码不等于可以直接按 x64 布局读取 PE32 TLS、Uc 或线程记录。

### 4.2 承载、重定位和展开

现有 x64 模块保留原职责及调用关系，按上述实际差异修改后为 WoW64 编译 AMD64 OBJ；原生 x64 仍沿原构建编译。PE32 普通对象及其所有者继续按原构建 ABI 编译。

COFF 承载转换处理实际节、符号、重定位及 `.pdata/.xdata` 引用，仅修改 Machine 字段不能完成连接。函数表 RVA 按实际原生代码基址解释，原生展开信息在代码进入前登记；代码和展开信息的使用期覆盖所有实际消费者。不能把所有原生入口都当作无调用帧的 leaf 函数。

构建按实际产出的 COFF 重定位解释 addend 和目标符号，包括 `REL32_n` 的位移差异、RVA 引用及展开记录引用；原生与 PE32 实现使用各自实际符号，保留原模块及文件私有边界。编译器生成的 `memcpy/memset`、`__chkstk`、`__C_specific_handler` 同样是实际 ABI 依赖，必须连接 AMD64 实现或对应原生系统入口，不能落到 PE32 CRT/IAT。展开表只描述实际 AMD64 调用帧，不将跨 ABI 适配解释成系统自动建立的混合调用协议。

NT 函数及 AMD64 后端必要的系统支持入口从系统已有原生 ntdll 定位，调用实际导出函数，不能连接 PE32 IAT 中同名 x86 地址。必要系统支持接口与样本 DLL 监控分别处理，不建立通用 64 位 DLL 装卸管理、NT 入口表或可传任意目标的调用器。实际入口定位、服务编号解析及函数表登记失败，沿原初始化边界处理。

初始化按消费者取得实际入口：context 使用原生现场、段及线程操作；memory 使用查询、VM 和缓存操作；exception 使用异常投递和 NX 所需入口；common/trace 使用原生资源、输出、计时及终止入口；归档使用原生文件入口。每个入口由实际使用模块持有，不复制 NT 存根，不把它们汇总成可执行任意操作的运行期接口。WoW64 AMD64 不取得或装载 `SetUnhandledExceptionFilter` 所在模块。

### 4.3 Windows 代码可借鉴的边界

依据 Microsoft `wow64cpu.dll 10.0.22621.2506` 的既有观察，平台和版本见 [Windows 机制总览](windows.md#平台与版本依据)。下列 RVA 只定位该版本，不作为可调用公共 ABI：

| 系统代码 | 可借鉴的责任边界 |
|---|---|
| `+0x7000 → +0x7009` | 远转移进入 AMD64，本身不要求应用准备完整 CPU 保存包 |
| `+0x1650` 原生执行帧与 `+0x1779` 服务准备 | 真实调用帧维护服务所需状态；系统私有栈交换不能推导成每次模式转移都要另存线程环境 |
| `+0x1687–+0x16BB`、`+0x16BE–+0x1777` | 普通服务返回和 reset 恢复有不同消费者，不复制其私有快慢恢复器 |
| `BTCpuResetToConsistentState +0x1D90` | 原故障现场与改写后的交接现场分开消费，不能将后者当作原 GUEST |

这条 Windows WoW64 异常路径使用自己的线程专有保存区，由系统 TLS 定位。Microsoft 的 [WOW64_CONTEXT 说明](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-wow64_context) 明确记录：Vista 至 Windows 8.1 等所列版本的 TLS 槽 1 持有结构指针，结构内偏移 4 是 WOW64_CONTEXT，并注明后续版本可能变化。它描述系统拥有的 x86 保存区，不是应用可借用的通用原生 CONTEXT 存储。

对本稿核对的 Windows 11 模块，`BTCpuResetToConsistentState` 的实际读写为：

1. 从系统传入的原生 CONTEXT 读取 `SegCs`；该版本只有 `0x23` 来源进入 x86 转换分支，其他来源直接返回。不能把这个版本的选择子值硬编码为项目的模式判据。
2. 经 `gs:[0x30]` 取得原生 TEB，从其 `+0x1488` 读取系统 TLS 槽中的 CPU area 指针，再由 `RtlWow64GetCpuAreaInfo` 取得该保存区的实际字段位置。
3. 调用 `RtlpWow64CtxFromAmd64` 将有效 x86 现场写入保存区，再改写供系统继续分派使用的原生工作现场。后续 filter 和系统展开沿原调用帧进入 x86 分派，完整机制见 [WoW64 异常往返](windows/wow64.md#硬件异常的原生准备与展开)。

上述保存区服务系统的 x86 异常转换，不能据此为本项目 ABI 适配增加线程结构或现场缓存。同版本 `+0x1779` 保存的是本次系统服务的 x86 续行，随后调用原生服务并沿 `+0x167F` 的返回流程消费；这些动作属于真实系统调用和 ABI 责任，不使 x86/AMD64 成为两套 WinUc 线程上下文。我方只有 HOST/GUEST 切换使用自己的 TLS 环境系统槽；系统 CPU area 仍归 Windows，不借用它，也不另建一份通用 CPU 传输结构。

固定修补 Wine 的对应代码也按来源模式区分：`BTCpuResetToConsistentState` 对原生 AMD64 来源直接返回，对 x86 来源转换并更新 CPU area；`Wow64PrepareForException` 另按其真实原生工作栈流程处理分派数据。这里以项目实际源码及补丁为依据，不将 Wine 的实现细节当作 Windows 私有布局证明。

系统工作栈、CPU area、私有寄存器约定及返回帧属于系统流程。WinUc 保持真实调用、callback、异常搜索与展开，不照搬这些私有状态。固定 Wine 从项目补丁及实际构建入口分析，不以其他版本的上游实现替代依据。

### 4.4 历史实现的使用范围与 Wine 恢复适配

Git 提交 `0c643ff` 中的 `src/backend_del/` 保留了旧跨模式实现。它混合了模式变化、函数 ABI 和线程上下文交接，不能按旧调用层次迁移。只按当前消费者借鉴局部机制：

| 历史位置 | 可借鉴的具体动作 | 当前归属 |
|---|---|---|
| `context_wow64.c` 的 TEB/TLS 访问 | 从原生 TEB 定位 TEB32，读取 PE32 TLS 表项和字段 | thread/context 的实际寻址 |
| `context_native_x64.asm` | SDK 现场读写、实际调用帧 PC/SP 修正、原生展开声明 | 原 context 捕获及实际 ABI 调用点 |
| `common_access.c` 与 AMD64 编译选项 | 在实际 AMD64 复制帧中使用局部 SEH，按原接口返回结果 | 公开 UC 内存访问边界 |
| `pack-native-object.ps1` 与构建规则 | 节、符号、重定位转换及动态函数表登记 | 当前 AMD64 OBJ 构建 |
| 同源编译的 NT handler 与 region 读侧 | 复用算法，连接同 ABI 入口，访问唯一状态 | 当前 API、handler、memory 所有者 |

旧的 `runtime_execution_t`、HOST64 bridge、通用参数调用包、借用系统转换工作栈、辅助异常 PC 改写和主动展开不属于上述局部机制；它们的旧消费者不能作为当前方案增加状态或协议的理由。旧 `__ptr64` 对象布局也不替代本稿的 PE32 原生布局及实际偏移访问。

固定 Wine 的 `signal_set_full_context` 当前经 `NtSetContextThread` 写入寄存器及续行 PC/SP，但没有把输入 `SegCs/SegSs` 写入实际 syscall 返回帧。涉及 x64 的 `NtContinue` 要恢复 x86 CS 时，平台适配必须把本次有效 CONTROL 组中的 CS/SS 交付该返回帧。历史 `4a3e760` 的 `patches/wine-amd64-continue-segments.patch` 提供了这一步的具体写法，后在 `5c3fbcb` 随跨模式实现移除。实施时按固定源码恢复对应语义并接入 Wine 获取、构建入口；不把适配放进后端的参数预检、备用恢复器或另一套切换流程。已暂停线程的安装另沿其真实采集、安装和恢复路径解释，不能由当前线程的 `NtContinue` 补丁推定已经完成。

## 5. AMD64 NT handler、签名与统一日志

### 5.1 只登记原生 NT 函数

x86 沿用现有完整模块和 API 登记。AMD64 只从系统已有原生 ntdll 取得现有监控范围内的 NT 函数地址及实际服务号，建立对应地址索引和 syscall 索引。普通 NT 调用与直接 syscall 复用同一 NT handler 主体及对应签名；不遍历其他 64 位 DLL，不登记装卸通知或通用模块表。

PE32 HOST 持有 AMD64 NT 元数据。两种 ABI 的普通项和 syscall 项复用原 `api_export_t`、`api_export_define_t`、`api_export_module_t`，各自索引负责区分查询空间。现有 `target/hook` 是 `uintptr_t`，不能表示高地址原生目标；仅将这两类实际代码地址数值改为 `gaddr_t`。名称、签名、定义引用和数组仍使用 PE32 原生指针，不另建 WoW64 同义类型。完整拟议布局为：

```c
/* HOST 所有者定义；普通项保留原导出元数据，syscall 项 ordinal/rva 为 0。
 * target 为本索引的真实地址或完整 EAX；服务号 0 有效。
 * hook 只作目标地址安装，不经 PE32 函数指针执行 AMD64 代码。 */
typedef struct api_export {
    const char *name;
    uint32_t ordinal;
    uint32_t rva;
    gaddr_t target;
    gaddr_t hook;
    const api_signature_t *signature;
} api_export_t;

/* 普通 NT 定义和 syscall 定义分别登记，指向各自查询项。
 * 原函数地址始终从普通定义的 function->target 取得。 */
typedef struct api_export_define {
    const char *name;
    gaddr_t hook;
    const api_signature_t *signature;
    api_export_t *function;
} api_export_define_t;

typedef struct api_export_module {
    const wchar_t *name;
    api_export_define_t *exports;
    uint64_t count;
} api_export_module_t;
```

原 x86 登记与查询也使用以上布局，地址数值扩宽不改变其 ABI、监控范围或对象指针宽度。AMD64 NT 的登记表同样由 PE32 编译持有，AMD64 handler 的原函数引用按该布局访问；不再把 AMD64 编译出的定义数组当成 PE32 定义数组。NT 导出别名和同一 API 的 handler 共用规则沿原 [API](modules/L2-runtime/api.md) 及 [handler](modules/L2-runtime/handler/handler.md#定位) 处理。

HOST 初始化及查询接口使用 PE32 ABI：

```c
/* HOST 初始化，非 VEH、无项目锁；仅初始化已有原生 ntdll 的 NT 监控项。
 * 复用现有 x64 NT 登记逻辑，实际入口读取失败沿原初始化边界处理。
 * 索引和定义随后端存活，不登记其他 AMD64 DLL 的装卸。 */
static void wow64_api_init(void);

/* HOST、非 VEH；返回上述 NT 元数据的进程期借用。
 * 未命中只表示不在该 NT 监控索引内，不限制原执行。 */
const api_export_t *wow64_api_match(gaddr_t target);
const api_export_t *wow64_api_match_syscall(uint32_t number);

/* 初始化帧读取实际 AMD64 NT 服务入口编号，不执行或改写目标。
 * 实际解析失败沿原失败边界，不推测相邻服务或版本。 */
static uint32_t wow64_syscall_number(gaddr_t target);
```

初始化和原生服务号解析留在 api.c 文件私有范围，由原 `api_init` 调用；跨模块只交付实际执行循环需要的两项查询。这里只定位系统已有原生 ntdll 并绑定所需 NT 入口；元数据的进程期寿命覆盖原函数定位和监控消费者，不登记其他 AMD64 DLL 的通知链。

### 5.2 目标签名和签名图布局

x86 保留现有完整签名范围；WoW64 的 AMD64 部分只复用 NT 函数的 SDK/Clang 目标原型、对象布局及 ABI 位置。两种签名图均作为 PE32 HOST 的只读元数据编译；AMD64 NT 图描述 8 字节目标指针和对应字段偏移，其内部节点链接仍为 PE32 指针。

现有 `api_signature_t` 及签名图类型沿 [API](modules/L2-runtime/api.md) 定义使用，不新增同义结构。不能将 x64 OBJ 内按 8 字节指针编译的图当作 PE32 图读取。原生 x64 后端继续按自身承载 ABI 编译 AMD64 目标签名。

签名只用于读取和格式化实际值，不组织执行参数，不决定能否执行。没有签名时保留既定名称日志，有 handler 时仍执行既定干预；未覆盖 syscall 不新增日志。AMD64 NT handler 沿用现有 x64 版本编译为 AMD64 代码；不将其他 DLL 的 handler 或签名纳入 WoW64 适配。

### 5.3 直接读取同一 Uc，共用 call 栈

当前 [call 接口](modules/L2-runtime/api.md#调用准备与日志)借用 runtime 已有的 CPU 传输值。本方案将其现场参数改为同一 Uc，按实际签名读取必要寄存器和参数；两种查询结果进入同一个 `call_prepare`，不增加 `wow64_call_prepare`：

```c
/* HOST、非 VEH、无项目锁，输入借用至返回；私有分配和日志可阻塞。
 * function 为已选定 ABI 索引的查询结果；有 hook 时在同一 Uc 设置实际目标 PC。
 * stack/syscall/return_pc 只供日志取值及返回观察，不构造执行参数。
 * 不运行样本、不安装系统现场，不因签名缺席而取消执行。 */
void call_prepare(call_state_t *state, uc_engine *uc,
    const api_export_t *function, gaddr_t stack,
    bool syscall, gaddr_t return_pc);

/* 同样在 HOST 调用；从同一 Uc 读取返回 PC 及签名需要的实际结果。
 * 按保存记录观察两种 ABI 的真实返回，未匹配时保留在途记录。 */
void call_return(call_state_t *state, uc_engine *uc);
```

两处原接口及内部按 ABI 取值的消费者一起迁移，不保留旧 CPU 参数版本或新增转发函数。call.c 的本次取值对象仅借用 Uc，不是现场副本：

```c
/* call.c 文件私有，本次取值有效，不进入 TLS 或待返回记录。 */
typedef struct abi_source {
    uc_engine *uc;
    gaddr_t stack;
    bool syscall;
} abi_source_t;
```

两种模式、普通调用与 syscall 都使用原 call 栈，其完整布局保留为：

```c
typedef struct call_pending {
    char *name;
    const api_signature_t *signature;
    uint8_t *arguments;
    gaddr_t return_pc;
    gaddr_t result_address;
} call_pending_t;

typedef struct call_state {
    call_pending_t *pending;
    uint64_t pending_count;
    uint64_t pending_capacity;
} call_state_t;
```

call 持有名称、原始实参值及指针地址，不在入口解引用指针目标；实际返回时统一格式化参数和结果，void 返回同样记录。签名图借用进程期只读元数据；记录自有存储由 call 在消费或 Uc 关闭时释放。

日志按记录中的目标签名解释返回值，不能仅凭返回点当前模式重解释已有记录。停止、执行返回、callback、展开及未处理异常通知不自动表示调用完成，不清除在途日志。`return_pc` 只服务日志匹配，不控制栈恢复或执行续行。

### 5.4 复用现有 x64 NT handler

直接采用现有 x64 NT handler，修改它实际依赖的入口绑定和 PE32 共享数据访问。普通 NT 函数和 syscall 继续进入同一业务主体，原 NT 函数调用保持原生 ABI；不另写一套业务 handler 或通用参数调用器。

原函数仍从普通定义的函数项取得。AMD64 代码读取 PE32 定义及索引时，按对象实际字段偏移、4 字节指针字段和完整地址字段访问；复用原定位逻辑处理这些差异，不再新增专门读取一个字段的公共函数。

仅梳理这些 NT handler 实际依赖的线程、Uc、region、缓存、日志和策略状态，沿原所有者访问，不复制状态或扩大成全部 x64 handler 的移植工程。WMI、DXGI 及其他 DLL 的 AMD64 handler 不属于 WoW64 本次范围；原 x86 和原生 x64 后端的能力继续保留。

这些依赖需要交付实际调用边界，不能只把 handler 自身编译成 AMD64 后链接同名 PE32 函数：

| 实际路径 | 必须接通的协作 |
|---|---|
| NT 分配、保护、映射与释放 | 原调用返回后，在实际完成范围更新同一 region，并由原完成点发布 cache 失效；第 8 节的无锁读侧不代替这些写者 |
| NT 线程控制 | 按实际原型调用系统，成功后定位同一线程记录和 Uc；Suspend/Resume 消费同一 context HOST 槽及环境 |
| NT 时间、硬件与反调试 | 读取并按既有规则更新同一策略状态，输出对象按 AMD64 目标 SDK 布局解释 |
| NT 写入归档 | 保持原 handler 调用帧中的归档和资源收尾，以完整地址读取源内容，文件操作直接进入原生 NT 入口 |
| 干预日志和后端诊断 | 格式化实现按 AMD64 编译并消费本 ABI 的变参，借用原日志状态，通过原生 NT 入口输出 |

必要依赖沿原模块同源编译为 AMD64；全局状态仍由 PE32 所有者唯一定义，并按实际布局访问。AMD64 handler、归档和诊断在本次真实 GUEST 帧内直接调用同 ABI 的原生系统入口，其栈可以位于高地址。原 HOST 的低地址栈不参与这些调用，不增加 `context_call_host`、owner 调用包或另一个 HOST 执行层。元数据同步继续归原模块叶锁；共享存储及原生输出参数按以下实际消费者交付。

### 5.5 共享存储与原生系统资源

共享对象的布局和所有权不随分配代码的 ABI 改变。原来只由 PE32 服务取得和归还的对象继续使用 `common_alloc/free` 及原私有堆。region 表、缓存事件等需要由两种 ABI 取得或归还的对象，按对象类别将全部取得和释放调用迁移到同一共享资源接口；不在同一类对象中混用私有堆和虚拟内存。这些 PE32 元数据的容量及字段偏移由 PE32 编译单元交付，AMD64 不能用自身的 `sizeof` 重新决定。第 3 节的 64 位环境对象则由 AMD64 定义容量和布局，系统槽的大小由原生 SDK 入口给出；PE32 仅持有其不透明引用。

拟议接口归 common，分别按实际调用方 ABI 编译，PE32 与 AMD64 符号由构建规则区分：

```c
/* common 唯一定义；PE32 common_init 从本进程 GetSystemInfo 的
 * lpMaximumApplicationAddress 保存，初始化后只读，两种 ABI 共同借用。
 * 是共享存储的实际最高结束地址，不是 GUEST 地址上限。 */
extern gaddr_t common_shared_address_limit;

/* HOST/GUEST 普通帧，非 VEH、无项目锁；可阻塞于系统分配。
 * size 是对象按其实际承载布局计算的完整容量，SDK 槽使用系统要求容量。
 * 返回零初始化的自有存储，由取得方持有或按所属模块移交所有权；
 * 两种 ABI 均以 common_shared_free 归还。失败在本入口沿 common 致命边界处理。 */
void *common_shared_alloc(uint64_t size);

/* HOST/GUEST 普通帧，非 VEH、无项目锁；归还上述取得的存储。
 * allocation 是原分配基址；调用方已结束该对象的实际消费者。
 * 接口只接受 common_shared_alloc 取得的对象，实际释放失败沿 common。 */
void common_shared_free(void *allocation);
```

`common_shared_alloc` 使用本 ABI 的 `NtAllocateVirtualMemoryEx`，在本次调用帧用 SDK `MEM_ADDRESS_REQUIREMENTS` 和 `MEM_EXTENDED_PARAMETER` 传入 `common_shared_address_limit`，以 `MEM_RESERVE | MEM_COMMIT` 取得存储。地址约束在系统分配时生效；返回的整个区间可由 PE32 寻址，AMD64 使用相同低地址。新提交页提供零初始化内容。释放使用本 ABI 的 `NtFreeVirtualMemory`，原基址、零大小和 `MEM_RELEASE` 交给系统。两种调用链消费同一系统分配，不建立第二个私有堆、分配来源标签或运行期选路。

地址要求结构描述最高可接受的结束地址，依据见 [MEM_ADDRESS_REQUIREMENTS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-mem_address_requirements) 和 [MEM_EXTENDED_PARAMETER](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-mem_extended_parameter)。固定 Wine 的实际 `dlls/ntdll/unix/virtual.c` 中 `NtAllocateVirtualMemoryEx` 读取该参数并传给 `allocate_virtual_memory`；WoW64 的参数转换归原系统入口。这里采用地址要求参数，不依赖两种 ABI 对 `ZeroBits` 的不同解释。

```mermaid
flowchart LR
    P32["PE32 原所有者"] -->|原有单端对象| HEAP["common_alloc/free<br/>原 PE32 私有堆"]
    P32 -->|需要跨 ABI 取得或归还的对象| SHARED["common_shared_alloc<br/>本 ABI 的 NtAllocateVirtualMemoryEx"]
    P64["AMD64 handler / 元数据写者"] --> SHARED
    SHARED -->|实际地址范围参数| BLOCK["低地址存储<br/>对象实际承载布局"]
    BLOCK -->|按原模块交付所有权及借用期限| OWNER["唯一对象所有者"]
    OWNER -->|所有消费者结束后| FREE["common_shared_free<br/>本 ABI 的 NtFreeVirtualMemory"]
```

region 表的写者取得新表并发布，读侧结束借用后由原 region 回收点释放旧表；缓存事件由发布者取得，原 cache 回收点释放。共享分配不改变这些消费者、叶锁或完成边界。按对象分配虚拟内存会增加地址空间占用和系统调用次数，因此仅迁移实际存在跨 ABI 分配释放的对象类别；纯 PE32 对象保留原分配方式。

AMD64 归档及 trace 的系统依赖按下表连接原生 ntdll，原函数继续持有本次任务及资源收尾：

| 消费者 | 实际原生依赖与结果消费 |
|---|---|
| 归档路径与目录 | 按原路径语义准备原生 SDK 对象；目录使用 `NtCreateFile` 的 `FILE_OPEN_IF` 和 `FILE_DIRECTORY_FILE`，文件使用 `FILE_OVERWRITE_IF`、`FILE_NON_DIRECTORY_FILE` 及同步文件选项，保持原共享访问语义 |
| 归档写入与关闭 | 以完整地址读取源内容到本帧归档缓冲；`NtWriteFile` 使用该缓冲及本帧原生 `IO_STATUS_BLOCK`，保持原分段、同步完成及实际写入结果；`NtClose` 在原真实帧及 `finally` 归还句柄 |
| 归档临时存储 | 本函数通过原生 VM 入口取得和归还，仅由 AMD64 消费的对象可以位于高地址，不写入 PE32 指针字段 |
| 干预日志与诊断 | 原格式化算法按 AMD64 编译，消费本 ABI 的 `va_list`；读取同一 PE32 TLS 中已有日志句柄，以原生 `NtWriteFile` 输出 |
| 计时、线程标识与致命终止 | 原生 `NtQueryPerformanceCounter`、实际 TEB64 线程标识和 `NtTerminateProcess`，保留原输出及致命边界 |

原生 SDK 输出对象由实际 AMD64 调用帧持有，系统指针不先缩为 PE32 指针。路径转换如由原生 Rtl 入口取得存储，沿该入口配套的原生释放函数归还。归档的 NTSTATUS、写入长度和资源失败由原归档边界处理；trace 保持原日志输出契约，不增加失败处理、重试或备用输出。相同句柄引用真实系统对象，参数扩展仍按实际接口解释伪句柄与普通句柄。

## 6. syscall 的识别、干预与实际执行

syscall 处理读取同一 Uc 当前 CS 的描述符状态，选择 x86 或 AMD64 的服务号索引，再以完整 EAX 查询。服务号数值不编码后端可通用使用的 ABI 标志，同值编号不能跨索引解释。两个索引分别从本进程实际 x86/AMD64 ntdll 的 NT 服务入口解析，不硬编码、不按导出序号、地址排序或相邻入口推算。

普通 x86 NT API 继续沿系统 WoW64 参数转换。样本自行进入 AMD64 后直接 syscall，系统按原生 ABI 解释其服务号、寄存器、SP 和所指对象；后端不自动把 x86 服务号或对象转成 AMD64 形式，也不为参数增加权限或格式预查。

AMD64 syscall 的首四参数来自 R10、RDX、R8、R9，后续参数从原 RSP+0x28 开始；普通 AMD64 函数入口第一参数来自 RCX。日志按实际入口取值；转入不同 ABI 的 handler 时，只在已有具体入口适配差异，进入同一业务主体。签名不参与构造执行参数。

有 handler 时执行原有模拟、重定向或结果改写；无 handler 时保留原服务号和参数交系统。无签名、索引未命中均不能拒绝、跳过或默认成无参调用。普通函数与 syscall 共用 call 记录和实际 GUEST 调用链，不增加固定 gate、专用执行返回队列或按 SP 选择续行的协议。

无 handler 的 syscall 沿既有 x86/x64 共用的实际执行机制继续，本次只接入模式对应的索引、现场与必要 ABI 差异，不另设计执行服务。系统实际返回后仍属于 GUEST；到达既有 NX 等交回边界时，由 context 恢复原 HOST 续行。该恢复属于 HOST/GUEST 上下文切换，与函数 ABI 转换无关。

## 7. 高地址访存与公开 UC 内存

### 7.1 固定操作入口

以下是 PE32 调用方使用的具体入口，在 ABI 不一致处连接原生实现；AMD64 调用方直接使用相同 ABI 的实现，不绕回 PE32。地址及长度保留完整数值，输出对象由实际调用帧持有。

```c
/* HOST 系统区间查询，非 VEH、无项目锁；输出直接使用 SDK 类型。
 * 返回连续同属性系统区间的原查询结果和状态，由既有内存接口边界消费。 */
NTSTATUS wow64_query_memory(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 *information);

/* HOST 已按既有访问语义确定的普通可访问内容，执行实际 memcpy。
 * bytes 为 PE32 调用帧可访问的缓冲；内部取址错误不返回默认内容。
 * 不能以此替代 GUEST 的 guard/NOACCESS 访问或公开 UC 的错误处理。 */
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
void wow64_memory_write(gaddr_t address, const void *bytes, uint64_t size);

/* 公开 UC 内存的原 runtime_mem_access 完整处理单元，见第 7.2 节。
 * HOST、非 VEH、无项目锁；uc/bytes 是本次借用的 PE32 对象。
 * prot/write、分段推进、局部 SEH、finally 和返回值保留原契约。
 * 实际 AMD64 处理体按 PE32 布局访问 uc，依赖连接随所属 memory 交付。 */
uc_err wow64_mem_access(uc_engine *uc, uint64_t address, uint32_t prot,
    void *bytes, uint64_t size, bool write);

/* HOST Windows VM 操作，非 VEH、无项目锁。
 * base/size 是本次系统调用的完整输入输出，不是 PE32 指针槽镜像。
 * 返回原状态；实际完成后的 region、归属与缓存发布由 memory 处理。 */
NTSTATUS wow64_allocate_memory(gaddr_t *base, uint64_t *size,
    DWORD allocation_type, DWORD protection);
NTSTATUS wow64_protect_memory(gaddr_t *base, uint64_t *size,
    DWORD protection, DWORD *old_protection);
NTSTATUS wow64_free_memory(gaddr_t *base, uint64_t *size, DWORD free_type);
NTSTATUS wow64_flush_instruction_cache(gaddr_t base, uint64_t size);

/* memory 既有值类型，compare/value 为输入，observed 为实际旧值。
 * 16 字节消费 lo/hi，小宽度消费相应低位，不持有目标地址。 */
typedef struct runtime_atomic_value {
    uint64_t lo;
    uint64_t hi;
} runtime_atomic_value_t;

/* HOST 普通直接 CAS 的实际 ABI 入口，非 VEH、无项目锁。
 * size 为 1/2/4/8/16，页面访问条件沿既有 TLB 语义，不另作预查。
 * compare/value/observed 仅本次借用；处理器决定提交及 observed。
 * 本入口不运行 Uc、不切换 HOST/GUEST。 */
void wow64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed);
```

普通 HOST 高地址读取只需要实际寻址能力及必要 ABI 适配。`wow64_mem_access` 是 PE32 公共内存路径连接原 AMD64 完整处理体的固定边界，和 void 复制入口承担不同的实际结果契约，不能互相替代。GUEST 实际访问需要哪个环境及何时交接，由既有 [access](modules/L2-runtime/memory/access.md) 和 [atomic](modules/L2-runtime/memory/atomic.md) 契约决定；沿原 runtime 入口实施，不增加一套 WoW64 的 GUEST 访问转发接口。进入 AMD64 GUEST 后，实际访存和 CAS 直接调用同 ABI 的原生实现，不绕回上述 PE32 入口。

### 7.2 调用链的完成与错误边界

高地址查询接入 [uc_memory 的区间访问视图](modules/L2-runtime/memory/uc_memory.md#区间访问视图)：`runtime_memory_query` 取得连续同属性系统区间，与 `region_access_segment` 的 managed/current_x 范围及 TEB/KUSER 改道边界取交集，按值交付 `runtime_memory_view_t`。高地址入口提供实际系统查询结果，组合与分类仍由原 memory 所有者完成，不另建 WoW64 区间缓存。TLB 按页安装，`CPUIOTLBEntry.win_size/win_fetch` 只交付本次填充结果；地址和连续长度均保留完整数值。

| 消费者 | 必须保留的行为 |
|---|---|
| 高地址取指和代码读取 | 查询、复制、PC 和译码地址均不截断 |
| 软件 TLB 与 JIT 寻址 | 按连续区间消费、按页安装；HOST 指针不能表示的地址进入实际原生路径，不构造截断后的 addend |
| 指令读写及向量访问 | 同语义跨页保留原地址和宽度，遇不同语义才分段；保留原 hook 范围及部分完成语义，内部片段不重复通知 |
| 原子 RMW | 保持完整 CAS 和实际提交结果，16 字节不拆成低宽度非原子操作 |
| `uc_mem_*` / `uc_vmem_*` | 保留权限、错误结果、已完成前缀及保护恢复语义 |
| 映射、改权、解除映射和关闭 | 在 Windows 实际完成后由原 memory 所有者发布 region 和缓存变化 |
| 日志读取 AMD64 指针目标 | 按目标签名布局及完整地址读取，不先转为 PE32 uintptr_t |
| TEB32/TEB64 仿真访问 | 按实际视图及字段宽度改道，不把同名字段混为同一对象 |

UC 判定的仿真故障先交原 hook；实际 GUEST 访问的 guard、NOACCESS、栈增长及异常继续由 Windows/Wine 处理。公开 UC 内存接口仍在其原结果边界处理，不以 void memcpy 入口吞掉失败；不截获 GUEST 原生异常后改写、重放同一次访问。具体职责见 [memory](modules/L2-runtime/memory/memory.md)。

公开高地址读写沿原 `runtime_mem_access` 的完整处理单元接入：实际 AMD64 复制在 AMD64 局部 SEH 中执行，复制结果交回原 UC 返回点；临时改权在本次真实处理帧的 `finally` 中归还。PE32 外层的 SEH 不作为 AMD64 故障的处理边界。区间推进、失败段读输出、可能部分写入的失效及缓存刷新仍沿原契约，不新增通用故障对象、异常重投递或失败后重放。PE32 入口只在实际函数 ABI 边界适配，本次操作始终属于 HOST，不运行 Uc 或 hook，也不因此切换到 GUEST。第 7.1 节的 void 读写入口只用于其注释限定的普通可访问内容。

该 HOST 操作从原 PE32 低地址栈进入 AMD64，必要的缓存协作可按原型在同一 HOST 调用链连接 PE32 实现，不必把 Unicorn 的缓存操作重编译成按 x64 对象布局运行的代码。实际接口保持：

```c
/* 原 memory/cache 接口；AMD64 HOST 处理体的调用只适配其实际 ABI。
 * 无项目锁，不进入 GUEST，不增加 CPU 保存或上下文切换。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
void runtime_cache_sync(uc_engine *uc);
```

构建连接这些固定原型的实际调用边界，不增加任意目标入口。此处低地址 HOST 栈的条件来自 PE32 调用链，不能推广到 AMD64 GUEST 的高地址栈；NT handler 的写侧和资源依赖仍按第 5.4 节分别落实。

同一次访问只合并 rw、fetch、redirect 相同的连续区间，具体消费见 [access 的同属性跨页访问](modules/L2-runtime/memory/access.md#同属性跨页访问)。hook 或 GUEST 往返后结束旧视图有效期；实际访问正常完成直接交付结果，后续访问或 hook 重试重新取得当前区间。代码页成员、SMC 与 watchpoint 保持页级消费，停止后不触碰下一指令；内存变更仍由实际完成点发布失效并在所属 HOST 同步，见 [cache 的页面与执行边界](modules/L2-runtime/memory/cache.md#页面与执行边界)。

静态 TLS 样本寻址表保持样本 PE32 的实际索引和 4 字节表项，只供原仿真 TEB 寻址改道。进入 AMD64 不另建样本表、不安装到 TEB64，也不替换系统 TLS 根。

## 8. region 的 AMD64 读侧

当前 [region 契约](modules/L2-runtime/memory/region.md#受管范围类型)将表类型、根、读者计数、回收链及叶锁留在 region.c 文件私有范围，其他模块通过协作入口按值查询。本方案为 AMD64 VEH 增加同一不可变表的原生读者，只放开读取根及登记读者所需的定位符号；叶锁与回收链继续私有，所有者仍为 PE32 region.c。以下为拟议的 PE32 布局及共享声明，须同步纳入 region 与 [runtime 源码声明归属](modules/L2-runtime/runtime.md#源码声明归属)，不表示当前已存在这些外部符号：

```c
typedef struct region_info {
    gaddr_t base;
    uint64_t size;
    bool current_x;
    bool allocation_x;
    bool host_x;
} region_info_t;

typedef struct region_table {
    uint64_t count;
    struct region_table *retired_next;
    region_info_t blocks[];
} region_table_t;

/* 唯一对象由 PE32 region.c 定义；仅放开实际原生读者需要的定位符号。 */
extern _Atomic(region_table_t *) region_current_table;
extern _Atomic(uint64_t) region_readers;
```

这些声明归 PE32 所有者，AMD64 单元连接同名字节标号，使用 PE32 生成的字段偏移和宽度读取根与块，不按自身结构布局解引用。读取以顺序一致的原子操作先登记读者，再加载根和不可变块，按值复制查询结果后结束借用；原子宽度及顺序与原写者一致，表借用不跨 UC 执行、guest 回调或 HOST/GUEST 切换。

VEH 不等待写者、不取得叶锁、不分配或复制 region 表。PE32 写者仍在读者归零后回收旧表，不增加第二套计数、快照或 ready 状态。所有者、发布和回收见 [region](modules/L2-runtime/memory/region.md)。

## 9. Unicorn 动态模式及公开接口

完整 16 项整数/向量寄存器由同一 Uc 持有。[有效组合并规则](modules/L2-runtime/context.md#现场导出导入与-host-续行捕获)继续保留 x86 系统输入未表示的高位状态。上下文切换直接在同一 Uc 与 TLS 中 64 位 `context_thread_env` 的系统槽之间转换，删除通用 CPU 传输结构及整份 get/set 接口。日志及普通状态操作读取同一 Uc，ABI 适配不采集逻辑 CPU。

Unicorn 改动沿实际消费者展开，不能仅扩大某个传输结构或改写初始 `uc->mode`：

1. 保留同一 Uc 的 x86 创建方式；样本执行远转移、写入 CS 或导入实际现场时，按真实描述符及系统交付状态实时进入对应模式。`runtime_x86_platform_t` 继续交付创建时的实际平台事实；另一模式的描述符及 TEB 寻址按真实进入路径取得，不另建 AMD64 寄存器初态或模式副本。
2. 远转移、CS 写入及实际现场导入更新段缓存和执行标志；译码、取指和指令语义使用当前模式。
3. 逐处区分 `uc->mode` 的创建配置用途与当前模式用途，不用全局改写配置代替架构状态。
4. 公开寄存器接口访问完整 GPR、XMM/YMM 高寄存器、x87 及实际段状态，不因 UC_MODE_32 初态裁掉高寄存器。
5. `emu_start` 的 begin/until、退出地址及 PC 读写保持接口所需完整宽度，并按当前执行语义消费。
6. Unicorn 自身 context 保存恢复包含同一 CPU 的完整寄存器、模式相关状态及其拥有的描述符存储，恢复后沿该现场继续；不依赖已失效的临时对象指针。
7. x86 系统输入仅合入其实际有效字段，缺席高位状态保留 Uc 原值，不能从系统转换后的临时硬件寄存器补造。

`run` 按本次同一 Uc 当前逻辑模式准备参数；入口地址本身不用于推测函数 ABI，也不自动改变 CS。需要按另一模式启动时，脚本先按公开寄存器/context 契约准备该模式及现场。装载与执行分开，构造不提前调用映像入口、初始 TLS callback 或 DllMain。Python 始终操作同一 Uc，不增加会话、RPC 或另一套执行控制模型。

实际进入和切换处按来源保存续行所需值，再恢复目标已有现场。固定 Wine 的 x86 系统服务会消费 R13/R14；HOST 进入 GUEST 前将自己的所需值保存在唯一 HOST 槽，GUEST 的完整寄存器留在同一 Uc 或本次真实来源输入中。恢复时分别消费所属端的保存值，不能临时从另一端覆盖。这是实际现场的保存和消费时序，不构成额外 AMD64 初态，也不使普通 ABI 调用隐式捕获线程上下文。

## 10. 原生现场、异常与同一次上下文交接

### 10.1 范围与复用点

WoW64 的 AMD64 API 监控只覆盖 NT 函数；AMD64 异常复用现有 x64 实现的 NX 交回、仿真故障投递及断点 PC 语义。本次不接入 AMD64 未处理异常过滤器注册及其通知路径。既有 x86 和原生 x64 后端的未处理异常行为保持原契约。

系统回调沿 64 位系统调用 handler 所在的真实 GUEST 调用链，按 AMD64 ABI 接入；handler 对原函数的调用、系统到 callback 的调用及实际返回均由原生 ABI 和 Windows/Wine 维护。受管 callback 入口触发既有 NX 后保存实际来源，恢复 HOST 并由同一 Uc 仿真；后续恢复 GUEST 时继续原调用帧。该系统回调接入不依赖新增未处理异常注册。

以现有 `context_veh.c`、`context_x64.asm`、`exception.c` 和 `execute.c` 为基础修改实际差异。已有异常代码的责任保留：

| 原实现 | WoW64 下的实际连接 |
|---|---|
| `context_veh` / `context_veh_register` | 在原生异常链登记 AMD64 回调；按有效组写入原 context 的 NX 输入，再改至原 landing |
| `context_landing` | VEH 外进入既有 context 交接，读取 PE32 指针字段，恢复 x86 HOST；不是普通 ABI 返回入口 |
| `context_first_landing` | 首次受管线程在来源失效前保存 GUEST 输入及实际环境，沿线程接入流程建立 x86 HOST 执行帧，再导入同一 Uc；Uc 创建仍为 x86 |
| `runtime_exception_convert` | HOST 从同一 Uc 的实际模式及故障事实形成记录，保留高地址；不为故障分类增加另一份持久现场 |
| `context_exception_call` / `runtime_exception_raise` | 在实际 AMD64 GUEST 环境构造原异常调用帧，调用原生 NtRaiseException，实际失败沿原诊断边界终止 |
| `exception_measure` / `context_trap_raise` | 复用原断点偏移测量；x86 与 AMD64 使用各自真实生产路径所得结果 |
| 64 位 NT handler 与系统 callback | 以 AMD64 ABI 进入真实调用链，受管 callback 通过原 NX 保存来源并交回同一 Uc |

这些原函数继续完成原来的动作；构建只区分 PE32 与 AMD64 符号的连接，不为每个函数再加转发壳。原文件私有函数仍由原文件持有，其地址由同 ABI 的初始化代码登记。

### 10.2 PE32 调用方需要的具体接口

以下是确有 PE32 调用者的固定边界。它们连接具体 AMD64 SDK 操作，不接受通用操作号或任意函数地址；AMD64 调用者直接调用同 ABI 实现。原 `context_init`、`runtime_exception_init` 继续由所属模块组织初始化，不再增加包办入口定位、布局、NX 和异常的 `wow64_init`，也不建立第二个异常初始化总入口。

```c
/* 原 context 初始化给出原生安装布局所需的系统大小、组和特性。
 * size 覆盖 HOST 普通捕获、暂停及 GUEST 安装需要的实际组与对齐余量。 */
extern uint64_t g_context_size;
extern DWORD g_context_flags;
extern uint64_t g_context_xstate;
/* AMD64 编译单元给出的 offsetof(CONTEXT, ContextFlags)。
 * PE32 执行循环只在 TLS 环境内唯一 HOST 槽的既有消费边界使用。 */
extern const uint32_t context_system_flags_offset;

/* 原线程装载初始化边界，非 VEH、无项目锁；按本次实际调用 ABI 进入。
 * 进程级系统布局已取得；为本线程取得唯一 64 位环境对象及 HOST/GUEST
 * 系统槽，初始化 SDK 布局，并将不透明低地址写入 PE32 TLS.context。
 * 不采集寄存器、不创建 Uc、不执行样本；线程退出由 context 归还资源。
 * 实际分配及 SDK 初始化失败沿已建立的 common 诊断边界处理。 */
void context_env_prepare(void);

/* HOST、非 VEH、无项目锁；storage 由 context 按 g_context_size 取得。
 * 调用原生 RtlInitializeExtendedContext2，在本帧用 SDK CONTEXT_EX
 * 定位 legacy CONTEXT，再将其低地址写入 PE32 的 *target。
 * target 与 storage 的起始地址不假定相同；不能向 void ** 写 8 字节。
 * flags/xstate 属于原生安装表示。无分配、无 Uc 操作，返回实际 NTSTATUS。 */
NTSTATUS wow64_context_prepare(void *storage, DWORD flags,
    uint64_t xstate, void **target);

/* 涉及 x64 的当前线程交接，由 context 完成目标环境安装后调用。
 * 使用原生 64 位 NtContinue；target 的有效 CS 可为 x86 或 AMD64。
 * 成功到目标续行、不返回，不以目标 CS 选择 x86 NtContinue。
 * 实际失败原样返回 NTSTATUS，由 context 恢复来源环境并处理。
 * target 为实际有效的 AMD64 SDK 系统表示，存储由调用方持有。 */
NTSTATUS wow64_continue(const void *target);

/* AMD64 系统格式的真实采集与安装，调用者保持目标暂停及生命周期。
 * 存储由 context 提供并准备；返回原 NTSTATUS，不预查句柄权限。
 * 原生采集与安装消费 AMD64 SDK 格式；x86 的 WOW64_CONTEXT 请求
 * 沿其真实接口解释，不能只按目标 CS 替换系统入口或强转存储。 */
NTSTATUS wow64_get_thread_context(HANDLE thread, void *target);
NTSTATUS wow64_set_thread_context(HANDLE thread, const void *source);
```

`wow64_continue` 是 PE32 调用方进入原生 64 位 `NtContinue` 的具体 ABI 入口，保持 `alert=FALSE`。AMD64 调用方直接调用同 ABI 的原生函数。它不选择 HOST/GUEST、不捕获来源现场，也不决定恢复后的模式；这些分别由 context 的实际交接和目标系统现场决定。

`g_context_size` 由原 context 初始化调用原生 `RtlGetExtendedContextLength2` 取得，包含系统要求的对齐余量，不能以 `sizeof(CONTEXT)` 或固定数组代替。`context_env_prepare` 分别将 HOST/GUEST 的 allocation 和 SDK 定位地址交付唯一环境对象；它建立存储，不形成另一套线程上下文。原异常投递和 Get/Set 所需的 SDK 参数缓冲仍按其真实调用帧持有，不作为 HOST/GUEST 的保存槽。系统大小查询失败沿初始化边界处理，布局初始化失败由取得存储的实际所有者处理。

HOST 捕获有效性仍由原槽的 `ContextFlags` 表达，恢复后在原消费点清零，不另设 active 字段。原 PE32 执行循环和 landing 不把环境对象或系统槽按 CONTEXT32 解引用；实际需要的定位由 AMD64 编译单元交付字段偏移和宽度，普通执行循环对这一 DWORD 的必要访问使用上述 SDK 偏移。该常量只交付真实布局事实，不形成系统字段读写服务或现场镜像。

调试寄存器继续在原线程控制的 Get/Set/Suspend 转换处按实际 SDK 字段处理，不保留独立的 `wow64_debug_read/write` 字段服务或中转数组。原 context 的 CPU/系统格式转换已有这些实际消费者，应随完整转换单元适配。

HOST 槽与转移接口仍归 context，本方案将接收系统存储的参数改为 PE32 可传递的不透明地址，完整迁移原调用方：

```c
typedef struct runtime_thread_record runtime_thread_record_t;

/* 当前实际 HOST 调用点，写入 context 唯一 HOST 系统槽；可从同一捕获点再次续行。
 * 涉及 x64 的 WoW64 槽使用 AMD64 SDK 格式，返回目标 CS 仍可为 x86。
 * WoW64 的 PC/SP 指向原 x86 调用者捕获点之后，不能保留 AMD64 helper 内部续行；
 * 原生 x64 后端仍捕获自己的 AMD64 调用点。
 * 捕获范围见第 3.2 节；不是每次 ABI 适配的快照。 */
void context_host_capture(void *out) __attribute__((returns_twice));

/* 来源现场已保存在 TLS 环境的所属槽；保存来源环境并安装目标环境。
 * next 借用该线程环境内目标端的 AMD64 SDK 槽，切换安装消费。
 * 当前线程安装成功到目标续行；实际返回先恢复来源环境，再沿原致命边界处理。
 * 已暂停目标安装成功返回并保持挂起；同步与生命周期归调用方。 */
void context_transfer(runtime_thread_record_t *thread,
    bool to_guest, const void *next);

/* HOST 切出前的实际现场转换；out 通常为 TLS 环境的 GUEST 系统槽。
 * 原异常投递需要的 fault SDK 参数缓冲也可直接接收同一 Uc 的值。
 * 只写本次系统输入要求的有效组，不运行 Uc 或 hook。
 * 这是上下文/系统参数准备，普通函数 ABI 交接不隐式调用。 */
void context_guest_export(uc_engine *uc, void *out);

/* 原 NX 的上下文切换输入保存，系统 source 仅在实际生产者借用期有效。
 * 来源布局由生产接口及其编译 ABI 确定，直接复制/转换至 TLS GUEST 槽，
 * 同时保存 guest_source_flags/xstate；x86 输入不补造缺席高位。
 * 不访问 Uc、不分配、不持项目锁，不能保留原系统指针。 */
void context_guest_save(const void *source, DWORD flags, uint64_t xstate);

/* 恢复 HOST 后或首次 HOST 接入时，直接将 TLS GUEST 槽导入同一 Uc。
 * 仅合入保存的来源有效组；x86 输入未表示的高位保持 Uc 原值。
 * 完成后结束本次来源借用，不修改真实线程寄存器、不运行 Uc 或 hook。
 * 普通交接不改写 Uc 的虚拟调试组。 */
void context_guest_import(uc_engine *uc);
```

上述接口修改连同原调用方迁移，原通用 CPU read/write 及全量 state get/set 接口删除。`context_guest_save` 取代 NX 生产者对 CPU 中间结构的写入，直接写环境的 GUEST 槽；`context_guest_import` 只消费该槽，不接受另一份 CPU 值。来源布局由实际生产接口确定，来源有效组单独保留；统一的 AMD64 保存格式不使 CONTEXT32 可被强转为 CONTEXT64。

Unicorn 集成直接转换自身实际字段与真实 SDK 输入输出，接口分别按实际 SDK ABI 编译，构建连接对应符号。这里的 SDK 参数对象可以是环境系统槽或原 Get/Set 的调用参数；布局由该接口编译使用的 SDK 类型确定，不按目标 CS 或 flags 猜测 C 对象布局：

```c
/* 本编译 ABI 的 SDK CONTEXT 输入输出；只访问同一 Uc 的逻辑 CPU。
 * get 写 out 所请求的组；set 按来源 flags/xstate 合入有效组，保留其余。
 * 若来源为 x86，有效整数/向量组只覆盖实际表示的低 8 项，
 * 即使保存对象已规范化为 AMD64 布局，也不把缺席高位写入 Uc。
 * 无分配、项目锁、样本或 hook 执行；跨线程使用由样本维持同步和寿命。 */
void uc_win_x86_context_get(uc_engine *uc, CONTEXT *out);
void uc_win_x86_context_set(uc_engine *uc, const CONTEXT *source,
    DWORD flags, uint64_t xstate);
```

HOST/GUEST 切换的 export/import 调用对应的 SDK 转换实现；thread Get/Set 在自身实际 SDK 边界使用相同转换算法，直接读写目标唯一 Uc，不借用或改写目标在途 GUEST 保存槽。Get/Set 原调用及来源请求组仍按原线程控制契约处理。loader 参数准备、调用日志、返回观察及普通状态读写只读写所需 Uc 寄存器，不为此构造整份现场，也不安装真实线程上下文。

由 PE32 传递的环境及系统槽地址指向实际所有者取得的低地址存储。系统交付的高地址 SDK 指针在其 AMD64 生产者借用期内直接消费，将必要有效组写入已有 GUEST 槽，不能先缩成 PE32 `void *`。SDK 布局初始化和组复制复用原生 ntdll 的实际 Rtl 入口；不能把 PE32 的 `void **`、对象字段或 Windows 错误值位置直接当作 AMD64 输出参数使用。适配在真实参数读写处完成，不定义系统字段镜像。

原 context 的实际转换按 SDK 格式及 PE32 Uc 的真实字段访问，AMD64 编译单元使用 Unicorn 集成交付的实际偏移和宽度，不能按自身编译出的 `uc_engine` / CPU 结构强转。这里只适配原转换实现及其真实调用点，不为 WoW64 再设导入导出层。x86 系统输入由其真实生产者解析后按有效组合入；原生安装表示统一不等于所有输入格式统一。

### 10.3 系统实际调用的原生入口

以下是从现有 x64 代码复用的真实原型，只在 AMD64 单元声明；PE32 不以这些函数原型直接调用它们。它们不是新增的 `context_native_*` 包装层。

```c
/* context_veh.c 私有；原始 info 仅本次借用，VEH 内不分配、不运行 Uc。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
bool context_veh_register(void);

/* context_x64.asm / context.c；VEH 外落点，按实际 PE32 元数据定位。
 * HOST/GUEST 环境及 HOST 槽继续由 context 唯一管理。 */
void context_landing(void);
__declspec(noreturn) void context_first_landing(void);

/* execute.c；实际 GUEST 帧，直接调用同 ABI 的原生 NtRaiseException。
 * 系统接受后沿原异常流程继续；实际返回在此处按原失败边界记录并终止。 */
__declspec(noreturn) void runtime_exception_raise(
    EXCEPTION_RECORD *record, CONTEXT *fault, BOOLEAN first);

/* 原异常调用点及测量入口，保留原实际 ABI 和返回语义。 */
__declspec(noreturn) void __fastcall context_exception_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_access_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_atomic_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
NTSTATUS context_trap_raise(gaddr_t raise,
    EXCEPTION_RECORD *record, CONTEXT *context);
extern const uint8_t context_trap_raise_resume[];
```

HOST 的故障转换沿原函数调整接口，直接更新同一 Uc，不再交付整份 CPU 中间结构：

```c
/* runtime_exception_facts_t 沿 runtime 原定义，只在本次调用借用。
 * HOST、非 VEH、无项目锁；读取实际模式和必要寄存器，填写 SDK 记录，
 * 将转换接受的 PC 调整直接写入同一 Uc。返回值表示是否首次机会，非成功标志。 */
bool runtime_exception_convert(uc_engine *uc,
    const runtime_exception_facts_t *fault, EXCEPTION_RECORD64 *exception);
```

`context_exception_call` 的参数是原异常调用帧已持有的三个实参，使用该 AMD64 入口实际消费的 8 字节字段，不指向 PE32 本机字数组，也不形成通用调用包。`runtime_exception_raise` 原本就承担系统实际返回后的致命边界，无需再套一层返回状态函数。断点转换读取对应原生测量路径的进程期结果，不把 x86 结果套到 AMD64，也不每线程复制测量状态。

PE32 生产这些原固定 GUEST 调用点的实参时，分别使用 3 项、5 项、5 项的 `uint64_t` 本帧数组：异常为 record/fault/first；访问为 address/size/write/value/result；原子为 address/size/compare/value/observed。低地址对象指针转成完整实参值，GUEST 地址和 value 保留原宽度。这些数组只在实际 HOST 调用帧存活期内借用，直接由对应汇编入口消费，不加函数目标、操作号、参数数量或回切字段。源 GUEST 为 x86 时，仍使用原 x86 入口实际要求的字段排列；不能只扩大原 `uintptr_t` 数组后继续交给 x86 汇编。

断点测量值的实际存储分别对应两条生产路径：

```c
/* exception 所有者持有；初始化写入，HOST convert 按实际投递模式读取。 */
extern int64_t runtime_breakpoint_delta;
#if !defined(_WIN64)
extern int64_t runtime_amd64_breakpoint_delta;
#endif
```

原 `runtime_exception_init` 顺序组织两种模式各自的真实测量帧，经唯一 context 切换交回同一个 HOST 调用点，再释放各次实际取得的临时测量栈。跨 ABI 入口只传递明确实参，不在其中隐藏测量切换。

### 10.4 输入保存、交回和结果消费

原生 NX 的原始 SDK 现场只在分派借用期内有效。满足既有 NX 归属的实际 GUEST 输入，由 `context_guest_save` 在其真实 SDK 边界直接保存到 TLS 环境的 GUEST 槽，记录来源有效组后再改写实际 landing；原系统记录及扩展区指针不跨交回借用，也不在 VEH 中调用 Uc。环境对象通过原后端静态 TLS 定位，首次输入保存不要求身份记录或 Uc 已经建立。x86 故障在系统 WoW64 转换后形成的原生工作现场供系统分派消费，不能因为它使用 AMD64 SDK 布局就当成原 GUEST AMD64 CPU 导入。

landing 经原 `context_transfer` 消费同一环境对象的 HOST 槽并恢复 HOST，原执行流程调用 `context_guest_import`，将 GUEST 槽的来源有效组直接合入同一 Uc，随后结束本次输入有效期。下次 HOST 切出时，`context_guest_export` 用当前 Uc 的实际值重新填写同一 GUEST 槽；其安装用途已经在此前交接完成后结束，不与本次 NX 来源并行持有。普通函数、helper 和 handler 的 ABI 交接不写这些槽，也不进入上述保存和恢复流程。

首次受管线程的 GUEST 系统槽已在原线程 TLS 初始化时准备，VEH 在来源失效前将实际输入写入该槽，来源环境在实际接入处保存。随后 `context_first_landing` 沿原 thread/context 配对取得 HOST 栈及线程记录，借用环境已有的唯一 HOST 槽建立本线程 x86 HOST 执行帧，经同一 `context_transfer` 进入 `runtime_thread_entry`，建立唯一 Uc 后直接导入 GUEST 槽的来源有效组。来源可能处于 AMD64；它决定本次导入内容，不要求预先创建 AMD64 初态。建立 HOST 执行帧和普通 HOST 捕获分别消费自己的实际输入，不能把已保存的 GUEST 值作为旧 HOST 续行。

已配对线程每次进入 GUEST 前，将同一 Uc 的安装输入写入 TLS 环境的 GUEST 槽，由 `context_host_capture` 将实际 HOST 续行及其系统转换所需值写入唯一 HOST 槽，然后执行唯一交接；实际 NX 交回将来源有效组保存回 GUEST 槽，再恢复唯一 HOST 槽。系统线程初始化及转换帧仍由真实 Windows/Wine 流程维护，不另起 `BTCpuSimulate` 循环、HOST64 根帧或异常转发包装。

系统 callback 使用 64 位系统调用 handler 和 AMD64 实际回调原型，沿该 GUEST 调用链继续；受管入口使用上述 NX 生产和消费路径。WoW64 AMD64 不新增 `SetUnhandledExceptionFilter`、原生旧过滤器状态、模块装载或通知队列，也不把它们列为执行前提。既有 x86 及原生 x64 的未处理通知仍按各自原契约处理。

x86 保留原分派和 CONTEXT32 转换；AMD64 原场不先转为 x86 CONTEXT 再补造高位。来源格式由生产接口确定，目标模式由 CS 决定。实际 GUEST callback、异常搜索、恢复及展开继续交系统，不据此判定在途调用已经完成或丢弃日志。

普通 HOST 和 Suspend 共用原 context HOST 槽，调试组由线程任务单独消费。HOST 续行恢复沿既有上下文切换完成，与 ABI 转换无关。

### 10.5 原生恢复入口与目标执行模式

涉及 x64 的当前线程恢复进入 AMD64 `NtContinue`，输入为 AMD64 SDK 系统现场。`SegCs` 描述目标恢复后执行的子模式，不决定 `NtContinue` 自身的调用 ABI 或系统存储格式。因此 AMD64 GUEST 交回 x86 HOST 时仍走原生 64 位入口，消费 HOST 自己的保存值；不先进入 x86 ntdll 再借系统服务转换恢复 HOST。

| 实际动作 | 系统输入与入口 | 目标与完成 |
|---|---|---|
| HOST 恢复 AMD64 GUEST | 从同一 Uc 准备 AMD64 SDK 现场，调用原生 64 位 `NtContinue` | 目标 CS 为 AMD64，进入原 GUEST 续行 |
| AMD64 GUEST 恢复 x86 HOST | 消费唯一 HOST 槽中的 AMD64 SDK 现场，调用同一原生 64 位入口 | 目标 CS 为 x86，恢复原 HOST PC/SP 及其实际原生续行状态 |
| 跨模式执行链恢复 x86 GUEST | 将来源实际有效组合入同一 Uc，准备原生系统安装输入 | 目标 CS 为 x86，沿 GUEST 的真实 Windows 调用链继续 |
| 已暂停 HOST 的采集、GUEST 安装及 HOST 恢复 | 原生现场用原生 Get/Set 系统路径；WOW64_CONTEXT 请求按所属真实接口解释 | 安装成功仍保持挂起，实际恢复由 Windows Resume 决定 |

原生 x64 后端沿自己的既有执行主线。本方案 PE32 WoW64 的 HOST 槽及安装输入固定为原生格式，不能在同一槽上按本次 CS 选择 CONTEXT32 或 CONTEXT64。目标模式由目标现场确定，来源格式由真实生产接口确定，系统入口消费它要求的格式；三者不能用“目标是 x86”合并成一次分派。Suspend/Resume 中采集被中断 HOST、安装 GUEST 和恢复 HOST 也分别按实际系统现场解释，不从调用方位数或 HOST/GUEST 名称推断。

以下只画涉及 x64 的交接，函数参数及调用帧仍由实际调用点处理：

```mermaid
flowchart TD
    EXEC["runtime_execute(uc)"] -->|进入 GUEST| TRANSFER
    LAND["context_landing()"] -->|恢复 HOST| TRANSFER
    SUSPEND["context_thread_suspend(record)"] -->|安装 GUEST| TRANSFER
    RESUME["context_thread_resume(record)"] -->|恢复 HOST| TRANSFER

    TRANSFER["context_transfer(thread, to_guest, next)"] --> SAVE["environment_save(...)"]
    SAVE --> ENV["environment_install(...)"]

    ENV -->|当前线程；调用方 x86| WCONT["wow64_continue(target)<br/>PE32 ABI"]
    WCONT -->|固定 ABI 适配| CONT64["AMD64 ntdll!NtContinue(...)"]
    ENV -->|当前线程；调用方 AMD64| CONT64
    CONT64 -->|目标 CS 为 AMD64| G64["AMD64 GUEST 续行"]
    CONT64 -->|目标 CS 为 x86| C32["x86 HOST 或 GUEST 续行"]

    ENV -->|已暂停线程，原生系统现场；调用方 x86| WSET["wow64_set_thread_context(thread, source)<br/>PE32 ABI"]
    WSET -->|固定 ABI 适配| SET64["AMD64 ntdll!NtSetContextThread(...)"]
    ENV -->|已暂停线程，原生系统现场；调用方 AMD64| SET64

    CONT64 -->|实际返回失败| RESTORE["恢复来源环境"]
    RESTORE --> FATAL["common_failure_fatal(...)"]
    SET64 -->|实际安装失败| FATAL
```

`environment_save/install` 是原 context 文件内的环境函数；图中没有新增分派函数或通用调用器。AMD64 调用方直接进入同 ABI 的原生系统函数，不绕回 PE32 的 `wow64_continue` 或 `wow64_set_thread_context`。当前线程安装失败时，`context_transfer` 按原边界先恢复来源环境，再进入致命诊断。

目标环境安装至系统安装调用之间只执行必要字段操作及固定 ABI 边界，不再定位模块、分配、初始化、记录日志或运行 Uc。入口地址、系统布局、存储和目标续行均须在该窗口之前由其原所有者准备；这是一条真实执行时序，不新增 ready 字段或预检。

## 11. 已确定的行为与实施适配点

本稿只有 HOST 和 GUEST 两套线程上下文，仅两者之间的切换保存和恢复真实线程现场；同一端内部的普通函数、helper、handler 及 x86↔x64 按实际 ABI 交接。TLS 的 64 位 `context_thread_env` 持有两端系统槽及环境，寄存器在该系统表示与同一 Uc 之间直接转换，不另设通用 CPU 中间结构。AMD64 在实际执行中实时进入，不另建初态。涉及 x64 的当前线程恢复使用原生 64 位 `NtContinue`，目标 CS 可以是 x86 或 AMD64。无 handler 的 syscall 保持既有执行方式；系统 callback 沿 64 位系统调用 handler 的实际调用链及 NX 接入，WoW64 AMD64 不增加未处理异常注册。

现有 x64 实现直接复用，重点审阅第 3、5、7、10 节类型和接口的必要差异。WoW64 的 AMD64 监控限定为 NT 函数项、NT 签名和同一 call 栈；handler 所需系统操作、共享存储及输出沿各所属模块直接连接原生 ntdll，不扩张样本 DLL 的监控范围。

| 实施位置 | 适配内容 |
|---|---|
| NT handler | 保留原 x64 业务主体和资源责任，修改实际 NT 入口绑定和共享数据访问 |
| PE32 共享对象 | x64 代码按实际字段宽度和偏移访问 PE32 TLS、Uc、线程记录和 region；TLS.context 引用的 64 位环境按其自身布局解释 |
| 系统现场转换 | TLS 的唯一环境持有 HOST/GUEST 系统槽；同一 Uc 与 SDK 槽直接转换，NX 在来源借用期内保存到 GUEST 槽 |
| 上下文系统入口 | 涉及 x64 的当前线程恢复走原生 NtContinue；目标 CS、来源格式、系统入口 ABI 分别解释；固定 Wine 完成实际 CS/SS 恢复适配 |
| 实际跨 ABI 函数调用 | 固定入口只处理本次原型所需的参数、调用帧及返回值差异；同 ABI 调用直接连接 |
| 线程环境 | 明确 TEB32/TEB64 的字段、实际消费者及同一次交接中的保存安装时序 |
| 系统 callback | 使用 64 位系统调用 handler 及 AMD64 回调原型，受管入口沿 NX 保存实际来源并交回同一 Uc |
| 共享对象与资源 | 保留 PE32 布局及原所有权；跨 ABI 取得归还的对象使用统一低地址 VM 分配释放，其他对象保留原 PE32 服务 |
| 元数据与日志 | 原模块维护唯一元数据及同步责任；格式化按本 ABI 编译，原生输出借用原日志状态 |

以上是实施时对既有代码的适配责任，不增加无 handler 执行服务、HOST 恢复协议、运行期预检或额外状态。

接口和结构按实际用途作以下取舍，删除项连同原调用者设计一起移除：

| 对象或接口 | 结论与实际消费者 |
|---|---|
| `api_export_t/define_t/module_t` | 保留原类型，只扩宽实际代码地址数值；x86 与 AMD64 NT 的索引及原函数定位共同消费 |
| `call_prepare/call_return`、`call_state_t` | 合并为原唯一调用与返回观察；入口查询使用同一项布局，日志按保存签名解释 |
| `context_thread_env_t` | TLS 唯一引用的 64 位对象，持有 HOST/GUEST 系统槽、两端环境及本次 GUEST 来源有效组 |
| `context_guest_save/import` | 系统来源直接保存到环境 GUEST 槽，HOST 恢复后直接导入同一 Uc，不经过 CPU 值副本 |
| `uc_win_x86_context_get/set` | 直接转换同一 Uc 与本 ABI 的 SDK 对象；Get/Set 的参数处理沿原系统边界，不安装线程现场 |
| `runtime_cpu_state_t`、`uc_win_x86_state_get/set`、`context_cpu_read/write` | 删除类型、全量中转接口及全部消费者；上下文保存归 TLS 环境，普通观察读所需 Uc 寄存器 |
| `wow64_context_prepare` | 保留实际 SDK 初始化边界，明确系统容量及返回定位地址，不假定缓冲起点就是 CONTEXT |
| 内存、VM、CAS 及现场系统操作入口 | 只保留有实际 PE32 调用者的固定原型；结果、错误和资源责任归原模块 |
| `common_shared_alloc/free` | 服务实际跨 ABI 取得归还的对象；地址范围由系统分配参数约束，容量和字段按 PE32 布局解释 |
| 独立 WoW64 导出/定义结构、`wow64_call_prepare` | 删除，原类型和主线已覆盖，不能因 ABI 不同复制调用层 |
| `wow64_init`、独立异常初始化总入口、调试字段读写服务 | 删除，初始化与转换归实际 context/exception/thread 消费者 |
| ABI 层 GUEST 现场、独立模式值、HOST64 槽及执行层 | 删除，分别已有同一 Uc、实际 CS、唯一 HOST 槽和真实调用帧 |

模式及来源现场由同一 Uc 和 context 的实时保存恢复处理；系统 callback 按 64 位 handler 接入，WoW64 AMD64 不增加未处理异常注册；共享对象、归档及日志依赖按第 5 节的分配释放配对和原生系统入口实施。具体行为及协作由以上所属模块承担。

固定 Wine 的 CS/SS 恢复补丁按第 4.4 节接入。上述内容定义本次设计及实施责任，不表示代码已经完成或实际路径已经运行；实际结果以第 13 节所列环境及功能回归为准。

## 12. 模块归属与实施顺序

| 内容 | 所属模块及构建责任 |
|---|---|
| ABI 不一致的固定调用入口 | `runtime/wow64/`，只处理具体原型的调用边界 |
| HOST/GUEST 线程现场与环境 | context/thread/exception 保持原所有者；TLS 64 位环境唯一持有两端槽及环境，同一 Uc 与 SDK 直接转换 |
| 原生系统操作、异常及访存实现 | 直接采用相应 x64 实现，按 PE32 承载和实际调用点修改后编译 AMD64 OBJ |
| 共享分配 | common 交付同 ABI 实现；原模块持有对象，迁移同类对象的全部取得归还调用 |
| 归档、trace 及诊断 | 原归档和 trace 所有者维护资源及格式化，AMD64 实现连接原生文件、计时和终止入口 |
| AMD64 NT 地址及服务号索引、签名、call | 复用原 x64 NT 主线，PE32 持有必要元数据和唯一 call 状态；x86 范围不变 |
| AMD64 NT handler | 直接采用现有 x64 NT handler，修改入口绑定及实际共享数据访问 |
| 高地址访问、原子、region 和缓存 | memory 原有完成与回收边界 |
| 动态模式及公开 CPU/context 接口 | Unicorn 集成，不增加逻辑 CPU 副本 |
| COFF 转换、符号及展开登记 | 随上述功能维护构建规则，连接实际 AMD64 编译器依赖，不建立运行期通用调用框架 |
| 固定 Wine 原生恢复 | 平台补丁交付实际 CS/SS 返回语义，获取与构建脚本应用；后端沿原生系统入口使用 |

实施顺序为：

1. 按第 3、5、10 节整理实际进入和交接的来源保存、64 位 handler 的 callback 接入、共享对象取得归还及原生系统依赖。
2. 将确认后的类型、接口和时序纳入架构、context、execute、thread、exception、memory（含 uc_memory、access、atomic、region、cache）、API、handler、Python 及构建契约，再实施代码。
3. 接通 AMD64 OBJ、实际符号及编译器依赖、原生系统入口和展开登记；完成固定 Wine 原生恢复的 CS/SS 适配。
4. 删除通用 CPU 传输结构及其接口和消费者，接通 TLS 64 位环境的两端系统槽、同一 Uc 的实时模式变化及 SDK 直接转换；只有 HOST↔GUEST 保存和恢复线程现场，完成原生往返。
5. 完成停止继续、公开寄存器/context、真实 callback、首次线程接入及异常生产消费，使用第 10 节的实际系统边界。
6. 接通高地址取指、读写、原子及公开 UC 内存接口，保持 AMD64 局部异常返回、原保护恢复和缓存完成点。
7. 保留完整 x86 监控，接通 AMD64 NT 索引、签名、已有 NT handler 的必要同 ABI 依赖；完成共享对象跨端分配释放、原生归档和共用日志。
8. 在下节三个环境完成实际功能回归。

进程初始化先取得 PE32 common/trace 基础资源及共享地址上限，准备共享分配入口并发布 region 初表，再准备原生代码及展开登记；按实际消费者绑定 common/trace、memory 和归档的原生 NT 入口。原 `context_init` 取得原生现场入口及系统布局大小，调用 `context_env_prepare` 建立初始化线程的唯一 64 位环境及两槽，完成初始化线程配对后登记两种 ABI 的 NX 处理器。原 `runtime_exception_init` 在实际测量帧完成两种模式各自的断点测量；WoW64 AMD64 不增加未处理异常过滤器注册。原 `api_init` 初始化原生 NT 监控索引。所属功能初始化完成后，沿原流程建立 Uc 并允许样本执行。

后续线程的后端 `DLL_THREAD_ATTACH` 在原线程装载初始化边界调用 `context_env_prepare`，只取得本线程环境及系统存储，不采集执行现场、不建立身份配对或 Uc。进程级入口、系统容量和诊断资源在该线程初始化路径投入使用前由上述进程初始化交付，不在 VEH 中补建存储，也不以运行期 ready 字段分派。原生代码、函数表和 NT 元数据的期限覆盖实际消费者；线程槽和实例资源分别由原所有者回收。x86↔x64 的 ABI 交接不重复初始化或捕获线程上下文。

初始化的实际系统失败沿取得方已有异常边界处理，不把上述协作顺序实现成运行期预检、ready 字段或另一套执行状态机。首次真实线程接入沿第 10.4 节保存来源、建立 HOST 执行帧并导入同一 Uc；进入另一 CPU 模式不建立额外初始化协议。

## 13. 实际回归范围

分别在原生 Windows WoW64、固定修补 Wine 新 WoW64、原生 x64 后端运行。固定 Wine 以项目补丁和实际构建源码为依据，保留原 x64 后端的独立回归。

| 场景 | 实际观察的结果 |
|---|---|
| 同一 Uc 反复跨模式 | CS、译码及寻址随实际转移改变，寄存器和样本调用关系连续 |
| ABI 一致的调用链 | AMD64 helper、handler 与系统 API 直接调用，不绕回 PE32 适配入口 |
| ABI 不一致的调用边界 | 参数、对齐、返回值和寄存器责任符合实际原型，本端调用沿本次真实调用帧返回 |
| 两套上下文与 TLS 系统槽 | 只有 HOST↔GUEST 保存恢复线程现场；普通函数、helper、handler 及 x86↔x64 ABI 调用不写两端保存槽 |
| 首次 NX 的来源期限 | 两槽在原线程初始化时准备，VEH 无分配地保存实际 SDK 来源；进入 HOST 后直接导入同一 Uc |
| 原生恢复与目标 CS | 涉及 x64 的恢复进入原生 64 位 NtContinue；AMD64 GUEST 和 x86 HOST 分别按目标 CS 续行，不按目标子模式改走 x86 NtContinue |
| HOST 实际续行 | GUEST 使用原生高寄存器后，恢复 HOST 自己的系统续行值，HOST 的后续普通 Windows 调用正常 |
| 双 TEB 视图 | 各按实际字段宽度保存、安装和仿真改道；GUEST 看到自己的栈边界、错误值及 x86 SEH，系统 TLS 根保持系统管理 |
| 停止继续与 Unicorn context | 两种模式、callback 和展开中停止后恢复同一逻辑 CPU |
| 完整寄存器与 x87 | GPR、XMM/YMM 高寄存器及 x87 在实际原生往返后保留所需值；x86 部分输入不覆盖缺席高位 |
| R12–R15 与后端定位 | 样本可自由使用这些寄存器，原生交回仍由 TLS 定位同一 Uc |
| 高地址访存与原子 | 无地址截断，保留跨页、向量、16 字节 CAS、hook 及实际故障语义 |
| 连续区间与视图有效期 | 同语义跨页保留原宽度及 hook 范围；语义变化才分段，hook 重试与原生往返后的后续访问使用当前区间 |
| 两种模式调用、callback 和 NX | 系统 callback 使用 64 位系统调用 handler 及 AMD64 实际回调原型，原调用帧、参数和返回关系连续，受管入口交回同一 Uc |
| 普通 NT 调用和直接 syscall | 按当前 CS 选择对应 NT 索引及 handler；无 handler、未覆盖或无签名均沿原路径正常执行，x86/AMD64 行为一致 |
| 两种模式的相同 EAX 编号 | 不跨 ABI 串用服务号索引、handler 或签名 |
| 监控范围 | WoW64 的 AMD64 仅初始化已有 ntdll 的 NT 项，不登记其他 64 位 DLL 装卸或通用导出监控 |
| 异常投递及既有通知 | WoW64 AMD64 运行原生投递、断点及 NX 路径；既有 x86 和原生 x64 后端保持原未处理通知，WoW64 AMD64 不新增该注册 |
| 共享对象跨 ABI 取得归还 | 同类对象两端使用同一低地址 VM 分配及释放配对，保持 PE32 字段、原所有权和消费者期限 |
| 高地址 GUEST 中的归档及日志 | AMD64 实际帧直接调用原生 NT 入口，完整源地址、UTF-8 输出、归档内容及资源收尾保持原语义 |
| 原 context 输入与 ABI 调用 | 首次 NX 和反复原生往返沿既有 context 保存与消费；普通 ABI 调用不采集、导入或安装线程上下文 |
| Suspend/Get/Set/Resume | 延续原线程控制契约，保留 Uc 修改与实际调试组 |
| 公开 UC 内存接口 | 高地址复制的实际失败在 AMD64 局部边界返回原 UC 结果，保护恢复、已完成前缀、映射及关闭保持原完成点 |
| x86 及原生 x64 后端 | 保留原有完整 API/syscall、反调试、时间、硬件、WMI/DXGI、传感器及日志能力 |
| WoW64 的 AMD64 NT 监控 | 复用已有 x64 NT handler 的干预及签名日志，不扩展到其他 64 位 DLL handler |

本表定义实施后的功能回归，不表示本轮已经实施或运行这些场景。本轮只有设计文档变更。

## 14. 依据和后续归档

- [文档入口](README.md)、[架构](architecture.md)：已有模块、执行要素及状态所有权。
- [context](modules/L2-runtime/context.md)、[execute](modules/L2-runtime/execute.md)、[thread](modules/L2-runtime/thread.md)、[exception](modules/L2-runtime/exception.md)：HOST/GUEST 交接、SDK 现场与有效组合并、公开执行、线程生命周期及异常边界；通用 CPU 中转按本文删除。
- [API](modules/L2-runtime/api.md)、[handler](modules/L2-runtime/handler/handler.md)：登记、目标签名、统一调用与日志、业务处理责任。
- [memory](modules/L2-runtime/memory/memory.md)、[region](modules/L2-runtime/memory/region.md)：真实分配、权限完成、执行归属及发布回收。
- [uc_memory](modules/L2-runtime/memory/uc_memory.md)、[access](modules/L2-runtime/memory/access.md)、[atomic](modules/L2-runtime/memory/atomic.md)、[cache](modules/L2-runtime/memory/cache.md)：连续区间查询、TLB 交付、实际访问、公开 UC 内存、原子及代码变更同步。
- [Python 接口](python.md)、[构建与运行](guide.md)：当前脚本使用方式、固定位数范围及实际构建入口；动态模式与 AMD64 OBJ 承载按本文迁移。
- [WoW64 系统参考](windows/wow64.md)、[平台与版本](windows.md#平台与版本依据)：系统转换、实际调用帧及第 4.3 节版本观察的适用范围。
- [Wine 补丁](../patches/wine-wow64-context.patch)、[Wine 构建](../scripts/build-wine.sh)：固定平台的源码与构建入口。
- Git `0c643ff:src/backend_del/`、`0c643ff:scripts/pack-native-object.ps1`：第 4.4 节限定的局部寻址、调用、SEH 与 COFF 操作参考；不作为当前执行模型的依据。
- Git `4a3e760:patches/wine-amd64-continue-segments.patch` 及删除提交 `5c3fbcb`：固定 Wine 原生 CONTEXT 的 CS/SS 返回适配参考；当前实施按实际源码接入。
- [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[XSTATE 定位](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)、[动态函数表](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)：实际 ABI、系统扩展现场及展开接口依据。

通过审阅的完整声明和流程最终纳入各所属模块；本文不长期与模块契约并列维护另一套权威定义。
