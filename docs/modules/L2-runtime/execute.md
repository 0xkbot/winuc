# 执行交接、停止与线程资源

本文定义目标设计契约：每个真实线程唯一 Uc 的执行入口、HOST/GUEST 切换、NX、停止继续及资源回收。Python 方法见 [Python 接口](../../python.md)，寄存器与 Windows CONTEXT 布局见 [context](context/context.md)。

## 类型与接口

### 执行与资源公共声明

```c
/* 本线程在 HOST 中准备已有 uc 的执行资源，调用时不持项目锁，也不在 VEH 中。
 * uc 仅本次借用；取得自有样本栈及必要线程资源，写入唯一 Uc 槽并登记身份。
 * 不接收映像路径、RVA、init 或 loader 输出，不运行目标入口、TLS 或 DllMain。
 * 首次真实线程 NX 直接使用 runtime 的线程接入路径，不调用最高层 loader 构造。
 * 自有栈分配失败返回 UC_ERR_NOMEM；其它不可继续的实际内部资源失败沿 common 处理。
 * 已取得资源归 Uc 或线程的既有所有者，调用方通过公开关闭路径回收。 */
uc_err runtime_init(uc_engine * __ptr64 uc);
/* 当前线程 HOST 执行段；仅借用 uc，建立并结束本次实际 HOST 续行。
 * 同步运行，可等待Windows；退出结果由原UC执行核心消费，不回收在途GUEST帧。
 * 内层实际退出将本次原生目标、系统门或hook未消费的UC故障交给本HOST循环，
 * 按实际分支直接处理，不转成请求队列；只运行本线程唯一Uc。 */
void runtime_execute(uc_engine * __ptr64 uc);
/* 本线程 HOST，在原引擎 reset 后写接管 CPU 初态；借用 uc，不调用样本。
 * 只完成本次初态写入，不建立可恢复的 CPU 副本或其它线程的执行绑定。 */
void runtime_cpu_init(uc_engine * __ptr64 uc);
/* 当前执行线程的内层退出点；借用 uc，只请求结束当前内层。
 * 无等待或资源转移；退出后的交接及结果由本线程外层执行边界消费。 */
void runtime_exit_request(uc_engine * __ptr64 uc);
/* 所属线程 HOST；调用方已保证 Windows/其它线程不再使用该实例资源。
 * 同步释放本实例拥有的资源，不执行 guest 或取消 Windows 调用；具体关闭顺序见实例关闭。
 * 返回实际uc_err，非OK保留实例；成功后原UC销毁调用方结束uc的生命周期。
 * 直接调用各资源所属实现回收：撤线程/缓存登记，释放pending、门代码、脚本reservation
 * 和本实例取得的样本栈。首次NX的HOST栈归thread TLS，不并入Uc栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
uc_err runtime_close(uc_engine * __ptr64 uc);
```

### 进程期样本映像事实

```c
/* loader 在 PE 成功装载后唯一写入；handler 与 loader 直接借用同一份事实，
 * 不复制模块或路径。进程期有效，runtime 实例及线程资源关闭不清除存活映像。 */
extern gaddr_t runtime_image_module;
extern const wchar_t * __ptr64 runtime_image_path;
```

### Unicorn CPU 数据接口

架构集成只向本段接口提供和消费已有CPU数据；具体实现行为归补丁页。

```c
/* HOST/GUEST 当前调用帧、无项目锁、非 VEH；按统一内部接口普通访问已建立 CPU。
 * uc/state 仅本次借用，不执行 Uc、guest 或 hook，不切线程上下文，无分配或等待协议。
 * 跨线程访问由样本维持目标CPU同步及有效期，后端不预检或补同步。
 * CPU传输值：gpr/pc/eflags来自同一Uc；fx为FXSAVE的ST/XMM及控制状态，
 * FIP/FDP按实际CS解释；ymmh仅传递已有AVX上半部，segment[6]提供选择子和展开缓存。
 * get填写调用帧对象；set安装逻辑寄存器、段缓存及译码标志，均不安装硬件现场。
 * 不为返回日志或跨线程数据访问扩大现场采集。 */
void uc_win_x86_state_get(uc_engine * __ptr64 uc, runtime_cpu_state_t * __ptr64 state);
void uc_win_x86_state_set(uc_engine * __ptr64 uc, const runtime_cpu_state_t * __ptr64 state);

```

```c
/* runtime.h 的架构集成接口；hardware_query_cpuid 借用本线程唯一 Uc 调用。
 * 此入口在本线程当前的 HOST 或 GUEST 上下文中只读已建立的型号数据。
 * 调用时不持有项目锁，也不在 VEH 中执行；
 * 不运行CPU、guest或用户hook，也不切换ABI或HOST/GUEST。
 * leaf/sub来自本次CPU指令或处理器查询；regs为调用方四槽，依次写EAX/EBX/ECX/EDX，
 * 只交付型号原始结果，不应用画像。 */
void uc_win_x86_cpuid(uc_engine * __ptr64 uc, unsigned leaf, unsigned sub,
    unsigned * __ptr64 regs);

```

### UC 执行核心内部声明

```c
/* Unicorn 私有执行核心：所属 Uc 的本线程、HOST 入场，无项目锁、非 VEH。
 * uc 仅借用；begin/until 是本次执行地址，timeout 为微秒，count 为原 UC 指令限制。
 * 同步执行并可能等待原生调用、callback 或本轮计时线程；正常返回沿原 UC 收尾。
 * 返回原 uc_err；不转移 Uc 所有权，停止后的 CPU 和在途 GUEST 帧仍由实例保留。 */
uc_err uc_emu_start_internal(uc_engine * __ptr64 uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count);
```

## 源文件、类型与接口

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h) | [src/backend/runtime/execute.c](../../../src/backend/runtime/execute.c) | `runtime_init/execute/close`；准备与执行同一 Uc 的资源，不包含映像和策略编排 |
| [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h) | [src/backend/runtime/execute.c](../../../src/backend/runtime/execute.c) | 资源准备与执行循环内部声明；连接 context、memory 和 call |

[执行主线](#函数控制流交接图) · [环境与现场](context/context.md#环境切换) · [异常与返回](#公开执行与返回) · [类型、线程与回收](thread.md#线程状态与交接接口)

## 唯一环境切换契约

按[核心概念](../../../AGENTS.md#核心概念真实线程上下文与-abi)，每个真实线程只有一个 Uc 和 HOST/GUEST 两套真实线程上下文，直接由 TLS 定位。ABI、异常环境、独立栈及 TLS/FLS 都属于各自上下文；其内部 ABI 切换或异常处理不形成额外上下文。

| 边界 | 执行内容 | 交接规则 |
|---|---|---|
| HOST | Unicorn 与 Python hooks 的实际执行 | 切出前捕获本次 HOST 续行 |
| GUEST | Windows API、handler、实际辅助指令、异常处理 | 受管取指经 NX 交回 HOST；普通返回使用同一环境切换 |
| 同一端内部 | 初始化、日志、访存及 ABI 调用 | 位数切换只在本端线程上下文内完成；不包住跨 HOST/GUEST 往返 |
| 跨 HOST/GUEST | 来源环境保存、目标环境安装、现场恢复 | 只经 `context_transfer`，两端处于相同 ABI 状态；恢复目标端 PC/SP、独立栈和环境后直接继续 |

x64 GUEST 返回 x86 HOST 时，先在 GUEST 内完成 x64 → x86，再切换 GUEST32 → HOST32。线程上下文切换与位数切换不合并，完整职责及顺序见 [context](context/context.md#位数切换与线程上下文切换)。

位数切换到达新位数的续行即已完成；目标函数随后按该位数正常调用，返回后不自动切回。切换不以一次函数调用为单位，完整完成边界见 [context](context/context.md#位数切换的完成边界)。

```mermaid
flowchart LR
    H["HOST 内部正常调用<br/>Unicorn、hook、自有数据操作"] -->|同一环境切换：保存来源，安装目标现场与环境| G["GUEST 内部正常调用<br/>Windows、handler、访存、异常处理"]
    G -->|同一环境切换：保存来源，恢复已捕获的 HOST 续行| H
    TLS["本真实线程 HOST 后端 TLS<br/>唯一 Uc 引用及配对环境<br/>GUEST 只借用定位地址"] -.-> H
    TLS -.-> G
    TLS -.-> U["唯一 Uc<br/>逻辑 CPU；日志状态归 call TLS"]
```

## 执行入口与宿主续行

| 执行入口 | 约束 |
|---|---|
| 用户 hook | 不支持直接/间接 emu_start、run，或同线程启动另一 Uc；等待 hook 及本次执行调用返回 |
| hook 内 emu_stop | 只是停止请求，不产生重入入口；不增加预检、拒绝码或外层执行保存恢复 |
| Windows 真实 callback | Windows 调用受管代码时，按相同 ABI 切回 HOST 并使用同一 Uc 仿真；回调离开受管代码后，恢复 GUEST 并继续原 Windows 调用帧 |
| 原生交接 | 沿同一循环继续，不重新初始化执行限制 |
| 调度 | 只控制当前 Uc；其它线程交 Windows，样本/脚本负责同步，显式 Suspend/Resume 保持原行为 |

上层已准备的普通函数调用与 `uc_emu_start` 共用该执行核心；begin/until/count/timeout、hook 异常及 uc_err 沿原 UC 契约。

### 执行边界

| 所处位置 / 结果 | 保留与处理 |
|---|---|
| 分析停止 | 保留 Uc CPU、TLS Uc 引用、GUEST 环境及真实在途栈。本次 HOST 调用返回前结束局部续行的地址借用，见[HOST 续行定位](context/context.md#host-续行定位) |
| 原生调用阻塞 | 保留停止请求，待控制返回后端再消费；不捕获任意 HOST/JIT 暂停点作为 guest CPU |
| 继续执行 | 从当前 CPU 与栈继续；普通 ret、分派及展开交 Windows |
| 公开返回 | 沿原 UC 流程收尾，并等待本轮实际启动的计时线程结束 |
| 禁止附加动作 | 不取消 callback、不发起 RtlUnwind、不运行额外 finally、不另设跨线程停止集合 |

### 内层退出与普通型号查询

内层退出由runtime_execute的实际返回分支消费；型号查询在当前HOST/GUEST普通调用中读取已有Uc数据。完整输入和消费者约束见本页相应C原型。

### 函数控制流交接图

图按设计职责给出函数边界。环境切换恢复目标现场后，箭头从目标真实调用流程继续；函数正常返回与 CONTEXT 安装分别标明。各图中的“runtime_execute 内部循环”表示 runtime_execute 持有的执行循环职责，不声明另一套执行入口。下图从已有 HOST 执行帧开始；新真实线程首次受管 NX 时如何建立该帧，见[首次线程接入](thread.md#首次线程接入与资源回收)。图中的每次跨端箭头都要求 ABI 相同：例如 GUEST x64 交回 HOST x86，须先在 GUEST 栈和环境中切回 x86，再恢复 HOST 的独立栈和现场。

#### 执行调用与内层退出

```mermaid
flowchart TD
    ENTRY["uc_emu_start"] --> CORE["uc_emu_start_internal<br/>原 UC 参数、停止条件、计时线程"]
    CORE --> EXEC["HOST：runtime_execute(uc)<br/>使用 TLS 中本线程唯一 Uc"]
    EXEC --> VM["Unicorn 内层执行、用户 hooks"]
    VM --> REASON{"实际退出原因"}
    REASON -->|原生目标 / 系统门| INPUT["HOST：按本次 ABI 准备目标 CONTEXT<br/>调用准备、系统门参数适配、日志均为本端普通函数"]
    REASON -->|hook 未消费的仿真故障| FAULT["HOST：转换实际故障事实<br/>准备 Windows 记录与 GUEST 投递现场"]
    INPUT --> SWITCH["context_transfer：相同 ABI 下 HOST → GUEST"]
    FAULT --> SWITCH
    SWITCH --> GUEST["GUEST：真实目标函数 / 系统门 / 异常投递<br/>沿本端真实调用帧执行"]
    GUEST -->|执行受管代码，含 callback / 返回样本| BACK["受管 NX 保留 Windows 已捕获现场<br/>落点先在 GUEST 到达 HOST ABI，再同 ABI 交回"]
    BACK --> IMPORT["HOST：导入同一 Uc<br/>仅匹配真实返回时由 call_return 消费日志"]
    IMPORT -->|继续执行| VM
    GUEST -->|正常返回调用方| CALLER["GUEST 实际调用方取得必要来源现场<br/>同一次 GUEST → HOST 切换"]
    GUEST -->|系统到达未处理异常回调| UNHANDLED["runtime_unhandled_exception<br/>借用系统记录与故障现场<br/>同一次 GUEST → HOST 切换"]
    UNHANDLED --> NOTICE["HOST：合入故障现场、记录通知<br/>原 UC 错误通道取得 UC_ERR_EXCEPTION"]
    NOTICE --> RETURN
    CALLER --> RESULT["HOST：合入来源现场<br/>沿原调用分支消费结果"]
    RESULT --> RETURN
    REASON -->|原 UC 停止| RETURN["结束本次 HOST 续行借用，保留 TLS Uc<br/>原 UC 收尾并等待计时线程结束，返回 uc_err"]
```

CPU、访存与系统门事件分别按所属契约生产事实；循环只消费实际结果，不把不同业务建立为不同切换协议。正常返回与系统异常处理后的结果消费见[公开执行与返回](#公开执行与返回)。

#### 真实 callback 与域内函数调用

```mermaid
flowchart TD
    API["GUEST：真实 Windows API / handler"] -->|Windows 调用受管 callback| NX["NX 捕获实际 CONTEXT<br/>在 GUEST 完成所需 ABI 切换，再同 ABI 交回 HOST"]
    NX --> CPU["HOST：导入 Uc，仿真 callback"]
    CPU -->|callback 离开受管代码| RETURN["准备 GUEST 续行与实际系统 CONTEXT<br/>相同 ABI 下切回 GUEST，再沿本端普通流程继续"]
    RETURN --> API
```

普通数据处理、CPUID、region 发布和归档留在本次上下文，内部使用统一 64 位布局，外部调用按真实原型执行，不建立函数编号、参数包或 HOST 服务。callback 返回沿原 Windows 调用帧继续；切换不传函数编号、业务包或完成标记，不增加 leave/post/abandon 协议。

## 内部控制入口

这些内部入口由本线程在 VEH 外调用，调用时不持项目锁，不增加公开导出。runtime 不解释路径、映像类型或初始化阶段，也不调用上层 loader；普通函数启动所需现场由上层准备后进入同一执行核心。

## 公开执行与返回

### 真实调用返回与异常

```mermaid
flowchart TD
    CALL["GUEST：真实调用方调用目标"] --> TARGET["样本 / Windows API"]
    TARGET -->|正常返回| NORMAL["真实返回位置<br/>取得仍需写回 Uc 的结果现场"]
    NORMAL --> SWITCH["同一次 GUEST → HOST 切换<br/>恢复本次 HOST 续行"]
    SWITCH --> HOST["HOST：合入必要现场，沿原调用继续"]
    TARGET -->|异常| SYSTEM["Windows/Wine 分派<br/>样本处理器、搜索及实际展开"]
    SYSTEM -->|处理成功| TARGET
    SYSTEM -->|到达已登记的系统未处理回调| EXCEPT["runtime_unhandled_exception<br/>借用系统异常记录与故障 CONTEXT"]
    EXCEPT --> ERROR["同一次 GUEST → HOST 切换<br/>合入故障现场，写现有线程日志"]
    ERROR --> UC["原 UC 收尾 → UC_ERR_EXCEPTION<br/>Python 获知、记录或尝试介入"]
    SYSTEM -->|未进入通知回调而实际终止| TERM["Windows/Wine 原终止流程"]
```

| 真实执行位置 | WinUc 必要动作 | 完成边界 |
|---|---|---|
| 目标正常返回 | 在普通 helper 覆盖前取得所需来源现场，按 [context](context/context_state.md#guest-交回现场)合入同一 Uc | 真实 ABI 返回，不设置完成 PC 或伪造返回位置 |
| 样本或系统处理成功 | 继续仿真实际恢复位置；受管处理器及 finally 经 NX 执行 | 不产生 UC 错误通知，不另设修复标记 |
| 搜索、处理或展开期间停止 | 保留当前 CPU、GUEST 栈和 pending 日志 | 不跳过实际处理器、不提前认定调用结束 |
| 系统未处理异常回调 | 消费系统交付的记录及故障 CONTEXT，经既有切换恢复仍有效的 HOST 续行 | 原 UC 错误通道返回 UC_ERR_EXCEPTION，详见 [未处理异常通知](exception.md#未处理异常通知) |
| Python 获得异常通知 | 可读取 Uc 现场、记录或尝试修改后继续 | 不承诺可靠恢复，不表示异常展开或 Windows 调用已经完成；pending 保留 |
| 系统实际终止 | 沿 Windows/Wine 原行为 | 不承诺返回 Python；不建立额外终止接管协议 |
| until / count / timeout / stop | 沿原 UC 执行控制 | 不将停止等同于函数返回或异常处理完成 |

| 结果与现场 | 约束 |
|---|---|
| 异常数据 | 系统 EXCEPTION_RECORD / CONTEXT 在本次交接中借用；公开返回前合入 Uc 并消费日志字段，不长期保留系统指针 |
| 现场范围 | 只消费系统已交付的有效组，见 [现场范围](context/context.md#现场范围)；不为通知补采无人使用的全量快照 |
| 异常帧 ABI | 使用实际 x86 SEH 链或 AMD64 展开帧；不伪造另一架构的展开链，见 [异常归属与执行边界](exception.md#异常归属与执行边界) |
| 通知日志 | 系统异常码、地址及实际参数沿 [现有线程日志](exception.md#未处理异常通知日志)输出；不新增 Python 异常对象或专用通道 |
| 禁止额外协议 | 不主动 RtlUnwind/RtlUnwindEx，不创建公共完成入口、完成 PC、异常包或回调收尾状态机；标准系统回调只承担必要交接 |

系统机制依据：[Windows 未处理异常与终止](../../windows.md#未处理异常与终止)、[SetUnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)。

### 事件处理

| 事件 | 保留的原有语义 |
|---|---|
| UC_HOOK_INSN_INVALID 返回已处理 / UC_HOOK_INTR 已被调用 | 原 Unicorn 消费语义 |
| 无效访存 hook 修复后 | 重新取得实际地址/权限并重试 |
| 未消费的非法指令、PROT / UNMAPPED | 先投递 Windows，不提前返回原指令或访存错误；见 [故障转换](exception.md#cpu-故障事实与记录转换) |
| 原生 API 异常、真实 callback | 沿 Windows 原分派；系统未处理通知不替代实际搜索与展开 |
| 到达系统未处理回调且本线程有分析调用消费 | 同一环境切换后返回 UC_ERR_EXCEPTION；原 Python 绑定呈现 UcError |
| 没有本线程分析调用消费，或系统实际终止 | 沿系统原未处理流程；普通 Uc 的原始错误返回不变 |
| count / until / timeout / stop | 原 UC 执行控制 |

### 实例状态

每个真实线程只有一个 Uc；资源由所属模块直接维护，资源身份使用 Uc，不建立统一实例或执行聚合对象。

以下成员直接加入既有 Unicorn `uc_struct`；它们是后端所需的实例成员，不定义另一份实例或执行对象。CPU 当前 SP 与即时环境栈边界继续由原 CPU 和线程环境持有，不以资源释放字段代替这些值。

```c
/* uc_struct 的 runtime 自有资源成员；runtime_init 或实际资源取得位置写入，
 * runtime_close 配对释放；借用 Windows 原 GUEST 栈时为 0。 */
gaddr_t win_stack_allocation_base;
```

`win_stack_allocation_base` 只回答分配归属和释放地址。首次真实线程接入取得的 HOST 栈由 [thread 模块 TLS](thread.md#线程状态与交接接口)直接持有，不写入这个 Uc 字段；Windows 原 GUEST 栈不由后端释放。

公开构造和首次受管线程在本线程唯一 Uc 建立、写入 runtime_thread_uc 后，调用 [runtime_thread_register](thread.md#线程身份索引)登记其对象身份及权威槽地址。停止、继续、真实 callback 与公开执行返回均不改变登记；实例销毁或线程回收先注销，再结束权威槽及 Uc 的有效期。

### 实例关闭

前提：资源已不再被 Windows 调用、callback 或其它线程使用，由脚本维持该生命周期；后端不增加预检或取消协议。

| 动作 | Uc 与自有资源 | 线程及 Windows 状态 |
|---|---|---|
| 停止 | 保留 Uc、当前 CPU、在途记录 | 保留 GUEST 栈；其它线程继续调度 |
| 继续同一次调用 | 当前 PC 与栈交给 emu_start | 不重放或取消 Windows 调用 |
| 新 RUN | 沿既定布置准备新调用 | 不完成、取消或展开旧调用；不能覆盖仍被使用的资源 |
| runtime_close 成功 | 清除 TLS Uc 及线程/缓存登记，释放自有实例栈、pending、门代码和脚本内存 | 线程日志与静态 TLS 表保留，线程环境仍按线程期限回收 |
| uc.close 失败 | 返回实际 uc_err；Python 抛 UcError | 不报告关闭成功 |
| Python close 成功 | 返回 None，对象随后不可执行 | 不运行 finally、不修复样本、不回滚对象或真实内存 |
| 自动资源释放 | 只处理自有资源 | 不执行样本或取消 Windows 操作 |
| DLL_THREAD_DETACH / 进程结束 | 线程自有资源 / 进程期后端资源分别按各自期限回收 | 不改变其它线程运行状态 |

```mermaid
flowchart TD
    CLOSE["runtime_close：所属线程 HOST"] --> INDEX["runtime_thread_unregister<br/>摘除本线程身份索引，锁外关闭自有身份句柄"]
    INDEX --> CACHE["runtime_cache_detach<br/>摘除缓存登记，撤销事件引用"]
    CACHE --> CALLS["直接释放 call_thread_state.pending<br/>清零 TLS 内联日志状态"]
    CALLS --> GATE["syscall_close<br/>释放本模块 TLS 门代码链"]
    GATE --> MEMORY["memory_script_close(uc)<br/>按 Uc 身份释放自有 reservation"]
    MEMORY --> OWN["runtime 释放该 Uc 实际取得的栈等资源<br/>清除唯一 Uc 引用及登记"]
    OWN --> THREAD["线程日志、配对环境、静态 TLS 视图<br/>继续按各自线程期限存活"]
```

## 相关实现文档

| 文档 | 完整主题 |
|---|---|
| [context](context/context.md) | HOST/GUEST、TEB、静态 TLS 与 NX |
| [thread.md](thread.md) | 唯一 Uc 定位、线程登记与回收 |
| [context.md](context/context.md) | CPU、CONTEXT、WoW64 与汇编安装 |
| [exception.md](exception.md) | 仿真故障转换、实际投递与未处理通知 |
| [syscall.md](api/syscall.md) | 门准备、服务号表与原生返回 |
| [cache](memory/cache.md) | 实际变更驱动的 TB/TLB 失效 |

## Unicorn 集成补丁

对应目标实现：[patches/unicorn-win-integration.patch](../../../patches/unicorn-win-integration.patch)。本页对应同一集成补丁，不增加实现源文件。

## 声明、实现与消费者

公共声明归 runtime.h，内部协作归 runtime_int.h；文件私有声明留在本实现文件。以下保留与本文件关联的完整声明。

## 原子 RMW

```c
/* 第三方 DisasContext 中本项目新增字段；其余未修改字段归 Unicorn。
 * 仅翻译本条指令期间有效，无共享运行时状态。 */
bool win_atomic_rmw; /* 原子操作生成点置位；insn_start清除；正常指令末尾消费 */
/* helper.h / mem_helper.c：只由managed原子指令在结果与flags写回后生成调用。
 * 有实际退出请求时保留quit_request的PC，否则设置next_eip；清除旧PC同步标记后直接退出。
 * 无项目锁，不重放指令，不恢复当前helper的GETPC。 */
void helper_win_atomic_retire(CPUX86State *env, target_ulong next_eip);
```
### Unicorn 集成层原子类型

这些类型属于集成补丁中的真实共享内存 RMW。operation 由当前指令选择，result 在本次指令调用栈上保存实际 CAS 观察值与待提交值；无独立长期 CPU 或页面状态，指令完成或异常退出后失效。

```c
typedef enum win_atomic_op {
    WIN_ATOMIC_CMPXCHG, /* 按原比较值执行一次 CAS；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_XCHG, /* 无条件交换；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_ADD, /* 实际宽度加法；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_AND, /* 按位与；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_OR, /* 按位或；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_XOR, /* 按位异或；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_SMIN, /* 有符号最小值；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_UMIN, /* 无符号最小值；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_SMAX, /* 有符号最大值；由当前指令选择，仅本次 RMW 使用。 */
    WIN_ATOMIC_UMAX, /* 无符号最大值；由当前指令选择，仅本次 RMW 使用。 */
} win_atomic_op_t;
typedef struct win_atomic_result {
    runtime_atomic_value_t old_value, new_value; /* 最终 CAS 提交产生；本条 hook、结果与 flags 写回消费，指令结束即失效。 */
} win_atomic_result_t;
```

### Unicorn 真实访存集成接口

这些私有接口由本次 TCG 真实访存或 RMW 路径调用；env、retaddr、MMU 参数及操作数由当前指令执行帧提供。invalid-memory hook、重试、写入失效及实际异常的消费边界沿前文，不对第三方普通实例改变内存模型。

```c
/* 本条访存的 HOST 执行帧调用，无项目锁；env/retaddr 借用，synced 为本次现场同步输出；返回是否实际调用 hook，回调可停止执行。 */
static bool win_memory_hook(CPUArchState *env, target_ulong address,
    unsigned size, int hook_index, uc_mem_type event, uint64_t value,
    uintptr_t retaddr, bool *synced);
/* 按 error 选择原 UC 无效访存 hook，返回脚本是否处理；不提前建立 Windows 异常记录。
 * 地址、宽度和值来自本次真实 UC 访问，synced 只在当前指令帧借用。 */
static bool win_memory_invalid(CPUArchState *env, target_ulong address,
    unsigned size, uint64_t value, uintptr_t retaddr,
    uc_err error, bool *synced);
/* hook 未处理后，先按 retaddr 同步本条样本 CPU，再以 error、真实故障片段地址
 * fault_address 和该 Uc 的本次样本 PC 填写 EXCEPTION_RECORD64；
 * 交 runtime_memory_fault 提交首轮投递并退出内层，不作为普通成功返回。
 * synced 决定是否还需由 retaddr 恢复本条现场，不保存故障包装或读取失败状态。hook 要求重试时重新读取其修改后的 CPU/地址/页面；
 * hook 请求停止时沿原 UC 停止分支返回，不投递旧故障记录。 */
static void win_memory_failure(CPUArchState *env,
    uintptr_t retaddr, uc_err error, uint64_t fault_address, bool synced);
/* 本次 invalid hook 处理、停止和未处理故障的实际消费点；可退出内层，不重置公开预算，不建立另一层执行。 */
static void win_memory_fault_retry(CPUArchState *env, target_ulong address,
    unsigned size, uint64_t value, uintptr_t retaddr,
    uc_err error, uint64_t fault_address, bool *synced);
/* 返回本 Uc 当前 TLB 项借用；oi/type 指定本次访问，hook 可能使旧项失效，借用不跨回调或重填。 */
static CPUTLBEntry *win_memory_access(CPUArchState *env, target_ulong address,
    unsigned size, TCGMemOpIdx oi, MMUAccessType type, uint64_t value,
    uintptr_t retaddr, bool *synced);
/* 按值比较完整 lo/hi，无锁、分配、状态修改或所有权转移。 */
static bool win_atomic_equal(runtime_atomic_value_t a, runtime_atomic_value_t b);
/* 按本条 size/op 转换值的字节序并按值返回，不读写真实 guest 内存。 */
static runtime_atomic_value_t win_atomic_endian(runtime_atomic_value_t value,
                                           unsigned size, MemOp op);
/* operation/old/compare/value 为本条计算输入，按实际宽度返回候选新值；不执行提交或发布长期状态。 */
static runtime_atomic_value_t win_atomic_new(win_atomic_op_t operation,
    runtime_atomic_value_t old, runtime_atomic_value_t compare,
    runtime_atomic_value_t value, unsigned size);
/* 消费本条地址、宽度、TLB 权限和对齐事实，决定实际 CAS 路径；不建立页副本或替代权限规则。 */
static bool win_atomic_direct_page(CPUArchState *env, target_ulong address,
                                   unsigned size);
/* 本指令提交前按真实页键失效相交 TB，沿 UC 页成员锁完成；不取后端叶锁、不触碰代码字节。 */
static void win_atomic_invalidate(CPUArchState *env, target_ulong address,
                                  unsigned size, uintptr_t retaddr);
/* 本次 HOST RMW 调用，无项目锁；compare/value 借用，observed 仅实际 CAS 正常完成后可消费，异常沿本章实际访问边界。 */
static bool win_atomic_cas(CPUArchState *env, target_ulong address,
    unsigned size, uintptr_t retaddr, const runtime_atomic_value_t *compare,
    const runtime_atomic_value_t *value, runtime_atomic_value_t *observed);
/* 当前指令 HOST 调用，无项目锁；按值返回最终提交的 old/new，hook 时序和停止沿本章；不回滚已提交结果。 */
static win_atomic_result_t win_atomic_memory(CPUArchState *env,
    target_ulong address, unsigned size, win_atomic_op_t operation,
    runtime_atomic_value_t compare, runtime_atomic_value_t value,
    TCGMemOpIdx oi, uintptr_t retaddr);
```

### 原子与访问退出的集成声明

这些内部入口由当前指令真实访存路径调用；地址、操作数与恢复点只在该次指令有效，16 字节 CAS 使用完整 Int128，结果、invalid hook 和异常退出沿本章 RMW/访存契约。

```c
/* 同一 Uc 的当前 HOST helper；必要时按 retaddr 恢复现场后退出内层，不返回本 helper，不释放调用方数据。 */
static void win_access_exit(struct uc_struct *uc, uintptr_t retaddr, bool synced);
/* 本条指令借用 env/retaddr，按完整 128 位比较及替换，返回真实观察旧值；未匹配也是完成，不拆成两次 CAS。 */
Int128 uc_win_atomic_cmpxchg16(CPUArchState *env, target_ulong address,
                              Int128 compare, Int128 value, uintptr_t retaddr);
```
### 代码页消费者的集成声明

此查询由实际访存写入与失效路径消费，读取引擎已有代码页成员关系，不建立独立代码页登记或字节镜像；线程与锁沿本章实际调用边界。

```c
/* uc 仅本次借用，page 为引擎实际页键；查询既有 PageDesc 成员，不分配、等待或建立页面记录。 */
bool uc_win_page_has_code(struct uc_struct *uc, uint64_t page);
```

### 页面与执行边界

Windows 提交、R/W、guard 与 region 逻辑 X 在原 UC 的 TLB 填充及实际访存故障路径消费。变更完成点使相关 TLB/TB 失效；不能只清 TLB 而继续复用已撤销资格的 TB。清除 TB 和解除直链使用已有 `PageDesc` 与 UC 失效流程，不在失效时重新读代码或查询权限。

接管实例的页键与失效范围保持完整 64 位宽度。范围迭代以本次实际处理的区间末端推进并在请求末端结束；最高地址页不能因页边界加法回绕到零后继续扫描整个地址空间。UC 内部缓存请求产生的范围也遵循同一失效契约，不作为样本参数拒绝。

接管实例的下一条指令起于另一页时结束本块；跨页的单条指令仍属本块，其两页保留实际取指语义。HOST 不为代码比较提前触碰页面，不消费 guest 的一次性 guard；guard、栈增长和不可访问故障继续走正常 GUEST 访问及 Windows 异常路径。

| 执行位置 / 动作 | 顺序与禁止事项 |
|---|---|
| 下一块查找或翻译前 | 先消费 until、已用尽的 count；本块指令上限受剩余 count 限制 |
| 直链入口 | 同样先消费停止与剩余预算 |
| 已停止 | 不探测下一指令页面，不触发其 guard 或访存异常 |
| CODE / BLOCK / 提交前 MEM 中修改 | 写入、改权、显式清缓存走同一变更路径 |
| hook 返回 | 消费实际失效；必要时退出旧 JIT 重取指，不再次查询页面或比较字节 |
| 原生指针修改代码 | 脚本调用 Windows 指令缓存刷新或 UC 原有缓存清除接口；不以旧指令长度或字节副本证明仍可执行 |
| 内部失效重试 | 沿既有计数器处理尚未完成指令 |

相同保护且代码未变不触发反复重译。实际停止、原生转移及故障先于内部重试消费；内部重试不返回脚本，不重建公开执行层、不重置 count／timeout，也不暂停和恢复样本线程。普通 Uc 保留既有 inline 优化。

**当前指令退出边界**：在 callback 调用栈中，通过 UC 既有的 TB 定位信息与 `tb_flush_count` 判断当前 TB 是否仍然有效；整体 flush 后不再从已撤销的索引查询当前 TB，直接退出旧执行并重取指。内部重试不重复消耗尚未完成指令的 count，BLOCK 前尚未计数与 CODE／提交前 MEM 已计数的时点分别处理；已完成结果写回的指令和已提交的原子操作不回退。

显式 PC 写入的 `skip_sync_pc_on_exit` 仅覆盖这一次退出，内部继续前结束其有效期，后续故障恢复实际现场。复用既有计数器、退出标记和 timer，不新增全局计数、控制模型或 hook 收尾协议。TB 缓冲区耗尽时仍通过原 UC 执行请求的既有退出分支返回 runtime 内部循环，再继续执行，不把它当作公开调用完成。

```c
/* hook 调用点直接读取原 uc_struct.tb_flush_count，不另包计数器读取接口。 */
/* flush_count 为 callback 前代次；counted 为本条未完成指令已经过 count hook。 */
/* 所属 HOST hook 返回边界；uc/jit_return 为当前执行输入，无项目锁，不取得对象；必要时退出旧 JIT 重取指。 */
void uc_win_hook_return(uc_engine * __ptr64 uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);
```

执行准备保留真实访存与停机语义：[Unicorn 集成补丁](../../../patches/unicorn-win-integration.patch) 保证写 hook 请求停止后不继续 store、实际访问失败立即退出；执行入口与访存使用同一份后端接口。

## 指令能力

**TSC：**接管实例上 `RDTSC` / `RDTSCP` 的计数取 [time_tsc](handler/time.md#时间接口)（`RDTSCP` 的 ECX 沿 Unicorn 原值）；Unicorn 2.1.4 允许对这两条指令注册 `UC_HOOK_INSN`（`qemu/target/i386/unicorn.c` 的指令 hook 白名单含 IN、OUT、SYSCALL、SYSENTER、CPUID、RDTSC、RDTSCP），注册时 hook 优先，与 CPUID 相同。

当前集成补丁将 BMI1 / BMI2 以外的全部 VEX 编码指令按非法指令处理，仿真执行不支持 AVX / AVX2 / FMA / F16C 等指令。hook 未处理时，后端按[事件处理](#事件处理)投递 `STATUS_ILLEGAL_INSTRUCTION`。CPUID 按 [hardware](handler/hardware/hardware.md#cpuid) 取宿主与型号可解码特性的交集，不报告这些特性；保留 YMM 现场不表示能够仿真执行这些指令。

原生 API 内部的 AVX 由真实 CPU 执行。x64 与 WoW64 x86 的现场交接按 [context 的 CONTEXT 访问](context/context_state.md#context-访问)保存、安装 YMM 上半部；执行故障按[事件处理](#事件处理)交给 Windows。

## x64 跳转缓冲区

QEMU 以 `sigsetjmp` / `siglongjmp` 从 helper 与译码器跳回执行循环或译码入口；全部调用点都在同一线程内跳回仍存活的帧：

| 调用 | 位置 | 缓冲区 |
|---|---|---|
| `sigsetjmp` | `cpu_exec`（`qemu/accel/tcg/cpu-exec.c`）、`uc_invalidate_tb`（`qemu/accel/tcg/translate-all.c`）、`disas_insn`（`qemu/target/i386/translate.c`） | 当前唯一执行调用的 UC 跳转缓冲，以及本次译码的 `DisasContext.jmpbuf`；不定义公开执行重入的多层缓冲索引 |
| `siglongjmp` | `cpu_loop_exit`（`qemu/accel/tcg/cpu-exec-common.c`）、`advance_pc` 指令超长（`qemu/target/i386/translate.c`） | 同上 |

执行循环从 helper/JIT 直接返回仍存活的捕获帧，不执行 Windows 逐帧展开。当前实现使用下述专用跳转，不依赖 CRT `longjmp` 的缓冲区验证或展开策略；JIT 帧不为该跳转建立系统展开信息。

x64 clang-cl 构建改用 `qemu/util/setjmp-wrapper-win32.asm` 中自有的 `uc_setjmp` / `uc_longjmp`，完全不经过 CRT。`qemu/include/sysemu/os-win32.h` 的 MSVC x64 分支将 `sigsetjmp(env, 0)` 定义为 `uc_setjmp(env)`，将 `siglongjmp(env, val)` 定义为 `uc_longjmp(env, val)`。该分支不重定义全局 `setjmp` / `longjmp`；`tests/unit/acutest.h` 等仍使用 CRT 版本。

clang-cl 下，`uc_setjmp` 声明带有 `__attribute__((returns_twice))`，使编译器按 setjmp 处理调用点的寄存器分配。MSVC cl 没有等效属性，只对名为 `setjmp` / `_setjmp` 的函数作此处理。因此，本项目构建入口限定使用 clang-cl，不支持 cl 构建，见根目录 `CMakeLists.txt`。x86 与 MinGW 分支保持原实现。

```c
/* qemu/include/sysemu/os-win32.h 的 x64 clang-cl 分支；
 * 实现为 qemu/util/setjmp-wrapper-win32.asm，使用 Windows x64 C ABI。
 * 本线程 HOST、无项目锁、非 VEH；env 借用既有 SDK jmp_buf，
 * 捕获帧存活期间有效，不分配、不阻塞、不转移资源所有权。 */
int __cdecl uc_setjmp(jmp_buf env) __attribute__((returns_twice));
/* env 为本线程仍存活捕获帧的缓冲；恢复该帧并使 setjmp 返回 value，
 * value=0 时改为 1，不沿本次 longjmp 调用返回，不执行中间帧终结处理。
 * 不安装 HOST/GUEST 环境，不增加合法性预检或失败返回协议。 */
__declspec(noreturn) void __cdecl uc_longjmp(jmp_buf env, int value);
```

`sigjmp_buf` 仍为 `jmp_buf`，自有汇编使用 `_JUMP_BUFFER` 的 256 字节存储，实际保存和恢复项如下：

| 偏移 | 内容 | `uc_setjmp` | `uc_longjmp` |
|---|---|---|---|
| 0x00（原 Frame） | 影子栈指针 SSP | `rdsspq`；影子栈未启用时 `rdsspq` 为 NOP，存 0 | 当前 SSP 非 0 时以 `incsspq`（每次至多 255 项）弹出到保存值；为 0 时跳过 |
| 0x08–0x48 | rbx、rsp（调用方 rsp + 8）、rbp、rsi、rdi、r12–r15 | 保存 | 恢复 |
| 0x50 | rip（返回地址） | 保存 | 最后跳转 |
| 0x58 / 0x5C | MXCSR / x87 控制字 | `stmxcsr` / `fnstcw` | `ldmxcsr`；`fnclex` 后 `fldcw` |
| 0x60–0xF0 | xmm6–xmm15 | 保存 | 恢复 |
| 返回值 | — | 0 | `val`，为 0 时改为 1 |

跳转不执行中间帧的终结处理，也不经展开；调用点之间只有 QEMU C 帧与 JIT 帧，不依赖展开。影子栈处理只在进程启用 CET 用户态影子栈时生效；接管实例要求承载进程满足[平台约束](exception.md#平台约束)，不增加初始化预检，也不承诺在影子栈进程中完成交接或返回 Python。

## 辅助访问的CPU输入读取

本入口仅为[本次辅助访问](context/context_probe.md#辅助指令输入与接口)提供同一 Uc 已有的 SP、flags 和实际 ABI；各输出由实际调用帧持有，不组成另一份 CPU 或线程状态。

```c
/* 本承载线程 HOST，无项目锁、非 VEH。
 * 只读取当前 SP/flags/ABI，不补采全量 CPU 或 Windows CONTEXT。 */
void uc_win_x86_probe_cpu(uc_engine * __ptr64 uc, gaddr_t * __ptr64 sp,
    uint32_t * __ptr64 eflags, bool * __ptr64 code64);
```

## WoW64 CPU 与混合执行

| 输入 / 状态 | 使用规则 |
|---|---|
| 创建模式 | 只决定初始调用 ABI；普通 `uc_open` 保留上游行为 |
| 当前执行模式 | 同一 Uc CPU 的 CS 描述符及架构标志决定；WoW64 x86 初态为 IA-32e compatibility mode |
| 远跳转、远调用、远返回、IRET | 使用 Unicorn 原架构语义，不创建第二 Uc、不重置执行限制 |
| 寄存器与段缓存 | CPU 为权威所有者；交接使用下列完整传输格式，compatibility mode 也保留不可直接寻址的扩展寄存器 |
| Windows CONTEXT 未表示的寄存器组 | 转换先读取当前 Uc 状态，再按 [CONTEXT 合入规则](context/context_state.md#guest-交回现场)合入 Windows 已提供的有效组；不能仅因实例以 32 位模式创建就清零其余寄存器 |
| 传输对象 | 仅供本次交接，不成为长期 CPU 镜像 |

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`struct runtime_cpu_segment`、`struct runtime_cpu_state`）。

完整传输类型见 [CPU 现场与平台类型](context/context_state.md#cpu-现场与平台类型)，CPU 导入与导出原型见[本页的 CPU 数据接口](#unicorn-cpu-数据接口)。



### 平台初态数据

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`struct runtime_x86_platform`）。

完整类型与初态采集接口见 [context_state](context/context_state.md#类型与接口)。

完整平台初态及其段描述符用于后端平台初始化和 CPU attach。后续现场捕获按本次 Windows CONTEXT 的有效组读取实际选择子及描述符；TEB 字段访问只取得当前线程所需的真实 TEB 地址，不重新采集平台段初态，也不新增线程期地址副本。Unicorn 为本实例取得用户段描述符存储，CPU 释放时归还；真实 Windows GDT 与 TEB 仍由系统持有。公开段寄存器写入按当前 GDTR/LDT 的实际描述符更新段缓存，描述符观察读取不需要活动执行帧。失效的描述符、权限或实际读取失败按 UC 寄存器接口返回异常错误，不改变 CPU。

接管实例及其 `uc_context` 的寄存器接口支持完整 x86-64 寄存器集合，同时保留 UC 同名 32/16/8 位别名、batch 与 context 读写。context 保存、恢复直接使用 Unicorn CPU 映像，包含段缓存与当前模式；context 的内部访问能力随 context 自身存活，不借用源 Uc 的生命周期。

`emu_start(begin, ...)` 将完整 begin 写入当前 CPU，停止后在 64 位代码中继续执行时不截断 PC。`uc_query` / `ctl_get_mode` 仍报告创建模式，当前译码方式由 CPU 架构状态表达。

### 自有段描述符表与 context

| 对象 / 操作 | 自有表、地址与生命周期 |
|---|---|
| 接管 Uc | 取得并释放用户段描述符表 |
| 保存的 CPU context | 持有表字节副本；归属位在 context 模式元数据中，内容不保存 context 缓冲区裸指针 |
| `context_reg_*` | 按当前 context 地址定位副本；不借用原 Uc，bytes/pickle 搬移及原 Uc 结束后仍可读写 |
| 恢复到接管 Uc | GDTR 指向目标 Uc 自有表 |
| 样本外部 GDTR/LDT | 只保存 guest 地址，不复制外部内存或接管其生命周期 |
| 普通 Uc 导入 WinUc 自有 GDT | 架构导入只复制固定 CPU 区，取得目标自有表并重定位 GDTR；后续 restore 导入，关闭时释放 |
| 普通 Uc 导入的能力边界 | 不启用 Windows 接管、访存或 hooks，不将表映射进普通虚拟内存 |
| 普通 Uc 的 `context_size/save` | 保留 CPU-only 路径和已分配容量；GDTR 按普通模型只存地址；纯普通 Uc 恢复走原 generic 路径 |
| WinUc 导入 CPU-only context | 保留 attach 确定的私有表存储与容量，只安装来源 GDTR；已有 context 保存容量保持稳定 |

## 型号原始数据

该入口只读取调用方借用的 Uc 型号数据；与执行 CPUID 指令、调用用户 hook 及应用画像分开。HOST/GUEST 均在当前调用帧直接访问，不因 Uc 属于 HOST 后端存储而切换上下文。

完整公共声明见 [本页的 CPU 数据接口](#unicorn-cpu-数据接口)。

该接口只交付 CPU 型号原始值；运行时的指令及 API 查询在实际调用点直接消费 hardware_query_cpuid 的统一画像结果，属于同一 runtime 功能整体，不增加指令 hook 或共享页回调协议。

### CPU 故障生产处的集成声明

这些私有函数在当前指令的真实故障生产处取得 vector、PC 和浮点原因，随后交给本章唯一故障事实转换，不重放样本指令。CPU 状态及结果由原引擎持有，不取得线程期异常存储。

```c
/* 当前执行线程在 HOST 的 Unicorn 故障生产处调用，调用时不持项目锁，也不位于 VEH 中。
 * cpu 仍由引擎拥有。
 * 收集本次 vector/software/pc/next_pc，走原 hook 消费与退出路径；不等待系统分派。 */
static void win_cpu_exception(CPUState * __ptr64 cpu, int vector, bool software,
                              uint64_t pc, uint64_t next_pc);
/* 读取本次 softfloat 状态，返回用于异常转换的原因位。 */
static unsigned win_float_flags(float_status *status);
/* 以下 x87/SSE helper 在本次指令的 HOST 调用帧中借用 CPU；调用时不持项目锁，也不在 VEH 中。
 * 它们不取得独立资源。
 * begin 开始本操作的异常原因采集；exception 消费操作结果，不能取历史 sticky 位代替。
 * x87 返回本次是否形成待交付异常；SSE 返回 allowed 范围内实际未屏蔽原因。 */
static void win_x87_begin(CPUX86State *env);
static bool win_x87_exception(CPUX86State *env);
static void win_sse_begin(CPUX86State *env);
static unsigned win_sse_exception(CPUX86State *env, unsigned allowed);
```

## 装载与启动的实例成员

以下是既有 Unicorn uc_struct 的后端扩展字段，实际定义由 Unicorn 集成补丁加入原 uc_struct，并非在 loader.h 中另定义结构体。本页保留 loader 建立和消费的完整字段片段，不另建映像状态对象。当前 SP 仍归 Uc CPU；runtime 自有栈释放地址仍归 runtime。

```c
/* uc_struct 的 Windows 后端直接成员；loader_init 在本线程 HOST 建立，
 * loader_run/close 同步消费，Uc 销毁后失效，不延长进程期映像的所有权。 */
gaddr_t win_image_base; /* INIT 的实际基址；RUN 将显式 entry RVA 换算为 VA。无映像为 0。 */
gaddr_t win_entry; /* INIT 的默认入口 VA；RUN entry=0 时消费。无默认入口为 0。 */
/* loader 仅在 EXE 构造实际改写本 ABI 的 PEB 主模块字段时建立以下恢复责任。
 * slot 为实际系统字段地址，original 为改写前值；不保存第二份 owner 或当前 PEB 镜像。
 * loader_image_detach(uc) 按承载 ABI 的系统槽宽度恢复，随后将 slot 置 0 结束责任。
 * DLL、raw 及未改写身份的内部 Uc 的 slot 为 0，无恢复动作。 */
gaddr_t win_image_identity_slot;
gaddr_t win_image_identity_original;
```
