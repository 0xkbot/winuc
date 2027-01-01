# execute：公开执行入口与宿主续行

## 用途

脚本执行、loader 准备的 RUN 和首次受管 NX 线程入口都调用 `uc_emu_start`。接管实例由该入口调用 `runtime_execute`，在所属线程的 HOST 上运行唯一 Uc，消费内层退出，并在公开返回后保留 GUEST 现场供继续。实例接入和线程期限归 [thread](thread.md#guest-实例接入与初始化)，现场交接归 [context](context.md#线程上下文切换)。

## 类型与接口

执行与内部协作声明归 `execute.h`，实现归 `src/backend/runtime/execute.c`。

### 执行与资源公共声明

```c
/* 当前线程 HOST 执行段；仅借用 uc，建立并结束本次实际 HOST 续行。
 * 同步运行，可等待Windows；退出结果由原UC执行核心消费，不回收在途GUEST帧。
 * 内层实际退出将本次原生目标、系统门或hook未消费的UC故障交给本HOST循环，
 * 按实际分支直接处理，不转成请求队列；只运行本线程唯一Uc。 */
void runtime_execute(uc_engine * uc);
/* 所属线程 HOST；调用方已保证 Windows/其它线程不再使用该实例资源。
 * 同步释放本实例拥有的资源，不执行 guest 或取消 Windows 调用；具体关闭顺序见实例关闭。
 * 返回时本实例的后端资源已释放，调用方随后进入原 UC 销毁。
 * 依次撤销已有缓存登记、清空 Uc 槽、调用 call_close、释放脚本 reservation 和本实例取得的样本栈。
 * 首次 NX 的 HOST 栈归 thread TLS，不并入 Uc 栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
void runtime_close(uc_engine * uc);
```

### GUEST 故障投递薄入口

`runtime_execute` 消费仿真故障后调用 `runtime_exception_deliver`。投递输入、真实调用帧和借用期限见 [exception](exception.md#仿真指令故障向-windows-投递)。

### 进程期样本映像事实

runtime 消费 loader 发布的进程期样本事实。其中 `handler/process.h` 交付进程查询所需的 `runtime_image_module` 和 `runtime_image_path`，生命周期见 [装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属)和[映像状态](../L3-loader/image.md#状态)。

### Unicorn 接口

`runtime_execute` 通过 [x86 CPU 数据接口](../L0-patches/unicorn/x86.md#unicorn-cpu-数据接口) 读写同一 Uc 的逻辑现场。公开执行的参数与完成条件归 [UC 入口](../L0-patches/unicorn/binding.md#emu_start-与执行结果)，块入口、内部重译和计时归 [TCG 执行](../L0-patches/unicorn/tcg.md#执行入口与退出)。

## 唯一环境切换契约

execute 提供待交接的 GUEST 寄存器以及仍存活的 HOST 调用帧。[context](context.md#线程上下文切换)负责保存来源、安装目标、处理跨模式现场与恢复落点。当前线程原生往返、同步访存与原子操作分别在实际调用帧交接。已暂停目标的交接入口与调用顺序见[线程控制](handler/thread.md#线程职责)。

## 执行入口与宿主续行

用户 hook 直接或间接启动 `emu_start`、`run` 或同线程另一 Uc 均不支持，待 hook 和本次执行返回后再启动。hook 内 `emu_stop` 提交停止请求。接管实例在单出口模式下以 `until=0` 表示没有地址停止条件。到达 VA 0 时沿实际取指流程继续。启用多出口时按显式地址列表匹配。执行入口沿原 UC 处理 begin、count、timeout、hook 异常和 `uc_err`。原生往返沿原执行循环继续使用本次限制。

GUEST 目标准备完毕后，由实际切出的 HOST 帧捕获续行，保存到[唯一 HOST 现场槽](context.md#host-现场的唯一存储)。Windows 调用受管 callback 时，经 [NX](context.md#nx-交接)恢复 HOST，原循环在同一 Uc 仿真 callback。退出受管代码时切回 GUEST，沿原 Windows 调用帧续行。

## 公开执行与返回

### 真实调用返回与异常

| 交回或退出条件 | HOST 的消费动作 |
|---|---|
| loader 启动帧正常完成 | 目标返回现场已交给 Uc，`runtime_execute` 消费 `emulation_done`，跳过 NX 导入并结束本轮执行 |
| 受管 NX 交回 | 导入实际可用现场，`call_return` 以交回 PC 观察返回后继续仿真，见 [API 调用与返回](api.md#调用与返回控制流) |
| 到达系统未处理回调且具备通知消费者 | 导入故障现场，由 `runtime_exception_log_unhandled` 写线程日志，清除当次事件，原绑定以 `UcError(UC_ERR_EXCEPTION)` 通知 Python。待返回记录与在途 GUEST 帧仍保留。 [通知条件](exception.md#未处理异常通知) |
| 系统实际终止 | 沿 Windows/Wine 原路径，Python 可能收不到返回，[系统分派](exception.md#系统分派与未处理通知) |

### 事件处理

`win_exit` 交付本轮内层退出事实。`vm_start` 返回后，HOST 取出 `kind` 并置为 `NONE`。原 UC 已停止或出错时直接结束本轮。需要原生交接的分支各取得一次 CPU 现场。故障的原 hook 消费规则见[异常主流程](exception.md#函数控制流交接图)。syscall 的指令种类与原续行来自事件载荷，PC 和 SP 来自同一 Uc。

## 函数控制流交接图

### 执行调用与内层退出

```mermaid
flowchart TD
    ENTRY["脚本执行、loader 准备的 RUN 或首次 NX 接入"] --> CORE["uc_emu_start"]
    CORE --> LOOP["HOST：runtime_execute<br/>runtime_cache_sync → uc->vm_start"]
    LOOP --> EXIT["取走 win_exit.kind，置为 NONE"]
    EXIT -->|已停止或有 UC 错误| RETURN["结束本次 HOST 续行有效期<br/>原 UC 收尾，等待已启动的计时线程，返回 uc_err"]
    EXIT -->|NONE 且 PC 仍受管| LOOP
    EXIT -->|NONE 且 PC 离开受管范围| CALL["call_prepare_ordinary"]
    EXIT -->|SYSCALL| SYS["call_prepare_syscall"]
    CALL --> SWITCH["context_switch：安装 GUEST 现场与环境"]
    SYS --> SWITCH
    EXIT -->|CPU_FAULT 或 MEMORY_FAULT| FAULT["CPU 故障先转换并提交 PC，访存沿用已形成记录<br/>runtime_exception_deliver：同一交接进入 GUEST 投递"]
    SWITCH --> GUEST["GUEST：按实际 ABI 执行<br/>Windows 处理真实调用、返回、callback 和异常"]
    FAULT --> GUEST
    GUEST -->|受管 NX、启动帧完成或系统未处理通知交回| BACK["恢复原 HOST 续行"]
    BACK -->|emulation_done| RETURN
    BACK -->|其余返回| IMPORT["将实际交回现场合入同一 Uc"]
    IMPORT -->|UNHANDLED| ERROR["记录通知，清除事件<br/>uc_err 为 UC_ERR_EXCEPTION"]
    ERROR --> RETURN
    IMPORT -->|普通交回| OBSERVE["call_return 观察本次 PC"]
    OBSERVE --> LOOP
```

### 真实 callback 与域内函数调用

GUEST 真实调用进入受管 callback 的往返见[执行入口与宿主续行](#执行入口与宿主续行)。日志、CPUID、region 发布和归档按当前调用环境使用承载 ABI 的内部布局和外部原型。涉及真实 Windows 读写的[访存入口](memory/uc_memory.md#真实地址访存模型)在 GUEST 完成访问，正常完成后交回原内层调用点。系统异常沿[异常处理范围](exception.md#异常处理范围)处理。

## 执行边界

公开执行只控制当前 Uc。其它线程由 Windows 调度，操作同步及资源期限由样本和脚本负责。原生调用阻塞时的停止与再次执行见[停止与继续](#停止与继续)。



## 停止与继续

公开构造在私有 GUEST 依赖调用的借用期内接收停止请求。`uc_emu_stop()` 在该调用的局部结果中记录请求，当前原生依赖调用沿真实 Windows 帧返回后，由 loader 按装载中断收尾。该局部结果随本次私有调用结束。 [依赖绑定](../L3-loader/image.md#执行职责边界)

```mermaid
flowchart TD
    REQUEST["HOST 用户 hook / Python：emu_stop<br/>或原 UC until / count / timeout 条件"] --> NATIVE{"目标仍阻塞在原生调用中？"}
    NATIVE -->|是| WAIT["保留停止请求，待控制返回后端"]
    WAIT --> STOP["HOST：原 UC 消费停止"]
    NATIVE -->|否| STOP
    STOP --> HOLD["保留 Uc CPU、TLS 引用、GUEST 环境和在途栈、pending<br/>其它真实线程按 Windows 调度继续"]
    HOLD --> RETURN["结束本次 HOST 续行有效期<br/>原 UC 收尾，等待本次已启动计时线程，返回 uc_err"]
    RETURN --> AGAIN["再次 emu_start：从当前 PC / 寄存器 / 栈继续<br/>实际切出 GUEST 前捕获新的 HOST 续行"]
    AGAIN --> CONTINUE["普通返回、callback、异常分派与展开沿原 Windows 帧"]
    RETURN --> RUN["新 RUN：按既定参数布置准备新调用<br/>调用方维持旧调用仍使用资源的有效期"]
```

停止位置取实际仿真指令边界。再次执行捕获本次有效的 HOST 续行，新 RUN 的调用方应保留旧调用仍在使用的栈和数据。

## 实例状态

每个真实线程的配对记录至多登记一个存活的 Uc。资源由所属模块直接维护，实例资源以 Uc 为标识，不建立统一实例或执行聚合对象。

以下成员直接加入既有 Unicorn `uc_struct`；它们是后端所需的实例成员，不定义另一份实例或执行对象。CPU 当前 SP 与即时环境栈边界继续由原 CPU 和线程环境持有，不以资源释放字段代替这些值。`uc_struct` 的后端成员在本节与 loader 的[装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属)中完整定义；后端线程元数据的完整定义见 [thread 的后端线程 TLS 统一布局](thread.md#后端线程-tls-统一布局)。

```c
/* WinUc 交给 HOST 的退出事件类别。 */
typedef enum runtime_exit_kind {
    RUNTIME_EXIT_NONE,         /* 无后端退出事件。 */
    RUNTIME_EXIT_SYSCALL,      /* 仿真遇到直接系统调用指令。 */
    RUNTIME_EXIT_CPU_FAULT,    /* 仿真 CPU 异常或软件中断。 */
    RUNTIME_EXIT_MEMORY_FAULT, /* UC hook 未消费的取指或访存故障。 */
    RUNTIME_EXIT_UNHANDLED,    /* Windows 未处理异常回调送达的通知。 */
} runtime_exit_kind_t;

/* 同一 Uc 内交付本次退出事件的数据。 */
typedef struct runtime_exit_input {
    runtime_exit_kind_t kind; /* 选择有效载荷，HOST 取走事件时置 NONE。 */
    union {
        struct {
            runtime_syscall_gate_t gate; /* 原指令类别，决定调用 ABI。 */
            gaddr_t next_pc; /* 原指令后的 GUEST PC，供日志匹配与 handler 续行。 */
        } syscall; /* SYSCALL 的调用准备输入。 */
        runtime_exception_facts_t cpu_fault; /* CPU_FAULT 的架构事实，供转换为 Windows 记录。 */
        EXCEPTION_RECORD64 memory_fault; /* MEMORY_FAULT 待投递，UNHANDLED 供 HOST 报告。 */
    };
} runtime_exit_input_t;

/* uc_struct 内的接管字段。 */
bool win; /* 公开构造或首次线程接入时置为 true。 */
gaddr_t win_stack_allocation_base; /* Uc 自有 GUEST 栈的释放基址，借用系统栈时为 0。 */
runtime_exit_input_t win_exit; /* 本次待交付 HOST 的退出事件。 */
```

`win_stack_allocation_base` 只回答分配归属和释放地址。首次真实线程接入取得的 HOST 栈由 [thread 模块 TLS](thread.md#线程状态与交接接口)直接持有，不写入这个 Uc 字段；Windows 原 GUEST 栈不由后端释放。

配对建立时已发布线程身份记录。公开构造和首次受管线程取得各自的 Uc 后，经 [runtime_thread_register](thread.md#guest-实例接入与初始化) 设置 Windows 接管标志并写入该记录的唯一 Uc 槽。停止、继续、真实 callback 与公开执行返回均不改变槽值；实例销毁前先注销 Uc。记录和身份句柄按线程配对期限保留，不承担系统 TLS 更新，到解除配对才结束有效期。

## 实例关闭

缓存发布者在 cache 叶锁内通过已登记节点消费记录中的 Uc。`runtime_thread_unregister` 先摘除缓存节点并撤销事件引用，再取得身份叶锁，清空 Uc 槽并等待 hook 归还。缓存与身份两个叶锁按此顺序各自取得与释放。

公开 Uc 须由构造它的线程在退出前调用 [`uc.close()`](../../python.md#实例关闭)，不能移交其它线程关闭。脚本负责保证关闭时 Windows 调用、callback 和其它线程均已结束对实例资源的使用。线程首次接入时由后端自建的 Uc 随该线程退出，由 [`runtime_thread_detach`](thread.md#线程登记与回收) 销毁。后端不增加预检或取消协议。跨资源关闭顺序与 loader 编排见 [init 的整体关闭](../L3-loader/init.md#整体关闭)。

```mermaid
flowchart TD
    CLOSE["runtime_close：所属线程 HOST"] --> INDEX["已登记时调用 runtime_thread_unregister<br/>先摘除缓存登记，再清空 Uc 槽并等待 hook 归还<br/>保留配对记录与身份句柄"]
    INDEX --> CALLS["call_close(&tls->call)<br/>释放待返回记录和数组，清空记录栈"]
    CALLS --> MEMORY["memory_script_close(uc)<br/>按 Uc 身份释放自有 reservation"]
    MEMORY --> OWN["释放该 Uc 自有的 GUEST 栈并清除分配基址<br/>uc->win 置为 false"]
    OWN --> THREAD["线程日志、配对记录/身份句柄/HOST 现场、静态 TLS 视图<br/>继续按线程期限存活；系统 TLS 原表及模块块归 Windows"]
    THREAD --> LOADER["交回 loader 整体关闭及原 UC 收尾"]
```

同线程再次构造时，`runtime_thread_register` 在原配对记录中登记新 Uc。[调用记录释放](api.md#调用记录释放)后，新实例从空的待返回记录栈开始，继续使用原线程的日志句柄。即使没有再构造 Uc，[线程退出](thread.md#线程登记与回收)时仍须回收已配对线程持有的资源。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| 公开实例的 GUEST 栈分配失败 | [线程接入](thread.md#guest-实例接入与初始化)记录 `RtlCreateUserStack` 的实际状态，由构造返回 `UC_ERR_NOMEM` |
| 其它不可继续的内部资源失败 | 沿 [common 致命终止](../L1-common/trace.md#致命终止)处理，不包装为样本非法或成功 |
| Python `close` 成功 | 返回 `None`，对象随后不可执行；不运行 finally、不修复样本、不回滚对象或真实内存 |
| 现场安装后未到达目标续行 | 恢复来源环境，在发现处写后端诊断日志并终止，见 [context 转移入口](context.md#转移入口声明) |
| 线程资源回收 / 无公开调用方意外返回 | 见 [thread 的线程登记与回收](thread.md#线程登记与回收)：向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
