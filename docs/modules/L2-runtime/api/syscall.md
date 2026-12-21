# 系统调用门（syscall.c）

本页是 [API 分发](api.md) 中 `src/backend/runtime/api/syscall.c` 的完整契约。

## 系统调用门与服务号索引

本部分从 guest 执行系统调用指令开始，说明本构建的原生门执行及监控。32 位后端处理 x86 SYSENTER / INT 2E，64 位后端处理 AMD64 SYSCALL。只有 Unicorn 实际遇到门指令且用户 hook 未处理时才进入本流程；已原生进入 Windows DLL 后的服务仍沿系统原调用链执行。

系统调用与普通函数调用分开记录：已覆盖服务在进入前把名称、入口实参值和门指令下一条指令的地址保存到本线程 TLS 待返回记录；入口不打印参数，返回现场 PC 匹配后才将保存参数及实际返回值统一打印。未覆盖服务保留原编号和参数直接执行，不建立 syscall 日志记录；所有门调用仍维护实际返回所需的 TLS 匹配队列。系统调用记录、状态与接口归本模块，普通函数调用记录见 [call](call.md#待返回状态与接口)。

- 门种类与返回地址来自本次内层退出（`runtime_syscall_exit`）。返回地址是本条门指令的下一条指令，必定存在。
- 门准备在 HOST 完成，把交接 CPU 的 PC 指向 syscall handler 或本 ABI 的原生门入口，并在本线程 TLS 匹配队列追加 `{sp, next_pc}`；这些是后端调用/返回元数据，寄存器、SP 和原参数区保持样本原样，不把记录或参数副本压入 guest 栈，也不生成代码。
- 系统服务以及 Windows/Wine 内部如何执行、如何回到返回地址，不在本契约范围；后端只消费控制回到返回地址（受管页）后经 NX 交回的实际现场。
- 跨端只使用[同一环境切换机制](../execute.md#唯一环境切换契约)。
- 系统调用与普通函数共用 `api_export_t`、静态登记布局、handler 主体与只读签名图，分别以服务号和真实函数地址匹配；两类入口的 `hook` 分别采用门约定和普通函数 ABI。服务号来自模块登记时对实际 ntdll 服务入口的解析，完整关联归 [API 服务号索引](api.md#系统调用索引与登记)。

## 系统调用控制流

`api_init` 只登记承载 ABI 的 ntdll，按导出名关联 API_SYSCALL 定义，由 `syscall_number` 解析真实入口编号，建立单份服务号索引。Windows 与固定 Wine 都读取本进程真实模块。执行时按本构建 ABI 消费门种类，以完整 EAX 查询服务号。WoW64 不读取 AMD64 ntdll 的监控编号，不建立对应索引。

```mermaid
flowchart TD
    MODULE["初始化：实际加载的承载 ABI ntdll<br/>导出名匹配 API_SYSCALL 定义"] -.-> INDEX["syscall_number 解析服务入口<br/>api 建立服务号 → api_export_t 索引"]
    INSN["Unicorn：SYSCALL / SYSENTER / INT 2Eh<br/>用户 hook 未消费"] --> EXIT["runtime_syscall_exit<br/>或 runtime_cpu_exception 的 INT 2Eh 路由<br/>写入门种类与返回地址（下一条指令）"]
    EXIT --> LOOP["退出内层 → runtime_execute 内部循环<br/>uc_win_x86_state_get"]
    LOOP --> PREP["syscall_prepare<br/>按门 ABI 取得原参数区地址"]
    PREP --> MATCH["api_match_syscall(EAX)"]
    INDEX -.-> MATCH
    MATCH --> COVERED{"返回已覆盖函数项？"}
    COVERED -->|否| UNTRACKED["原服务号进入原生门<br/>保留 TLS 门返回匹配，不建立日志记录"]
    COVERED -->|是| KIND{"function.hook 是否非零？"}
    KIND -->|否| DIRECT["PC = 本构建的 context_syscall_gate[gate]<br/>线程 TLS 匹配队列追加 {sp, next_pc}<br/>寄存器、SP、原参数区保持原样"]
    KIND -->|是| HANDLER["PC = function.hook 的本门入口<br/>线程 TLS 匹配队列追加 {sp, next_pc}<br/>寄存器、SP、原参数区保持原样"]
    DIRECT --> LOG["call_log_syscall：保存名称、入口实参值与返回地址<br/>void 及无签名的已覆盖服务同样记录；入口不打印"]
    HANDLER --> LOG
    LOG --> TRANSFER["context_transfer：安装 GUEST"]
    UNTRACKED --> TRANSFER
    TRANSFER --> GUEST["GUEST：原生门入口执行真实门指令，或 syscall handler<br/>内部执行不在契约范围"]
    GUEST -->|实际返回| RETURN["原生出口从 TLS 队列匹配并取出 next_pc → NX → HOST<br/>导入 CPU → syscall_return 仅匹配已有日志时打印保存参数及返回值 → 继续仿真"]
    GUEST -->|成功后从其它现场继续或结束线程| CONTINUE["沿系统实际控制流继续<br/>不强制进入普通返回出口"]
    GUEST -->|原生异常| SYSTEM["Windows/Wine 原异常路径<br/>不截获、不重写 PC 或 ExceptionAddress"]
```

门指令或 handler 产生的原生异常直接交 Windows/Wine，不保存异常 PC 映射，不改写 ContextRecord 或 ExceptionAddress。待返回记录归 syscall：分析停止、执行返回与系统未处理异常通知均保留在途记录，控制回到返回地址并匹配后才消费。

## 系统调用记录

本页记录的入口是 Unicorn 实际遇到的样本门指令；HOST 自身调用 Win32 API，以及 GUEST 已原生进入系统 DLL 后由 Windows 继续的服务流程，都沿各自原调用链执行，不因同名服务或已登记编号重新变成本页的样本门事件。已选择的 syscall handler 在 GUEST 中按真实原型执行前后置任务，原服务决定错误返回、恢复其它现场或结束线程；只有实际返回才进入共用返回出口及后续日志消费。

系统调用只在 HOST 采集、匹配与打印，与普通函数调用的待返回队列互不读写；两者共用 [call 的实参采集及统一格式化](call.md#参数观察和格式化的内部声明)。`runtime_host_tls_t.syscall` 位于唯一的 HOST 后端线程块，唯一持有待返回记录数组；只有 syscall 的 HOST 调用路径读写，GUEST 的 syscall handler 不接触。

```c
/* syscall 私有记录：本线程 runtime_host_tls_t.syscall 持有 LIFO；只有 syscall 改写计数与容量。
 * 已识别名称的服务在入口保存实参和返回边界，包含 void 及无签名名称调用；入口不打印。
 * 返回 PC 等于 return_pc 时，以保存实参及实际返回值统一打印，再释放记录的实参存储。
 * 分析停止、执行返回及未处理异常通知均保留在途记录；Uc 关闭时回收。 */
typedef struct syscall_pending {
    const char * name; // API_SYSCALL 静态定义的进程期名称借用；真实返回统一打印，不持有可卸载模块名称
    const api_signature_t * signature; // 同 ABI 静态定义所引用的进程期签名借用；无签名为 NULL
    uint8_t * arguments; // call_capture_arguments 取得的入口逻辑实参值；本记录拥有，消费、丢弃或关闭时释放
    gaddr_t return_pc;      /* 门指令的下一条指令；入口写入，返回选定记录的唯一依据 */
} syscall_pending_t;
typedef struct syscall_state {
    syscall_pending_t * pending; // syscall 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
} syscall_state_t;
/* syscall 唯一权威槽；
 * 为 runtime_host_tls_t.syscall 字段（见 thread 的后端线程 TLS 统一布局），只在 HOST 调用路径读写同一字段。
 * 初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭逐条释放 arguments，再释放 pending 并清零三个字段。 */
```

| 项 | 规则 |
|---|---|
| 写入 | `call_log_syscall` 在进入 syscall handler 或真实系统服务前保存已识别名称、入口实参值和返回边界；void 同样记录，无签名只保存名称及返回边界；入口不打印 |
| 返回地址 | 门指令的下一条指令，由本次门退出提供；入口写入 `return_pc` |
| 消费 | runtime 恢复 HOST 后调用 `syscall_return(state, returned)`。从栈顶向下找第一条 `return_pc` 等于返回现场 PC 的记录；找到则释放其上记录的实参存储并丢弃这些记录，取出匹配记录；调用 call_log_complete 统一打印保存参数及实际返回值，再释放该记录的实参存储 |
| 未匹配 | 没有记录的 `return_pc` 等于返回现场 PC 时记录栈不变，不补打印结果；系统未处理异常通知不清空记录 |
| 停止 | 分析停止保留在途记录，包括展开期间的停止 |

`syscall_pending` 与 `syscall_state` 的指针使用承载 ABI 宽度，返回 PC、SP 及其它数值保留实际所需宽度；guest 地址只借用当前进程对象。arguments 的逻辑值布局与所有权遵守 [call 的入口快照](call.md#待返回记录与范围)，由 call_capture_arguments 按原门寄存器和原参数区采集，不保存入口 CPU 或整个参数栈。pending 数组扩容转移记录及其实参存储的所有权，不重新采集或释放仍在途的实参值。返回打印不重读原门寄存器及参数栈，不在入口展开 API 指针目标。日志匹配仍只使用 return_pc；原参数区本身不转移所有权，不作为实际调用参数包发布。

## 服务号解析接口

系统调用复用 [api_export_t 与静态登记布局](api.md#函数项与静态登记接口)，服务号索引及查询归 [api](api.md#系统调用索引与登记)。本模块只负责实际服务入口的编号解析、门准备及门返回；不再声明独立的槽位类型或按平台编号数组。

```c
/* syscall.c 实现，api_int.h 声明。
 * 实际 ntdll 登记时由 api 调用；HOST、非 VEH、无项目锁，target 仅本次借用。
 * target 是已按名称选定的承载 ABI NT 服务真实入口地址。
 * 按实际 Windows / 固定 Wine 入口格式读取完整服务号，不执行入口、不修改映像。
 * 平台格式选择借用既有 g_platform_wine，不保存第二份平台或 Windows 版本状态。
 * 实际内部读取或已覆盖服务的格式解析失败，在发现处沿 common 致命边界处理；
 * 不以导出序号、地址排序、相邻入口或版本常量补造编号。 */
uint32_t syscall_number(gaddr_t target);
```

## 门种类

```c
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* AMD64 SYSCALL 指令退出。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 指令退出，原参数区按 EDX 解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 指令退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;
/* Unicorn 在当前线程 HOST 执行段中调用；uc 只借用当前实例。gate 来自本条实际指令；
 * 门退出时 Uc CPU 的 PC 已是门指令的下一条指令，本函数不另存 next_pc。
 * 本函数只写入 uc->win_exit（RUNTIME_EXIT_SYSCALL, gate），不执行 Windows 服务，不阻塞或取得资源；
 * 内层完全退出后，由 runtime_execute 内部循环消费。 */
void runtime_syscall_exit(uc_engine * uc, runtime_syscall_gate_t gate);
```

**类型定义位置：** `src/backend/runtime/api/api.h`（`enum runtime_syscall_gate`）。

服务号取完整 EAX。本构建位数与门种类确定真实参数约定：AMD64 使用 SYSCALL，x86 使用 SYSENTER / INT 2E。监控只消费承载 ABI 的单份服务号索引。下表是各原生门实际参数位置。用户 UC_HOOK_INSN 和其它中断仍沿原语义消费。

| 门 | 前四参数 | 原参数区起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

其它模式下的指令语义、CPU 故障和系统异常沿 Unicorn 与 Windows/Wine 原流程处理；后端不为判断错误类型另行复制并原生执行一条原门指令。

## 原生门代码与返回出口

门指令本身不留栈返回地址。普通系统服务返回时，控制回到实际原生门指令的下一条；每种门在后端映像的本位数原生代码段提供一份入口，入口执行真实门指令，返回后与 syscall handler 共用一段原生返回出口。由于真实门指令位于后端映像，出口需要从本线程 TLS 匹配队列（`runtime_host_tls_t.syscall_gates`）取回样本原门指令的 `next_pc` 并跳转。原生代码位于后端模块的非受管页，不被仿真，也不生成代码。

这里的“门帧”是一条后端匹配记录，不是样本栈上的调用帧。SP 用于关联本次门进入和实际返回，`next_pc` 用于恢复样本续行；二者存在线程 TLS 队列中，原系统参数继续留在样本原寄存器和原参数区。这样保留了样本真实栈内容和参数位置，也能分别记录 kernel user callback 中嵌套进入的门。真实 C 函数调用所需的返回地址、参数、shadow space 和对齐仍由实际 ABI 调用点承担，不用于存放这份匹配记录。

`syscall_prepare` 在 HOST 按交接 `context` 的 SP（门指令处）与 PC（下一条）追加记录；返回出口在 GUEST 从队尾向前找第一条 SP 匹配记录，丢弃其后记录，取出并移除命中记录后跳转到它的 `next_pc`。队列按实际记录数量扩容，容量只表示当前取得的存储，不规定调用次数或嵌套次数上限。成功后不返回的服务沿 Windows 原控制流执行，不强制弹出一条普通返回记录，也不因保留记录数量触发额外终止；后续实际返回按上述规则消费记录，线程回收结束剩余记录及存储的有效期。

```c
/* api_int.h；syscall 所有；位于 runtime_host_tls_t.syscall_gates。
 * HOST 门准备追加并按需扩容，GUEST 原生返回出口只匹配、移除记录，不分配或释放；
 * 两端在同一真实线程顺序执行，无跨线程读写或新增锁，匹配记录不写入样本栈。 */
typedef struct runtime_syscall_gate_frame {
    uint64_t sp;      /* 门指令处的 SP（交接 context 的 SP） */
    uint64_t next_pc; /* 门指令的下一条指令，返回出口的目标 */
} runtime_syscall_gate_frame_t;
typedef struct runtime_syscall_gate_stack {
    /* common 私有堆中的匹配记录数组；只有 HOST 门准备更新该指针及 capacity。
     * 初态为 NULL；扩容时保留有效记录、释放旧数组；线程 detach 释放最终数组。 */
    runtime_syscall_gate_frame_t * frames;
    uint64_t count;    /* HOST 追加、GUEST 返回匹配维护的有效记录数，初态为 0。 */
    uint64_t capacity; /* 当前存储可容纳的记录数，初态为 0；不是执行次数限制。 */
} runtime_syscall_gate_stack_t;
```

队列状态由唯一 HOST 后端 TLS 块持有，数组由 syscall 在 HOST、VEH 外通过 common 私有堆取得和扩容。扩容只复制已有匹配记录，不读取或搬移样本参数；实际存储分配失败沿 common 原资源失败边界处理。分析停止、公开执行返回与未处理异常通知不清空队列，Uc 关闭不释放这份线程期数组；`runtime_thread_detach` 在本线程消费者结束后直接以 `common_free` 释放数组，随后按原线程流程回收后端 TLS 环境。

| 项 | 规则 |
|---|---|
| x64 门入口 `context_syscall_gate_syscall` | 执行真实 `syscall`；返回后只用 SYSCALL 本身允许破坏的 RCX/R11 取得 HOST 后端块与门帧栈，匹配当前 SP 后跳到 `next_pc`；RAX 的服务结果与其余寄存器保持不变 |
| x86 门入口 `context_syscall_gate_sysenter` | 按 Windows 快速系统调用约定以 EDX=ESP 执行 `sysenter`；返回后用门约定允许破坏的寄存器走同一出口 |
| x86 门入口 `context_syscall_gate_int2e` | 按 Windows `INT 2Eh` 约定执行真实 `int 2eh`；返回经同一出口 |
| 返回出口 `context_syscall_exit_tail_x64` / `context_syscall_exit_tail_x86` | 每 ABI 一段；handler 主体以 NTSTATUS 返回后进入，按当前 SP 匹配门帧栈并跳到 `next_pc`；只使用该 ABI 门约定允许破坏的寄存器 |
| HOST 后端块定位 | 本构建汇编按其 TEB 的系统 TLS vector 和本模块索引读取 common_host_tls_slot，再按本构建原生布局取得队列的 frames、count；32 位读取 TEB32，64 位读取 TEB64，不访问另一位数模块块 |
| 受管返回 | next_pc 位于受管页，到达时按我方 NX 交回 HOST，syscall_return 按返回 PC 匹配 |

x86 门在 WoW64 下的语义：门入口按原样执行该 ABI 的门指令，指令在兼容模式下的实际效果、故障与异常由处理器及 Windows/Wine 如实处理；后端不做 32→64 位转换，不替样本生成 `Wow64Transition` 路径，也不改写指令。样本按真实 Windows 方式经其他转换入口进入系统的代码不经过本模块。

```c
/* 原生门入口与返回出口：属于本构建的 context 汇编代码，分别编译到本位数后端映像。
 * 入口按门 ABI 进入，不接收 C 形参，不写 guest 栈；出口按当前 SP 匹配 runtime_host_tls_t.syscall_gates。 */
#if defined(_WIN64)
extern const uint8_t context_syscall_gate_syscall[];
extern const uint8_t context_syscall_exit_tail_x64[];
#else
extern const uint8_t context_syscall_gate_sysenter[];
extern const uint8_t context_syscall_gate_int2e[];
extern const uint8_t context_syscall_exit_tail_x86[];
#endif
```

`SYSCALL_HANDLER` 的进入包装按门 ABI 消费原入口现场，再按实际 C ABI 普通调用 handler 主体；函数实际返回后进入共用返回出口。普通调用所需的调用帧由该 ABI 调用点建立。用于匹配门进入和返回的原 SP、`next_pc` 始终留在线程 TLS 队列，不作为额外参数或人工返回项压入样本栈；原系统参数也不为匹配而复制、搬移。无 handler 的服务由门入口直接执行门指令，不建立 C 包装调用。

## syscall handler 入口与参数宏

syscall handler 按系统调用惯例进入，不是带 C 形参的函数调用：入口状态就是样本门指令处的寄存器、SP 与原参数区，handler 实际返回时以 NTSTATUS 回到返回地址。参数由宏直接从入口寄存器和原参数区读取，不以日志快照替代实际参数来源，也不为参数转发建立额外调用帧。用于返回打印的逻辑实参值另由 HOST 保存到本线程 TLS 待返回记录。

```c
/* api.h：按本构建 ABI 生成门入口及本次普通 C 调用。
 * 普通 handler 原型不变；包装只读取真实入口参数后调用同一主体。
 * x64 的栈实参用既有门记录中的原 SP 定位；x86 的两条入口跳转进入同一 body。
 * 匹配记录不增加参数地址、门种类或寄存器副本。 */
#define SYSCALL_STACK_ARG(area, type, slot) \
    (*(type const *)((const BYTE *)(uintptr_t)(area) + (slot) * sizeof(uintptr_t)))

/* The adapter invokes the real handler with its ordinary prototype. These entry
 * values are scalar C arguments of the adapter, not an API parameter package. */
#if defined(_WIN64)
#define SYSCALL_HANDLER(name) \
    static __attribute__((used, noinline)) NTSTATUS name##_body(uintptr_t, uintptr_t, uintptr_t, uintptr_t); \
    extern const uint8_t name[]; \
    __asm__(".text\n.p2align 4\n.globl " #name "\n.seh_proc " #name "\n" #name ":\n\t" \
        "pushq %rbp\n.seh_pushreg %rbp\n\tmovq %rsp, %rbp\n.seh_setframe %rbp, 0\n.seh_endprologue\n\t" \
        "andq $-16, %rsp\n\tsubq $32, %rsp\n\tmovq %r10, %rcx\n\tcall " #name "_body\n\t" \
        "movq %rbp, %rsp\n\tpopq %rbp\n\tjmp context_syscall_exit_tail_x64\n.seh_endproc\n"); \
    static NTSTATUS name##_body(uintptr_t syscall_a0, uintptr_t syscall_a1, uintptr_t syscall_a2, uintptr_t syscall_a3)
#define SYSCALL_ARG(type, index) \
    ((type)(uintptr_t)((index) == 0 ? syscall_a0 : (index) == 1 ? syscall_a1 : \
        (index) == 2 ? syscall_a2 : (index) == 3 ? syscall_a3 : \
        ({ const runtime_host_tls_t * syscall_tls = common_thread_tls(); \
           const runtime_syscall_gate_stack_t * syscall_stack = &syscall_tls->syscall_gates; \
           SYSCALL_STACK_ARG(syscall_stack->frames[syscall_stack->count - 1].sp + 0x28, uintptr_t, (index) - 4); })))
#else
#define SYSCALL_HANDLER(name) \
    static __attribute__((used, noinline)) NTSTATUS name##_body(uintptr_t); \
    static __attribute__((naked)) NTSTATUS name(void) { \
        __asm__(".byte 0xe9\n\t.long 1f - . - 4\n\t.byte 0xe9\n\t.long 2f - . - 4\n\t" \
                "1:\n\tleal 8(%edx), %ecx\n\tpushl %ecx\n\tjmp 3f\n\t" \
                "2:\n\tpushl %edx\n\t3:\n\tcall _" #name "_body\n\t" \
                "addl $4, %esp\n\tjmp _context_syscall_exit_tail_x86"); \
    } \
    static NTSTATUS name##_body(uintptr_t syscall_area)
#define SYSCALL_ARG(type, index) SYSCALL_STACK_ARG(syscall_area, type, index)
#endif
```

x86 的 `SYSCALL_HANDLER` 在 `hook` 开始放置两条连续的 5 字节跳转：SYSENTER 使用首项，INT 2E 使用第二项（`hook + 5`）。这只选择实际入口参数区的解释；两条跳转调用同一 C body，同一个系统服务及其普通 handler 不区分门指令。AMD64 包装建立实际 C 调用所需的帧和对齐，返回后恢复原 SP，再进入共用出口。

各模块的 syscall handler 用 `SYSCALL_ARG` 读取参数后，普通调用同一同原型 handler 主体；需要原函数时由所属模块已有的普通导出关联提供原目标，不从服务号反查地址。无 handler 的服务不增加逐服务入口，也不转调普通 NT 导出。原参数区借用至调用返回或 Windows 展开，其内容不复制进 TLS、实例或全局对象；TLS 队列只持有本次匹配需要的元数据。读取的实际异常沿 Windows 分派与展开，不作预检，不转为后端致命失败。

承载 ABI 的普通 NT 导出通过 `api_match` 按地址取得 hook；同 ABI 直接系统调用通过 `api_match_syscall` 按完整服务号取得门 handler。两类项共用 `api_export_t`，分别进入普通同原型入口或门参数入口，再调用同一主体。系统调用项的 target 为服务号，原函数地址仍从普通静态定义取得。两种构建分别使用自身的查询和入口。

## 门准备接口

```c
/* 内层 CPU 已经停止，由本线程在 HOST 中调用；调用方不持项目锁，不能位于 VEH 中。
 * context 是本次交接 CPU，gate 来自本次门指令退出；返回已覆盖项时 arguments 交付原参数区完整地址供日志取值。
 * 按本构建 ABI 使用完整 EAX 调用 api_match_syscall；未覆盖返回 NULL。
 * 返回项的 hook 非零时把 context 的 PC 设为该 hook 的本门 ABI 入口；未覆盖或 hook 为 0 时设为本 ABI 该门的原生门入口
 * （见原生门代码与返回出口）。两种情况都按 context 的 SP 与 PC（门指令下一条）压入
 * runtime_host_tls_t.syscall_gates 一条记录，存储不足时在此 HOST 帧扩容，不设固定记录数量上限。
 * 其余寄存器、SP 与原参数区保持原样；不写 guest 栈、不生成代码，不经过普通地址查询 api_match，
 * 不在执行路径读取导出或解析服务号。context/arguments 只借用到返回；返回项不转移所有权。
 * 未覆盖仅省略日志，仍完成实际门执行和返回所需的上述准备。 */
const api_export_t * syscall_prepare(runtime_cpu_state_t * context,
    runtime_syscall_gate_t gate, gaddr_t * arguments);
```

```c
/* 本线程在 Unicorn 仿真内层退出后调用；调用方不持项目锁，且不在 VEH 回调中执行。
 * 只记录已经准备好的系统调用，不负责选择目标、不选择普通 hook、不修改 PC。
 * 仅 syscall_prepare 返回已覆盖项时调用；name / signature 借用 API_SYSCALL 静态定义，
 * arguments 为原参数区地址，context 的 SP 为门指令处的原 SP。
 * 按原门 ABI 调用 call_capture_arguments 保存实参值，并将名称、签名和 return_pc=continuation 追加到 TLS 待返回记录。
 * 入口不打印；void 返回同样记录，无签名只保存已识别名称与返回边界，不猜参数。
 * continuation 是门指令下一条指令；name/signature 为静态定义的进程期借用，不取得原参数区所有权。
 * 采集取得的私有参数存储由记录接手，实际分配失败沿 common 资源边界。 */
void call_log_syscall(syscall_state_t * state, const runtime_cpu_state_t * context,
                      const char * name, const api_signature_t * signature,
                      gaddr_t arguments, gaddr_t continuation);
/* 本线程 HOST、非 VEH、无项目锁；只读返回现场的 PC 与返回值。
 * runtime 传入 &runtime_host_tls_block.syscall；仅承载 ABI 返回按 PC 匹配日志记录栈，不读取 Uc。
 * 匹配后通过 call_log_complete 统一打印保存实参及实际返回值，再释放实参存储；void 同样消费。
 * returned 仅本次借用，来自已有 runtime CPU；日志 IO 可阻塞，不捕获内部地址错误并伪装为日志结果。 */
void syscall_return(syscall_state_t * state, const runtime_cpu_state_t * returned);
```

`syscall_prepare` 返回已覆盖项时，runtime 将该项的 `name` / `signature`、原参数区地址和返回地址交给 `call_log_syscall`，保存入口实参值和返回匹配信息。已覆盖且 `hook == 0` 的服务同样记录日志，以原服务号进入原生门；返回 NULL 时直接进入原生门，不调用 `call_log_syscall`。win32u / win32k 也沿后者执行。所有分支均经既有 context 交接进入 GUEST，并保留门返回所需的 TLS 匹配记录；索引不作为系统服务白名单，不自行拒绝调用。本模块只认实际系统调用指令，不把普通间接 CALL 当作系统调用。

## 运行期编号来源与覆盖范围

系统调用号由实际运行进程提供。初始化先沿已有模块登记建立普通导出函数项，再对选定的系统调用定义按导出名关联真实服务入口，使用 `syscall_number` 取得编号。`api` 按实际 ABI 以该编号填入 `api_export_t.target`，`hook` 填已有 syscall 参数入口，`signature` 引用同 ABI 的生成签名；普通函数项仍保存真实函数地址和同原型 handler。

Windows 10+ 使用实际加载的 Windows ntdll；固定 Wine 使用项目补丁后的实际 ntdll。监控只解析承载 ABI 的模块：WoW64 使用 SysWOW64 的 x86 ntdll，不解析或推算 AMD64 监控编号；原生 x64 后端使用其 AMD64 ntdll。Windows / Wine 的入口格式在解析处解释，同 ABI 执行查询只消费完整 EAX。

编号解析消费真实服务入口向调度路径提供的 EAX 值，名称匹配和编号读取在同一次登记内完成，不执行该入口。固定 Wine 的格式依据项目附带源码及实际模块，入口模板见 [Wine 的 __ASM_SYSCALL_FUNC](../../../../src/third_party/wine/include/wine/asm.h)；编号仍从本次加载模块读取，不把模板中的编号实例移入后端常量表。

覆盖集合由 `API_SYSCALL` 登记，定义的 `hook != 0 || signature != NULL` 才建立服务号项；仅有签名的项保留日志、执行原生门。普通导出的自动签名关联不会把所有 ntdll 服务自动纳入 syscall 覆盖。冷门未登记服务、空槽及覆盖索引之外的服务号均保持原编号和参数执行原生门，不建立 syscall 日志记录；win32u / win32k 同样沿原门执行。服务号 0 是有效编号，索引空项看 `name`，不能以 `target == 0` 或 `hook == 0` 判断未覆盖。

构建期只生成 ABI 对应的签名和静态按名登记引用，不采集或生成服务号，不接收离线 Windows DLL 作为编号输入，也不维护 Windows 大版本差异表。Nt/Zw 的同服务别名共用一个服务号槽，普通导出名称及地址关系仍由 api 保留；syscall 日志显示选定静态定义的名称。服务号索引在样本开始前建立，后续执行不重复解析；实际模块移除沿既有 api 卸载路径撤销索引和定义引用。guest 后续对系统模块的修改仍归其实际执行状态，不以此监视、重建或恢复模块字节。

## 状态、所有权与期限

- 服务号索引归 api，复用 `api_export_t` 与两类静态登记；模块登记时构造，实际移除时撤销并释放，见[系统调用索引与登记](api.md#系统调用索引与登记)。系统调用项借用静态定义的名称和签名，pending 不跨调用借用动态函数项或模块名称区。
- 系统调用不持有门代码；在途门匹配队列由 `runtime_host_tls_t.syscall_gates` 唯一持有，HOST 门准备扩容，GUEST 返回出口匹配并移除记录，线程 detach 释放数组。队列不占样本栈，也不设置固定次数上限；日志待返回记录另持入口实参值，见[系统调用记录](#系统调用记录)；匹配打印、丢弃记录及 Uc 关闭均释放其自有实参存储。
- 原参数区归样本，handler 与日志只在本次调用内借用。

## 失败边界

- 未覆盖服务与 win32u / win32k 保持原服务号进入原生门，不建立 syscall 日志；已覆盖而 `hook == 0` 的 NT 服务沿同一原生门执行并记录日志，不增加逐服务入口。
- 已覆盖服务的实际入口读取或编号解析失败在发现处沿 common 致命边界处理；不作为未覆盖静默跳过，也不回退到硬编码编号或重建另一份系统模块。
- `syscall_prepare` 改写 PC 并在线程 TLS 匹配队列追加记录，不写 guest 栈；按需扩容的实际分配失败沿 common 原资源失败边界处理，不因记录数量另行终止。
- 门指令或 handler 产生的原生异常直接交 Windows/Wine 系统异常路径，不截获、不保存异常 PC 映射、不改写 ContextRecord 或 ExceptionAddress。
- 系统服务的实际返回结果由 Windows 决定，后端不替换；门准备不等待系统服务完成，也不执行样本。
