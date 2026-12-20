# 调用记录与日志（call.c）

本页是 [API 分发](api.md) 中 `src/backend/runtime/api/call.c` 的完整契约。

## 用途

call.c 在入口保存普通函数的名称、实参值及返回匹配信息，真实返回样本代码时统一打印名称、参数和返回值。入口不打印参数行，也不为日志解引用 API 指针参数的目标。系统调用的记录及返回匹配归 [系统调用门](syscall.md)，共用本模块的实参采集和统一格式化，不进入普通函数的匹配流程。`call_prepare` 与 `call_return` 在本线程 HOST 调用（非 VEH、无项目锁）；同原型 handler 在 GUEST 的真实 API 调用帧内执行，只做干预并用 `trace_log` 打印动作行，不读写调用记录。

- 只消费 api 已关联的函数、handler 和签名，不查导出、不执行 `sigdb_find`、不维护名称缓存。
- 签名只用于日志取值，不参与参数传递或执行；无业务处理的目标沿原帧执行。日志始终开启，日志设施按可用契约使用，不设计其自身失败的处理（见 [trace](../../L1-common/trace.md#日志写入声明)）。
- 调用与返回不安装现场、不执行 Windows 调用：`call_prepare` 只修改本次交接 CPU 的入口 PC，现场安装与上下文切换归 context 和 runtime；仿真故障的投递与分派归 [exception](../exception.md#仿真指令故障向-windows-投递)，call 不参与异常分派。
- API 名称、参数与结果统一由真实返回时的 HOST 路径写出；入口只采集待返回记录。调用记录只在 HOST 读写，handler 不接触。

## 调用与返回控制流

调用准备和返回处理在 HOST 执行；同原型 handler 在 GUEST 的真实 API 调用帧内执行。`runtime_host_tls_t.call`（`call_state_t`）位于唯一的 HOST 后端线程块，唯一持有待返回记录数组；只有 HOST 读取和改写，handler 不接触。Windows callback 继续使用这份记录；一次公开执行调用只借用已有状态，不建立日志范围或记录基线。

```mermaid
flowchart TD
    STATE["HOST：runtime_execute<br/>runtime_host_tls_t.call → call_state"] --> PREP["runtime_execute 内部循环：普通目标取指退出<br/>call_prepare(state, cpu, target)"]
    PREP --> MATCH["api_match(target)"]
    MATCH --> LOG["record_call<br/>按实际 ABI 保存实参值、名称与返回地址<br/>追加 TLS 待返回记录；不打印、不展开指针目标"]
    LOG --> PC["本次 CPU 输入 PC = hook 或原 target"]
    PC --> ENTER["context_transfer<br/>安装已准备的 GUEST 现场"]
    ENTER --> HANDLER["GUEST：同原型 handler 或原目标<br/>干预与动作行 trace_log；不读写调用记录"]
    HANDLER --> RET["沿原 ABI 返回，或 Windows callback / 展开"]
    RET --> NX["实际返回 / NX → 恢复 HOST<br/>原 HOST 流程导入实际 CPU"]
    NX --> RETURN["call_return<br/>返回 PC 与某条记录 return_pc 相等则匹配<br/>保存的入口实参 + 实际返回值 → 统一 trace_log"]
    RETURN --> LOOP["runtime_execute 内部循环 继续仿真或停止返回"]
    EXCEPT["系统未处理回调 → 同一切换进入 HOST<br/>UC_ERR_EXCEPTION 通知 Python"] --> KEEP["保留 pending 与在途 GUEST 帧<br/>通知不表示真实调用已经结束"]
```

入口按真实 ABI 保存实参值，返回格式化只读取保存值及实际返回现场，不再从返回后的寄存器或旧参数栈重新取得实参。日志不保存 state 定位、执行对象或句柄资源副本；句柄数值属于所保存的实参，不取得句柄所有权。

## 待返回状态与接口

```c
/* call 私有记录：本线程 runtime_host_tls_t.call 持有 LIFO；只有 call 改写计数与容量。
 * 已识别调用在入口压入，包含 void 返回和无签名的名称记录；入口不打印。
 * 返回现场 PC 等于 return_pc 时，保存实参与实际结果统一格式化输出，随后释放该记录的自有存储。
 * 分析停止、执行返回及未处理异常通知均保留在途记录；Uc 关闭时回收。 */
typedef struct call_pending {
    _Alignas(8) char * __ptr64 name; // 入口复制实际绑定名称；返回打印，随记录消费、丢弃或关闭释放，不借用可卸载模块的名称区
    const api_signature_t * __ptr64 signature; // 进程期生成签名的只读借用；无签名为 NULL
    uint8_t * __ptr64 arguments; // 入口保存的实参值字节区；布局及所有权见下文，不保存指针目标内容
    gaddr_t return_pc;      /* 调用指令的下一条指令；入口按实际机器字从入口栈顶读取，返回选定记录的唯一依据 */
    gaddr_t result_address; /* ret 为 INDIRECT 时的隐藏返回缓冲区地址，入口读取；无签名、void 或直接返回为 0 */
} call_pending_t;
```

```c
typedef struct call_state call_state_t;
struct call_state {
    _Alignas(8) call_pending_t * __ptr64 pending; // call 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
};
/* call 唯一权威槽；
 * 为 runtime_host_tls_t.call 字段（见 thread 的后端线程 TLS 统一布局），仅 HOST 调用路径读写同一字段。
 * 初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭逐条释放 name/arguments，再释放 pending 并清零三个字段。
 * 每个存活Uc使用本线程唯一state；不因停止、执行返回或未处理异常通知回收pending。 */
```

state 与 pending 的指针、地址和计数固定为 64 位；guest 地址只借用当前进程对象。name、arguments 及 pending 数组属于 call 自有存储。数组扩容只迁移记录条目并转移其中 name、arguments 的所有权，不重新采集实参，也不释放仍由迁移后记录持有的存储。签名图由当前调用的采集与返回格式化路径只读消费。同一真实线程按 UC 接口前提访问，不增加共享锁；跨线程 Uc 定位不转移 call 状态的所有权。

### 待返回记录与范围

call 在进入 HOOK 或原目标前为已识别调用建立记录。有签名时保存全部已声明实参；void 返回同样记录并在实际返回后打印参数，无签名时只保存名称及返回匹配信息，不猜测参数或返回类型。统一行文本见[调用结果记录](#调用结果记录)。

`arguments` 是按形参声明顺序拼接的逻辑值字节区，第 i 项偏移为此前各项 `value.type->size` 之和；布局来自本条进程期签名，不另存一份索引或 CPU。标量、浮点、指针及按值聚合均保存本次真实实参值；指针参数保存地址数值，不在入口读取所指缓冲区。ABI 通过地址间接传递的按值聚合保存其实际逻辑值字节，这与展开一个 API 指针参数的目标不同。无签名或零形参时 arguments 为 NULL。名称与参数存储都来自 common 私有堆，只服务本次返回打印，不作为 API 参数包传给实际目标。

记录只在 HOST 读写。调用准备追加记录，返回处理按返回现场 PC 匹配并消费；不保存指针目标的跨调用快照、结果标记或执行对象。调用约定清参的差异不影响返回落点：调用指令的下一条指令就是返回地址，返回现场 PC 与它比较即可确定本次调用已返回。返回时不再依赖原参数寄存器及已清理的参数栈。

分析停止、执行返回与系统未处理异常通知均保留在途记录及其自有名称、实参值，通知没有完成系统展开或结束原调用。匹配到记录后，先完成统一打印，再释放该记录的 name、arguments；丢弃其上记录时逐条释放这些存储，不补打印未观察到返回的调用。Uc 关闭时逐条释放剩余 name、arguments，再释放 pending 数组并将同一 TLS 状态的指针、计数和容量清零。Windows callback 使用同一份记录，恢复执行直接使用原保存值。

公开执行返回不改变 TLS Uc 引用及 `runtime_host_tls_t.call`，也不表示 Windows 调用结束。TLS callback 自身不建立额外的结果日志边界；其内部普通 API 仍使用本节规则。

```mermaid
sequenceDiagram
    participant D as call
    participant P as runtime_host_tls_t.call 的待返回记录栈
    participant H as HOOK / 原 Windows 函数
    participant E as env NX landing
    participant T as trace_log
    D->>P: 保存 {名称, 签名, 实参值, 返回地址, 隐藏返回指针}
    Note over D,P: void 与无签名调用同样记录；入口不打印、不展开 API 指针目标
    D->>H: 进入 HOOK 或原目标
    H-->>E: 按原 ABI 返回样本，受管落点经 NX
    E->>D: call_return：本次实际返回现场
    D->>P: 从栈顶向下找 return_pc 等于返回现场 PC 的首条记录
    opt 找到
        D->>P: 释放其上记录的自有存储，取出匹配记录
        D->>T: 保存的参数与实际返回值统一一行打印
        D->>P: 释放匹配记录的名称与实参存储
    end
```

| 项 | 规则 |
|---|---|
| 写入 | 进入 HOOK 或原目标前保存实际绑定名称、实参值与返回边界；void 返回及无签名名称调用同样记录，入口不打印 |
| 返回地址 | 调用指令的下一条指令：入口按实际机器字读取入口栈顶的返回地址，写入 `return_pc`；间接返回在入口按签名 INDIRECT 位置读隐藏缓冲区地址，写入 `result_address` |
| 消费 | runtime 恢复 HOST 后调用 `call_return(state, returned)`。从栈顶向下找第一条 `return_pc` 等于返回现场 PC 的记录；找到则丢弃其上记录（外层调用已返回，内层调用已结束），取出该记录，以保存实参与实际返回值统一打印，再释放记录自有存储 |
| 未匹配 | 没有记录的 `return_pc` 等于返回现场 PC 时（例如 Windows 调回样本 callback、异常处理落点），记录栈不变，不补打印未观察到实际返回的 API。系统未处理异常通知不清空记录 |
| 停止 | 分析停止保留在途记录，包括展开期间的停止 |

## 调用准备与日志

```c
/* 本线程在Unicorn内层退出后调用，非VEH、无项目锁。
 * 只消费api已关联的函数、handler和签名，不查导出或执行sigdb_find，不维护名称缓存。
 * GetProcAddress/LdrGetProcedureAddress沿Windows原流程，不建立解析hook或恢复原导入名。
 * context 由本次 HOST 调用帧持有，target 是样本原本要进入的实际目标。
 * 本函数选择导出函数项，保存名称、实际 ABI 实参值和返回边界到 TLS 待返回记录，再只修改 context 中的入口 PC。
 * 入口不打印，不为日志展开 API 指针目标；私有存储实际分配失败沿 common 原边界。
 * state 和 context 只借用到返回；私有存储取得可阻塞，内部取址错误不转换成参数读取失败。 */
void call_prepare(call_state_t * __ptr64 state, runtime_cpu_state_t * __ptr64 context, gaddr_t target);
/* 本承载线程、非 VEH、无项目锁；只读返回现场的 PC 与返回值。
 * runtime 传入 &runtime_host_tls_block.call；按返回现场 PC 匹配记录栈，不读取 Uc。
 * returned 仅本次借用，来自已有 runtime CPU；不新增 callback 返回采集。
 * 匹配后使用记录保存的名称、实参值和实际结果统一打印；void 返回同样消费记录。
 * 返回 void，消费记录时释放其自有名称/实参存储；日志 IO 可阻塞，不捕获内部地址错误并伪装为日志结果。 */
void call_return(call_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 returned);
```

```c
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，日志设施按可用契约使用。 */
char * __ptr64 call_format_wide(const wchar_t * __ptr64 text, uint64_t count);
```

runtime 在用户 hook 返回、Unicorn 仿真循环退出后，把当前 Uc CPU 导出为本次调用帧拥有的 GUEST CPU 现场。`call_prepare` 只修改同一现场的普通调用目标，随后正常返回 runtime；context 负责安装该现场并切换执行域。初始化由 `api_init` 登记模块通知、建立模块及符号索引，之后才允许 guest 执行。内部声明归 `runtime.h` 与 `runtime_int.h`。

| 普通调用步骤 | 现场、参数与生命周期 |
|---|---|
| 导出包装 | 每个入口保持真实原型及清栈责任；handler 按所属静态 handler 定义的 `function` 取得所属 DLL 的导出函数项 |
| 原目标定位 | 从所属静态 handler 定义的 `function` 取得函数项，再从 `function->target` 取得准确类型原函数指针；同址导出/转发别名指向同一实际地址的函数项，规则见[同址导出与转发别名规则](api.md#同址导出与转发别名规则)；不从改写后 PC 或线程 active-binding 猜测目标 |
| `call_prepare` 命中 | 保存名称、实参值及返回匹配信息后，将本次交接 CPU 的 PC 改为 `function->hook`；实际参数及返回地址留在样本原帧 |
| 包装执行与返回 | 在 GUEST 样本栈执行；返回受管代码时经 NX / landing 恢复 HOST |
| syscall | 系统调用不走普通地址查询；[syscall](syscall.md#系统调用门与服务号索引)调用 api_match_syscall，按实际 ABI 和服务号取得本模式 api_export_t，将 PC 指向其 hook 或原生门入口；只有已覆盖服务建立独立的[系统调用记录](syscall.md#系统调用记录) |

### 调用记录职责

```mermaid
flowchart LR
    target[原 Windows 目标 / COM 方法] --> match[api_match：模块范围二分，再按模块内地址二分]
    match --> log[保存名称、实参值及返回匹配信息]
    log --> select{函数项 hook 非零？}
    select -->|是| hook[保持原 ABI 进入同原型 handler]
    select -->|否| native[沿原帧进入实际目标]
    hook --> result[真实返回后 call_return 匹配<br/>保存参数与返回值统一打印]
    native --> result
```

| 调用目标 / 数据 | api 提供 | call 消费与约束 |
|---|---|---|
| 需要接管的导出 | 按[直接导出规则](../../L1-common/pe.md#导出解析)，在各 DLL 模块静态 handler 表中给出具体 HOOK、签名；装载时填入该 DLL 导出函数项 | 保持原 ABI 进入 handler；不保留业务类别枚举或普通调用参数个数 |
| 普通 API / COM 方法 | [api_match](api.md#注册与填表)按原方法地址返回对应导出函数项 | 传入原 `target`，借用 `name / signature / hook`；共用一次匹配 |
| `hook != 0` | 已登记的同原型入口 | 进入该入口 |
| `hook == 0` | 纯日志函数项 | 按 SDK 签名记录后直接执行原 `target`，不增加空转发 |
| WMI / DXGI 方法 | 初始化时取得固定地址，见[方法绑定与地址查询](api.md#方法绑定与地址查询) | 共用参数、返回与干预日志；This 只打印对象地址，不展开 vtable |
| WMI 结果视图、枚举状态 | 由 [COM 接口 handler](../handler/wbem/wbem.md#com-接口-handler)消费 | call 不读取；不在创建、连接或释放对象时重新取得方法 |

## 同原型 HOOK 完成一次调用

同原型 handler 通过本次绑定的原目标保留真实调用，并在调用前或实际返回后执行所属任务。原调用的权限、参数失败沿原结果返回；依赖成功结果的处理在成功分支执行。下面的返回箭头只表示原函数实际返回的路径，成功后不返回的原函数不会执行返回后的任务；具体模拟及重定向路径由所属 handler 契约定义，见[handler 的原调用职责](../handler/handler.md#定位)。

```mermaid
sequenceDiagram
    participant E as runtime / emu
    participant D as call
    participant H as 具体 API 或 COM HOOK
    participant W as 原 Windows 函数
    participant S as 所属模块 / trace
    E->>E: hook 已返回、内层已停，把当前 CPU 导出为本次交接 CPU 现场
    E->>D: emu 已停，本次确定的原目标及调用输入
    D->>D: api_match 取得导出函数项；保存名称、实参值及返回边界，压入 TLS 待返回记录；入口不打印
    D-->>E: 调用准备结束，同一 CPU 现场包含实际入口
    E->>H: context 安装现场并进入 GUEST 域
    H->>H: 真实形参；经所属静态 handler 定义的 function 取得导出函数项及其原目标
    alt 原调用或重定向
        H->>W: 使用实际类型实参直接调用
        opt 原 API 内回调
            W->>E: 回调原指针命中 NX
            E->>E: 当前执行边界的 Uc 内部循环执行回调
            E->>W: 恢复样本环境，继续原调用
        end
        W-->>H: 真实返回值、输出和当前 Windows 错误
        alt 原调用成功
            H->>S: 消费成功结果、提交受影响状态；干预动作同步记录
        else 原调用失败
            H->>H: 沿原接口保留失败结果；成功依赖任务不执行
        end
    else 模拟
        H->>S: 生成既定结果、更新状态；同步记录模拟动作
    end
    H-->>E: 按原 ABI 返回；受管落点经 NX
    E->>D: call_return：返回 PC 匹配则以保存参数及实际返回值统一打印
    E->>E: 从实际返回现场继续仿真
```

HOOK 的 C 帧保留在样本栈上；原 API、回调前后的执行以及结果处理均使用样本环境。真实形参、必要的原请求和局部返回值共同表达本次业务。公开分析停止时，Windows 在途调用帧保留在 GUEST 栈上，待返回日志记录仍由 `runtime_host_tls_t.call` 持有；记录由实际调用结束后的现场消费；系统未处理异常回调通知 Python 时，不据此认定调用完成或丢弃记录。完整线程上下文交接见 [runtime](../context/context.md#线程上下文切换)。

对于内存保护、延时、反调试、画像输出及 UI 自动确认等干预，具体 HOOK 在消费完本次输出和状态后，直接调用 `trace_log`（格式约定见[干预行为日志的输出约定](#干预行为日志的输出约定)），打印动作、必要的前后值和有效完成量；不打印本次调用的返回值，返回值由真实返回后的统一 API 日志给出。日志值来自准确原型的形参及局部返回值；没有取得的原值直接省略，不为日志额外执行原 API。干预日志不依赖 SDK 签名，按实际干预记录。

HOOK 不保存或恢复 LastError、TEB.LastStatusValue。handler 内部辅助操作属于本次 API 处理；模拟或重定向需要设置错误值时，直接写入当前真实环境。私有资源按实际取得时点和所有权处理。

内存 HOOK 在返回样本前完成结果消费、我方输出修正和 region 提交；成功、部分完成与失败的提交时序、Protect 收束、SEC_IMAGE 去 X 以及样本原有保护与普通模块行为的边界归 [memory](../handler/memory_hook.md#内存-api-处理)。原调用或回调产生的原生异常沿 Windows 搜索、继续及展开，不捕获后转为返回值或后端 fatal，也不重放调用。

UI 的直接确认结果及保留真实回调的确认消息由 [ui](../handler/ui.md#ui-自动确认) 承担。call 不运行 GUI 策略，不合成 DLGPROC 或 TaskDialog 的生命周期与返回值。

Suspend/Resume 按普通原生调用路径经同一线程上下文切换恢复调用方的 GUEST 实际现场、独立栈和线程环境，再进入同原型 handler。Suspend 原调用成功后，handler 将真实 HOST CONTEXT 保存到目标线程身份记录，再安装 Uc 表示的 GUEST；Resume 则先从该记录恢复 HOST CONTEXT（含硬件调试组）及既有 HOST 环境，再调用原入口，Windows 实际恢复后继续仿真。挂起计数和实际结果由 Windows 决定。受管 Get/Set 在 [thread handler](../handler/thread.md#控制流操作时序) 内直接读写目标 Uc CPU。样本的异常、继续、展开及线程退出/终止入口经 runtime 恢复样本环境和原调用帧后直入 Windows。

## 参数格式化

API 名称、参数及返回值在实际返回时合为一行。日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h) 和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。指针目标在 API 返回语义允许观察时按已知内容布局展开；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。联合体统一只显示原始字节，不打印成员解释。类型和布局只用于内部解码。

### 日志解析与签名

| 名称 / 签名条件 | 参数与待返回记录 | 实际调用 |
|---|---|---|
| 调用入口 | 普通目标经 api_match 借用普通函数项；syscall 经 api_match_syscall 借用服务号项；两者均使用 api_export_t 的 name / signature | 各模式的 hook 分别选择同原型入口和门参数入口；syscall_prepare 对未覆盖或 hook 为 0 的项准备原生门，未覆盖项不建立日志记录 |
| 已识别名称、无签名、无 handler | 入口保存名称和返回地址；实际返回只打印名称，无括号，不猜参数或返回类型 | 原目标正常执行 |
| 已识别名称、无签名、有 handler | 入口保存名称和返回地址；实际返回打印名称行 | 仍执行既定干预 |
| 参数中的函数指针 | `api_match` 命中显示 `api_export_t.name`（无签名也显示），未命中只显示地址 | 不改变调用 |

```text
入口：按生成 ABI 位置取出逻辑实参值 → 保存到线程 TLS 待返回记录
├── 标量、浮点、指针：保存数值或地址；不展开 API 指针目标
├── 按值聚合：保存实际逻辑值字节；不保存完整 CPU 或栈副本
└── 名称、返回地址及隐藏返回缓冲区地址：随本次记录保留

实际返回：匹配记录 → 保存的实参值 + 当前实际返回值 → 统一格式化打印
└── 按 API 返回语义观察有效指针内容；打印后释放记录自有存储
```

### 参数格式化的局部类型

```c
/* HOST 本次格式化独占；无跨线程共享，扩容只转移自有文本，不取得 guest 数据所有权。 */
typedef struct text {
    char * __ptr64 data;                 // put 取得/扩容的私有字节区；格式化读取，本次调用结束释放
    uint64_t length, capacity;    // put 维护已写长度/分配容量；本次文本构造消费
} text_t;
/* 只在入口采集借用本次已导出的 GUEST CPU 及原参数区；实际 CS 给出 x86/AMD64 模式，生成签名给出具体调用约定、值宽度和位置。
 * 普通参数在替换目标前取值保存；syscall使用R10/RDX/R8/R9及原RSP+0x28，
 * x86使用EDX+8或EDX。
 * 只读已有CPU及相关内存；内存以完整64位指针memcpy，不驱动现场安装或参数传递。 */
typedef struct abi_source {
    const runtime_cpu_state_t * __ptr64 cpu;     // runtime 已导出的入口 CPU，只借用至本次采集结束，不写入 pending
    gaddr_t stack;                      // 普通调用/门准备提供的实际栈参数区锚点，value_fetch 消费
    bool syscall;                      // 调用路径写入；选择原门寄存器取值，不影响实际调用
} abi_source_t;
typedef enum value_place_kind {
    VALUE_PLACE_FRAME,                 // 待返回记录已保存的实参值或本帧取出的返回值
    VALUE_PLACE_GUEST,                 // guest 地址上的对象：指针目标、间接返回对象
} value_place_kind_t;
/* 当前格式化帧访问一个值的两种位置：FRAME 读本帧字节区，GUEST 读 guest 内存。
 * 只借用至本次格式化返回；FRAME 可借用 pending 的实参值，位置视图自身不保存到 pending。 */
typedef struct value_place {
    value_place_kind_t kind;           // 本次构造选择有效位置；读取路径逐项消费
    const uint8_t * __ptr64 bytes;     // FRAME：本帧字节区；GUEST 不使用
    gaddr_t address;                    // GUEST：完整 guest 地址；FRAME 不使用
} value_place_t;
```

### 参数观察和格式化的内部声明

采集从本次 GUEST CPU 的 CS 及 SP 确定模式与参数区，具体调用 ABI 的寄存器和栈位置由目标生成签名给出；这些普通字段操作不另建访问函数。

下列函数在 HOST、无项目锁、非 VEH；入口只按 ABI 取得实参逻辑值，返回格式化使用保存字节及实际返回现场。私有存储取得、日志写入可能同步阻塞，不执行 guest，不为日志改变实际参数传递。字段和指针目标的观察须满足下文的 API 返回语义，不能由声明类型单独推导。普通调用与系统调用共用本页的入口采集及统一格式化实现；两者仍分别持有自己的待返回队列。

```c
/* runtime_int.h；实现在 call.c，普通调用及 syscall 入口共同消费。
 * cpu/stack 只借用本次入口；syscall 选择原门寄存器，signature 为进程期只读借用，无签名时调用方不调用本函数。
 * 返回按声明顺序拼接的逻辑实参值；零形参返回 NULL。只保存指针数值，ABI 间接按值对象按逻辑值采集。
 * 存储由调用方待返回记录接手，匹配消费、丢弃或关闭时 common_free；实际分配失败沿 common 边界。 */
uint8_t * __ptr64 call_capture_arguments(const runtime_cpu_state_t * __ptr64 cpu,
    gaddr_t stack, bool syscall, const api_signature_t * __ptr64 signature);
/* runtime_int.h；实现在 call.c，普通调用与 syscall 真实返回共同调用。
 * name、signature、arguments 借用至同步打印结束；无签名只打印名称，void 不读取返回值。
 * arguments 为上面入口保存的逻辑值，result_address 为隐藏返回缓冲区地址，普通直接返回及 syscall 为 0。
 * returned 借用已有实际返回 CPU，不恢复入口寄存器或重读旧参数栈；不取得这些对象所有权。
 * 只在匹配到实际返回时调用；本函数不弹出记录，调用方打印后释放记录的自有存储。 */
void call_log_complete(const char * __ptr64 name, const api_signature_t * __ptr64 signature,
    const uint8_t * __ptr64 arguments, gaddr_t result_address,
    const runtime_cpu_state_t * __ptr64 returned);
```

```c
/* runtime/api/call.c 的文件私有声明。 */
/* 指针目标最多展开层数；更深的指针只打印地址。 */
#define CALL_FORMAT_POINTER_DEPTH 2
/* 追加借用 s 的 n 字节并更新 o；必要时扩容自有文本。 */
static void put(text_t * __ptr64 o, const char * __ptr64 s, uint64_t n);
/* 按日志约定追加十六进制值；只修改本次文本。 */
static void put_hex(text_t * __ptr64 o, uint64_t value);
/* 追加有符号整数文本；不修改来源值或执行状态。 */
static void put_signed(text_t * __ptr64 o, int64_t value);
/* 追加浮点数值文本，按已有格式处理特殊值；不安装 guest FP 状态。 */
static void put_float(text_t * __ptr64 o, double v);
/* 按字符宽度从 guest 地址读取 NUL 结尾字符串并转义追加；unit 为 1 或 2 字节代码单元，limit 为读取上限。 */
static void put_string(text_t * __ptr64 o, gaddr_t address, uint64_t unit, uint64_t limit);
/* 解码借用的 x87 值为日志数值；不修改 guest 浮点现场。 */
static double x87_to_double(const BYTE *r);
/* 按 location 的片段把顶层值取入 frame：片段按 value_offset 填放，寄存器与向量片段取自 source->cpu，
 * 栈片段从 source->stack 锚点读取 guest 内存；size 为内容大小，INDIRECT 时为指针宽度；不修改 CPU。 */
static void value_fetch(const abi_source_t * __ptr64 source, const api_abi_location_t * __ptr64 location,
                        uint64_t size, uint8_t * __ptr64 frame);
/* 从 place 的 offset 处读 size 字节到 out；FRAME 与 GUEST 都直接 memcpy，不建立通用读取封装。 */
static void place_read(value_place_t place, uint64_t offset, void * __ptr64 out, uint64_t size);
/* 按生成字段的有效位数解释有符号值，包含位域；纯值转换，不访问 guest。 */
static int64_t sign_extend(uint64_t v, uint64_t bits);
/* 按 api 已登记的名称/地址追加函数指针表示；不调用该地址、不延长模块寿命。 */
static void put_function(text_t * __ptr64 o, gaddr_t address);
/* 对本次 API 返回语义允许观察的值，按生成布局分派打印：标量、指针、字符串、函数指针、结构体、联合体原始字节、固定数组；
 * API_VALUE_UNION 按 type->size 输出整个对象，不遍历字段或解引用其中的位模式；
 * depth 限定指针目标展开层数；内部非法读不转换为文本。 */
static void format_value(text_t * __ptr64 o, value_place_t place, const api_value_type_t * __ptr64 type, unsigned depth);
/* 按生成字段偏移打印结构体成员：匿名结构直接展开，匿名联合体只输出整体原始字节，
 * 位域在同一存储单元内按位偏移与宽度提取。 */
static void format_record(text_t * __ptr64 o, value_place_t place, const api_value_type_t * __ptr64 type, unsigned depth);
/* 从保存的 arguments 中取得第 index 个实参并追加到 line；长度形参也使用保存值。
 * 指针目标的观察按实际 API 返回语义；returned 只借用本次实际结果，不从中取入口实参。 */
static void format_argument(text_t * __ptr64 line, const uint8_t * __ptr64 arguments,
    const api_signature_t * __ptr64 signature, unsigned index,
    const runtime_cpu_state_t * __ptr64 returned);
/* 入口复制绑定名称、保存实参值及返回边界，追加待返回记录；不打印，不跨调用借用函数项。 */
static void record_call(call_state_t * __ptr64 state, const api_export_t * __ptr64 function,
    const abi_source_t * __ptr64 source, gaddr_t return_pc);
/* 将实际返回值追加到同一行；DIRECT 从 returned 取值，INDIRECT 读 result_address；void 不追加返回值。 */
static void log_result(text_t * __ptr64 line, const runtime_cpu_state_t * __ptr64 returned,
    const api_signature_t * __ptr64 signature, gaddr_t result_address);
```

### 返回时统一打印

API 日志统一在实际返回时打印 `函数名(参数内容, ...) 返回=<值>`；void 返回打印名称与参数，不追加返回值。入口只把实际名称、逻辑实参值及返回匹配信息保存到本线程 TLS 待返回队列，不打印参数，不展开 API 指针参数的目标。系统调用遵循同一输出时序，入口取值仍使用其原门寄存器和原参数区。

有签名时，入口按生成的位置图采集全部已声明实参；无签名时只保存名称及返回匹配信息，实际返回只打印名称，不带括号，不把未知参数表示为零参数。原调用和业务 HOOK 按既定流程执行，记录不驱动参数传递。句柄保存其原值，返回打印按声明宽度解释；指针参数保存地址，不保存其目标的入口内容快照。

`call_capture_arguments` 在实际入口消费 CPU 和参数栈，AMD64 系统调用首参从 R10 取值。返回时的 `format_argument` 使用记录保存的逻辑值，字符串长度关联也从保存的形参值取得，不再从返回 CPU 或旧栈重取入口实参。直接返回值从已有实际返回 CPU 读取，间接返回值使用入口保存的隐藏缓冲区地址。生成布局见[ABI 位置与取值](api.md#abi-位置与取值)。

参数是否是地址、整数形式名称、缓冲区及其可观察范围，由本次实际 API 语义决定。类型图只说明布局，不单独授权解引用。指针内容统一在返回打印时观察：输出只读取该返回结果已交付的有效部分，按实际长度和单位解释；失败或异步请求尚未完成时，不把未交付的输出当作已初始化对象展开，只打印已保存的实参值及返回结果。返回前已结束生命周期的输入目标也不由保存地址重新取得所有权。这里不增加参数合法性预查、读权限探测或用于日志的系统代读。参数方向的含义见 [Microsoft SAL](https://learn.microsoft.com/en-us/cpp/code-quality/understanding-sal)，异步返回与输出完成的区别见 [ReadFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-readfile)。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_vlog` 直接调用 `QueryPerformanceCounter` 取得真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](../handler/time.md#时间视图与纯延时) 的时间改写影响。两种 ABI 均在本次普通日志调用帧中按系统真实原型读取 QPC，不增加计数器包装或 HOST 查询。

`t` 可用于跨线程时间对齐，但不建立全局调用顺序。不同线程的计数相差至多一个 tick 时，不能据此确定严格先后；一个 tick 等于 `1 / QueryPerformanceFrequency` 秒，见 [Microsoft QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。正文由调用处按需要打印。格式示例（时间戳对应返回后的写入时刻）：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL") 返回=0x7ffb5a2a0000
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect") 返回=0x7ffb5a2c0000
[tid=4812 t=48213377530] GetProcAddress(0x7ffb5a2a0000, #12) 返回=0x7ffb5a2c0100
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40) 返回=0x1f0000
[tid=4812 t=48213378950] CreateThread(NULL, 0x0, 0x401530, NULL, 0x0, NULL) 返回=0x88
[tid=4812 t=48213379204] SetUnhandledExceptionFilter(0x7ffb5a2c4e10(UnhandledExceptionFilter)) 返回=NULL
[tid=4812 t=48213379377] SetFilePointer(0x84, -16, NULL, 0x2) 返回=0x100
```

| 参数内容 | 格式化文本 |
|---|---|
| 有符号整数 | 按声明宽度解释的十进制数值，保留符号 |
| 无符号整数 / 句柄 | 按声明宽度解释的 `0x` 小写十六进制，不补零 |
| NTSTATUS / HRESULT | `0x` 加 8 位小写十六进制，如 `0xc0000005`、`0x80070005` |
| 浮点 | 实际浮点数值；非有限值为 NaN、Infinity、-Infinity |
| 空指针 | NULL |
| ANSI / UTF-16 字符串指针 | `"内容"` / `L"内容"`；ANSI 经 Windows ACP 转为 UTF-8；不为日志转码设计失败或默认输出 |
| 字符串类参数的值非零且小于 0x10000 | `#n`（n 为十进制值），不解引用；覆盖 GetProcAddress 序号、MAKEINTRESOURCE 等整数形式名称 |
| ANSI_STRING / UNICODE_STRING | 保留各成员，Buffer 按本次 Length 展开为字符串，MaximumLength 不充当内容长度 |
| 结构体及其指针 | `{成员=值, ...}`；嵌套结构和指向已知结构的指针继续按布局展开 |
| 联合体及其指针 | 按目标 ABI 的完整对象大小，以地址递增顺序输出原始字节，如 `[01 00 00 00 00 00 00 00]`；每字节两位小写十六进制、以空格分隔，包含对象内填充；不遍历成员、不识别有效成员、不解引用其中的指针位模式 |
| 位域 | 按 bit_offset / bit_size 提取并按成员有无符号解释数值 |
| 固定字符数组 / 其它固定数组 | 带引号字符串 / `[元素值, ...]`，按声明的实际元素数读取 |
| void 指针 / 不完整类型目标 | `0x` 小写十六进制地址 |
| 函数指针 | `0x` 小写十六进制地址；取得导出函数项名称或所属模块直接导出名时附 `(名称)`，名称来源归[日志解析与签名](#日志解析与签名) |

复杂结构参数可按层级阅读；下例为 x64 `NtOpenFile` 的对象属性参数，实际日志在同一行打印，字符串内换行转义为 `\n`：

```text
{
  Length=0x30,
  RootDirectory=0x0,
  ObjectName={
    Length=0x18,
    MaximumLength=0x1a,
    Buffer=L"\\??\\C:\\a.txt"
  },
  Attributes=0x40,
  SecurityDescriptor=NULL,
  SecurityQualityOfService=NULL
}
```

成员和数组元素沿 SDK 布局按字节偏移读取并格式化；联合体按其 `api_value_type_t.size` 显示整个对象的原始字节，不按重叠成员解释。该规则同时用于参数、返回值、结构体内嵌、数组元素和匿名联合体；匿名结构仍展开子成员，匿名联合体保留为一个无成员名的字节块，不平铺其成员。指针地址从保存的实参值读取后，只有本次 API 返回语义允许观察目标时，才对已知结构体、联合体或数组以 GUEST 位置递归格式化；联合体到其对象字节为止。展开层数最多为 `CALL_FORMAT_POINTER_DEPTH`；更深的指针只打印地址，不写环引用标记。每个成员按实际布局读取。

指针指向的结构体按成员读取，嵌套记录和非字符数组逐项展开。位域读取所在存储单元后按位偏移和宽度提取。固定字符数组按一个字符串显示。NUL 结尾的字符串指针按字符宽度读取，到第一个 NUL 结束。计数字符串分别读取 `Length`、`MaximumLength` 和 `Buffer`，非空 `Buffer` 依赖 `Length` 确定内容长度。字段取址使用所在位置（本帧字节区或 guest 内存）的偏移和布局宽度，不附加可读性预检。

参数的 ABI 采集与内容格式化分处入口和返回两个时点。入口取得逻辑实参值写入本次 pending 的自有字节区；返回从保存值起步，按实际 API 返回语义观察目标内容。字段宽度由生成的目标 ABI 布局决定，完整地址用于实际读取，不经过 common 观察或复制协议。函数指针名称在返回格式化时经 api 模块符号索引识别。行缓冲随内容增长，结构体层级和字符串不作固定截断；入口不形成跨调用的格式化文本。`call_format_wide` 提供本次 UTF-16 文本格式化，调用方使用后 common_free。

字符串内容中的引号、反斜杠及控制字符生成可读转义，UTF-16 孤立代理项保留为 `\uXXXX`；格式化文本直接打印。普通 API 日志无需专用 handler。

## 真实返回现场

`call_return` 在同步调用期间只读借用 runtime 已有的 `runtime_cpu_state_t`，按生成位置片段从已有 GPR、XMM/YMMH、FXSAVE 逻辑 ST0 取值。不新增返回现场采集、CPU 副本或 XSTATE 安装。返回值类型与位置见 [ABI 位置与取值](api.md#abi-位置与取值)。

入口处在调用原目标前按签名 ret 的 INDIRECT 位置从入口现场读到隐藏返回指针，pending 保存该地址及本次实参逻辑值。返回时按该地址读取对象；不保存读取成功标记。暂停及系统未处理异常通知保留地址，匹配返回完成打印或 Uc 关闭时随记录结束借用，不保存指针目标内容快照。

日志在所属执行域内完成；待返回记录仍按[待返回记录与范围](#待返回记录与范围)匹配、弹出与失效。TLS callback 按同原型直接调用，普通返回及 Windows 展开沿系统真实帧执行，不采集日志返回寄存器或建立 callback leave/post/abandon 协议。TLS 内普通 API 到达通用日志边界时照常记录。

## 调用结果记录

调用返回样本后，`call_return` 匹配 TLS 队列，使用本次保存的名称、实参值及实际返回现场，通过 `call_log_complete` 统一打印一行。返回值按签名 ret 布局及[返回时统一打印](#返回时统一打印)中的格式解释；void 只省略返回值，不省略参数日志。无签名调用仅打印保存的名称。示例：

```text
[tid=4812 t=48213378122] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40) 返回=0x1f0000
[tid=4812 t=48213380475] NtClose(0x9c) 返回=0xc0000008
[tid=4812 t=48213381251] CloseHandle(0x84) 返回=1
```

参数中的指针目标依本次返回状态、实际长度和 API 语义观察，不因声明为结构体或字符串指针就自动展开。保存的是入口实参值；若对象在原调用中被修改，返回日志观察到的是返回时允许消费的内容，不宣称它是入口对象快照。SDK 中可识别的参数方向与长度供实际内容解释使用，不参与原 API 的合法性判断，不为日志改变调用结果。

返回值从调用返回样本时的现场读取，位置由生成的 ABI 描述决定。普通调用约定下，x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 整数、指针与 STATUS 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。x86 vectorcall 的标量浮点返回取 XMM0；向量与同质聚合按生成描述读取对应的向量寄存器或分片，不套用普通 x86 的 ST0 规则。

普通 API 的统一日志只由 `call_return` 匹配到真实返回后经 `call_log_complete` 写出；成功后不返回或尚未返回的调用不补造返回日志。待返回记录的建立、匹配、停止及未处理异常通知时的保留、Uc 关闭时的回收，由[待返回记录与范围](#待返回记录与范围)统一定义。

## 干预行为日志的输出约定

本节记录调用方（具体 handler）交付给通用日志的干预文本格式与示例；common 只接收最终文本，不读取 SDK 参数、不匹配返回帧或解释异常，也不查询 Uc、pending 或具体策略（见 [trace 的职责与输出](../../L1-common/trace.md#职责与输出)）。调用参数和结果的完整格式、递归展开、字符串转换及记录保留见[返回时统一打印](#返回时统一打印)、[调用结果记录](#调用结果记录)与[待返回记录与范围](#待返回记录与范围)；系统未处理异常通知的字段、触发条件和 pending 保留归 [exception 的通知](../exception.md#未处理异常通知)。DLL 启动入口改写事件由 [loader 的 RUN 初始化流程](../../L3-loader/init.md#dll-启动入口改写事件)产生，仍使用 trace 的通用前缀与同步写入。

具体 HOOK 完成模拟或参数改写，并消费完本次输出及状态后，调用 `trace_log` 打印动作、必要的前后值和有效完成量；不打印本次调用的返回值，返回值由真实返回后的[统一 API 日志](#调用结果记录)给出。格式示例：

```text
[tid=4812 t=48213382002] VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20
[tid=4812 t=48213382404] Sleep 延时改写：1000ms 改为 50ms
[tid=4812 t=48213382505] IsDebuggerPresent 模拟
[tid=4812 t=48213382706] IWbemClassObject::Get 画像生成：Win32_Processor.Name=L"12th Gen Intel(R) Core(TM) i9-12900K"
```

调用处使用本次真实类型的局部值，打印必要的原请求、实际目标、改写值及有效完成量；参数日志已表达的内容无需重复。干预行使用具体 handler 的格式串，结构体保留成员名，不输出参数内存地址。time 的时间值、计数与时长使用十进制，NTSTATUS 使用 `0x` 加不补零的小写十六进制；这些干预行不经过统一 API 行的类型格式化。没有取得的原值，以及接口未提供的完成量，均直接省略；不为日志额外调用原 API。WMI / DXGI 方法 handler 用同一干预行记录本次改写内容，返回值由返回后的统一 API 日志给出。WMI 的 BSTR 值按 `SysStringLen` 给出的代码单元数转义，保留内嵌 NUL。

调用与干预日志始终开启；干预日志不依赖 SDK 签名，在动作实际完成时同步写入；API 名称、参数与结果在真实返回匹配时统一同步写入，不改变 trace 的写入接口。

UI 自动确认的行为归 [ui](../handler/ui.md#ui-自动确认)。直接确认通过 `trace_log` 记录选定按钮；真实模态调用在成功投递后记录确认请求，原 API 实际返回后的统一 API 日志记录参数和返回结果。两种日志均按真实完成边界写入，不把消息已投递表达为调用已完成。

## 状态、所有权与期限

- 本线程 HOST 后端块只有一份 `runtime_host_tls_t.call`，与本线程唯一 Uc 的生命周期配对；pending 数组由 call 私有分配并在扩容时更新，Uc 关闭时 `common_free` 后清零。只有 HOST 调用路径读写该状态，GUEST handler 不借用、不改写。
- 每条 pending 保存本次名称、入口逻辑实参值及返回边界；name、arguments 是 call 自有存储，signature 借用进程期生成签名。不保存指针目标内容快照或导出函数项；匹配打印后、丢弃时或 Uc 关闭时逐条释放自有存储。
- 返回格式化文本（text_t）、返回值临时字节区与 value_place_t 只活在本次格式化帧内；入口实参字节区由 pending 持有至消费。位置视图和 CPU 借用不写入 pending。
- API 统一行由真实返回匹配路径唯一写出，干预动作行由所属 handler 写出；入口只保存数据，不设重复输出或去重标记。

## 失败边界

- 签名缺失或 handler 缺失不是失败：按[日志解析与签名](#日志解析与签名)记录名称或只写名称行，原目标照常执行。
- 内部取址、位数或上下文错误不转换为参数读取失败、成员占位文本、不可读文本或默认值，也不捕获内部错误伪装为日志结果。
- 入口实参按真实 ABI 和生成布局直接取值保存，指针目标内容只在返回语义允许观察时读取；不为日志执行参数或权限预查。私有分配失败沿 common 边界，日志 IO 可阻塞，内部错误不伪装为日志结果。
- 停止、执行返回与未处理异常通知不丢弃 pending；返回现场 PC 未匹配任何记录的返回地址时记录栈不变，不补打印未观察到实际返回的 API。
