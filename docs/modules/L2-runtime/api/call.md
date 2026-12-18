# 调用准备与 API 日志

本文定义调用准备契约；本页对应实现文件 `src/backend/runtime/api/call.c`；外部接口归 runtime.h，内部声明归 runtime_int.h。参数格式、SDK 签名和同原型 HOOK 行为由各自所属模块定义，执行域切换见 [runtime](../runtime.md)。

## 类型与接口

### 待返回记录与状态内部声明

```c
/* call 私有记录：本线程 call_thread_state 持有 LIFO；只有 call 改写计数、容量及 reported。
 * 分析返回及未处理异常通知均保留在途记录；真实返回消费，Uc 关闭时回收。 */
typedef struct call_pending {
    _Alignas(8) const api_signature_t * __ptr64 signature; // 入口写入生成签名借用；返回解码读取，记录不拥有签名图
    gaddr_t return_pc, entry_sp; // 入口/门准备写入；call_return 用于匹配真实完成，随记录失效
    gaddr_t result_address; /* 仅间接返回有效；入口读取、真实返回消费，随本条记录失效。 */
    /* reported 由干预日志设置并由返回路径去重；其余由入口写入、返回匹配读取。
     * code64 为实际 ABI，direct_syscall 区分门返回边界。 */
    uint8_t reported;       /* call_log_result置位，实际返回据此避免重复结果行。 */
    uint8_t code64;         /* 本次真实调用ABI，返回匹配及签名解码消费。 */
    uint8_t direct_syscall; /* 区分系统门的原SP/续行匹配；不是独立完成状态。 */
} call_pending_t;
```

```c
typedef struct call_state call_state_t;
struct call_state {
    _Alignas(8) call_pending_t * __ptr64 pending; // call 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
};
/* call 唯一权威槽；仅 HOST 编译定义。GUEST 经 runtime_thread_tls 和 HOST 字段布局访问同一槽。
 * TLS 内直接存放该状态，初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭释放 pending 并清零三个字段。
 * HOST把&call_thread_state交给call_prepare/return；GUEST的call_log_result经TLS根和字段布局
 * 访问同一对象，只标记实际栈顶reported，格式化和IO仍在当前ABI真实调用帧完成。
 * 每个存活Uc使用本线程唯一state；不因停止、执行返回或未处理异常通知回收pending。 */
extern __declspec(thread) call_state_t call_thread_state;
```

### 调用准备与日志公共声明

```c
/* 本线程在Unicorn内层退出后调用，非VEH、无项目锁。
 * 只消费api已关联的函数、handler和签名，不查导出或执行sigdb_find，不维护名称缓存。
 * GetProcAddress/LdrGetProcedureAddress沿Windows原流程，不建立解析hook或恢复原导入名。
 * context 由本次 HOST 调用帧持有，target 是样本原本要进入的实际目标。
 * 本函数选择绑定、记录参数和待返回项，然后只修改 context 中的入口 PC。
 * state 和 context 只借用到返回；同步日志 IO 可能阻塞。日志设施按可用契约使用，
 * 内部取址错误不转换成参数读取失败。 */
void call_prepare(call_state_t * __ptr64 state, runtime_cpu_state_t * __ptr64 context, gaddr_t target);
/* 本线程在 Unicorn 仿真内层退出后调用本函数。调用方不持项目锁，且不在 VEH 回调中执行。
 * 本函数只记录已经准备好的系统调用，不负责选择目标或建立门帧。
 * binding 来自服务号表，arguments 为原始栈参数视图，context 的 SP 为实际封装 / 系统门入口 SP。
 * 不选择普通 hook，不修改 PC；按门寄存器与原参数区格式化并登记实际返回边界。
 * continuation 是真实门续行 PC；不取得 binding/参数区所有权，日志 IO 可阻塞，设施按可用契约使用。 */
void call_log_syscall(call_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 context,
                     const api_binding_t * __ptr64 binding, gaddr_t arguments, gaddr_t continuation);
/* 本承载线程、非 VEH、无项目锁；只读实际现场的 PC/SP 与返回值。
 * runtime 传入 HOST 后端 TLS 的 &call_thread_state；按实际返回现场消费记录，不读取 Uc。
 * returned 仅本次借用，来自已有 runtime CPU；不新增 callback 返回采集。
 * 返回 void，只修改本线程 pending；结果日志 IO 可阻塞，不捕获内部地址错误并伪装为日志结果。 */
void call_return(call_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 returned);
```

```c
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，日志设施按可用契约使用。 */
char * __ptr64 call_format_wide(const wchar_t * __ptr64 text, uint64_t count);
```

```c
/* HOST/GUEST 本线程真实调用帧、无项目锁、非 VEH；借用 format/变参至同步写入结束。
 * 标记同一 HOST TLS state 的栈顶 reported；没有待返回记录时只写干预行。
 * trace 同步 IO 可阻塞；不执行 guest、不等待 API 完成。日志设施按可用契约使用，
 * 不改变原 API 返回值，也不取得日志句柄或待返回数组所有权。 */
void call_log_result(const char * __ptr64 format, ...);
```

## 源文件、类型与接口

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/call.c](../../../../src/backend/runtime/api/call.c) | 调用准备、门参数日志、真实返回及格式化接口；runtime 调用 |
| [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h) | [src/backend/runtime/api/call.c](../../../../src/backend/runtime/api/call.c) | `call_state_t`、`call_pending_t` 与数组访问；入口写记录，真实返回消费，Uc 关闭回收 |
| [src/backend/runtime/api/call.c](../../../../src/backend/runtime/api/call.c) | [src/backend/runtime/api/call.c](../../../../src/backend/runtime/api/call.c) | `text_t`、`chain_t`、`abi_source_t`、`value_source_t` 和局部枚举；本次参数格式化使用 |

普通调用准备选择实际目标，按原 ABI 记录参数，并修改本次 GUEST CPU 入口。系统调用日志只观察 syscall 已准备的入口及原参数。两者均不安装现场或执行 Windows 调用。

本文的 frame 指一次实际函数调用在栈上保留的真实调用帧；待返回日志由 call 的本线程 HOST 后端 TLS 中唯一 call_state 持有，不另设执行范围对象。landing 是 NX 异常返回后的恢复落点，在 VEH 外恢复 HOST 续行。

阅读顺序：[调用接口](#接口) → [同原型调用时序](#同原型-hook-完成一次调用) → [参数观察](#日志解析与签名) → [待返回状态](#待返回状态与接口)与[消费范围](#待返回记录与范围) → [干预结果标记](#干预结果标记)。

## 函数控制流交接图

调用准备和返回记录在 HOST 执行；同原型 handler 在 GUEST 的真实 API 调用帧内执行。`call_thread_state` 位于本线程 HOST 后端 TLS，唯一持有 call_state 和待返回记录数组。Windows callback 继续使用这份记录；一次公开执行调用只借用已有状态，不建立日志范围或记录基线。

```mermaid
flowchart TD
    STATE["HOST：runtime_execute<br/>HOST 后端 TLS → call_thread_state"] --> PREP["runtime_execute 内部循环：普通目标取指退出<br/>call_prepare(state, cpu, target)"]
    PREP --> MATCH["api_match(target)"]
    MATCH --> LOG["log_call<br/>value_source_bind / format_argument<br/>→ trace_log；追加 call_pending_t"]
    LOG --> PC["本次 CPU 输入 PC = hook 或原 target"]
    GATE["实际系统门指令退出<br/>syscall_prepare 已选定门 / syscall_hook<br/>call_log_syscall → log_call"] --> ENTER
    PC --> ENTER["context_transfer<br/>安装已准备的 GUEST 现场"]
    ENTER --> HANDLER["GUEST：同原型 handler<br/>原 API 或固定策略；本帧干预、日志及资源收尾"]
    HANDLER -->|明确结果日志| MARK["call_log_result：直接标记栈顶 reported<br/>trace_vlog"]
    MARK --> RET["沿原 ABI 返回，或 Windows callback / 展开"]
    HANDLER --> RET
    RET --> NX["实际返回 / NX → 恢复 HOST<br/>原 HOST 流程导入实际 CPU"]
    NX --> RETURN["call_return<br/>按实际 ABI、SP、PC 消费 pending<br/>未 reported 的实际返回值 → trace_log"]
    RETURN --> LOOP["runtime_execute 内部循环 继续仿真或停止返回"]
    EXCEPT["系统未处理回调 → 同一切换进入 HOST<br/>UC_ERR_EXCEPTION 通知 Python"] --> KEEP["保留 pending 与在途 GUEST 帧<br/>通知不表示真实调用已经结束"]
```

格式化按真实 ABI 和已有输入直接取值，内部错误不得转换为观察失败或字段占位文本。HOST 直接读取 `call_thread_state`；GUEST 的 `call_log_result` 经 [后端 TLS 定位](../thread.md#后端-tls-定位)取得同一权威字段，使用统一内部指针与布局访问本次所需数据。日志不保存另一份 state 定位、执行对象或句柄副本；停止、执行返回及未处理异常通知均保留在途 pending，消费规则见[待返回记录与范围](#待返回记录与范围)。

## 职责

```mermaid
flowchart LR
    target[原 Windows 目标 / COM 方法] --> match[api_match：模块范围二分，再按模块内地址二分]
    match --> log[按 binding.signature 格式化参数]
    log --> select{binding.hook 非零？}
    select -->|是| hook[保持原 ABI 进入同原型 handler]
    select -->|否| native[沿原帧进入实际目标]
    hook --> result[真实返回后消费待返回记录]
    native --> result
```

| 调用目标 / 数据 | api 提供 | call 消费与约束 |
|---|---|---|
| 需要接管的导出 | 按[直接导出规则](../../L1-common/pe.md#导出解析)，在各直接导出模块分别登记具体 HOOK、原目标及签名 | 保持原 ABI 进入 handler；不保留业务类别枚举或普通调用参数个数 |
| 普通 API / COM 方法 | [api_match](api.md#注册与填表)按原方法地址返回同一绑定 | 传入原 `target`，借用 `name / signature / hook`；共用一次匹配 |
| `hook != 0` | 已登记的同原型入口 | 进入该入口 |
| `hook == 0` | 纯日志绑定 | 按 SDK 签名记录后直接执行原 `target`，不增加空转发 |
| WMI / DXGI 方法 | 初始化时取得固定地址，见[专项方法绑定](../runtime.md#动态-api-handler) | 共用参数、返回与干预去重；This 只打印对象地址，不展开 vtable |
| WMI 结果视图、枚举状态 | 由 [COM 接口 handler](../handler/wbem/wbem.md#com-接口-handler)消费 | call 不读取；不在创建、连接或释放对象时重新取得方法 |

签名只用于日志；无业务处理的目标沿原帧执行。

## 接口

绑定结构见[注册与填表](api.md#注册与填表)。runtime 在用户 hook 返回、Unicorn 仿真循环退出后，把当前 Uc CPU 导出为本次调用帧拥有的 GUEST CPU 现场。`call_prepare` 只修改同一现场的普通调用目标，syscall 门帧由 syscall 准备，随后正常返回 runtime；context 负责安装该现场并切换执行域。

初始化由 `api_init` 登记模块通知、建立模块及符号索引，之后才允许 guest 执行。内部声明归 `runtime.h`。

| 普通调用步骤 | 现场、参数与生命周期 |
|---|---|
| 导出包装 | 每个入口保持真实原型及清栈责任；handler按所属静态登记说明的binding引用取得实际函数记录；同址名称使用同一handler入口，不为别名生成注入不同binding的额外薄入口 |
| 原目标定位 | 从所属静态登记的 binding 引用取得 b，再从 b->target 取得准确类型原函数指针；同址导出/转发别名引用同一实际记录；不同地址不因同名合并，不从改写后PC或线程active-binding猜测目标 |
| `call_prepare` 命中 | 仅将本次交接 CPU 的 PC 改为 `b->hook`；参数及返回地址留在样本原帧 |
| 包装执行与返回 | 在 GUEST 样本栈执行；返回受管代码时经 NX / landing 恢复 HOST |
| 同原型别名 | 同址导出及转发别名共享一个实际函数绑定和handler入口；完整名称目录仍保留。不同实际地址不是任意共享handler的依据 |
| syscall | [syscall](syscall.md)准备自定义入口、门帧及续行，服务号表提供固定 binding / syscall_hook；runtime 准备入口后调用 `call_log_syscall`，普通 `call_prepare` 不选 syscall 入口 |

## 同原型 HOOK 完成一次调用

```mermaid
sequenceDiagram
    participant E as runtime / emu
    participant D as call
    participant H as 具体 API 或 COM HOOK
    participant W as 原 Windows 函数
    participant S as 所属模块 / trace
    E->>E: hook 已返回、内层已停，把当前 CPU 导出为本次交接 CPU 现场
    E->>D: emu 已停，本次确定的原目标及调用输入
    D->>D: api_match 取得绑定；记录调用参数并压入待返回记录
    D-->>E: 调用准备结束，同一 CPU 现场包含实际入口
    E->>H: context 安装现场并进入 GUEST 域
    H->>H: 真实形参；经所属登记的 binding 引用取得唯一实际函数及其原目标
    alt 原调用或重定向
        H->>W: 使用实际类型实参直接调用
        opt 原 API 内回调
            W->>E: 回调原指针命中 NX
            E->>E: 当前执行边界的 Uc 内部循环执行回调
            E->>W: 恢复样本环境，继续原调用
        end
        W-->>H: 真实返回值、输出和当前 Windows 错误
        H->>S: 消费结果、提交受影响状态；实际干预同步记录
    else 模拟
        H->>S: 生成既定结果、更新状态；同步记录模拟动作
    end
    H-->>E: 按原 ABI 返回；受管落点经 NX
    E->>D: call_return：记录实际返回结果
    E->>E: 从实际返回现场继续仿真
```

HOOK 的 C 帧保留在样本栈上；原 API、回调前后的执行以及结果处理均使用样本环境。真实形参、必要的原请求和局部返回值共同表达本次业务。公开分析停止时，Windows 在途调用帧保留在 GUEST 栈上，待返回日志记录仍由 HOST 后端 TLS 中的 call 状态持有；记录由实际调用结束后的现场消费；系统未处理异常回调通知 Python 时，不据此认定调用完成或丢弃记录。完整环境交接见 [runtime](../context/context.md#环境切换)。

对于内存保护、延时、反调试、画像输出及 UI 自动确认等干预，具体 HOOK 在消费完本次输出和状态后，直接调用 [trace_log / call_log_result](../../L1-common/trace.md#干预行为记录)，打印动作、必要的前后值和实际结果。干预行包含返回值时使用 `call_log_result`，使该调用不再另行输出结果行。日志值来自准确原型的形参及局部返回值；没有取得的原值直接省略，不为日志额外执行原 API。干预日志不依赖 SDK 签名，按实际干预记录。

HOOK 不保存或恢复 LastError、TEB.LastStatusValue。handler 内部辅助操作属于本次 API 处理；模拟或重定向需要设置错误值时，直接写入当前真实环境。私有资源按实际取得时点和所有权处理。

## 内存效果完成点

内存 HOOK 在返回样本前完成结果消费、我方输出修正和 region 提交；成功、部分完成与失败的提交时序、Protect 收束、SEC_IMAGE 去 X 以及样本原有保护与普通模块行为的边界归 [memory](../handler/memory_hook.md#内存-api-处理)。原调用或回调产生的原生异常沿 Windows 搜索、继续及展开，不捕获后转为返回值或后端 fatal，也不重放调用。

UI 的直接确认结果及保留真实回调的确认消息由 [ui](../handler/ui.md#ui-自动确认) 承担。call 不运行 GUI 策略，不合成 DLGPROC 或 TaskDialog 的生命周期与返回值。

## 控制流入口

Suspend/Resume 直接调用 Windows；受管 Get/Set 在 [thread handler](../handler/thread.md#控制流操作时序) 内直接读写目标 Uc CPU。样本的异常、继续、展开及线程退出/终止入口经 runtime 恢复样本环境和原调用帧后直入 Windows。仿真故障的投递归 [exception](../exception.md#仿真指令故障向-windows-投递)，call 不参与异常分派。

## 日志、解析与签名

| 名称 / 签名条件 | 参数与待返回记录 | 实际调用 |
|---|---|---|
| 调用入口 | 普通目标经一次 `api_match`；syscall 借用服务号表 binding；都借用 `binding.signature` | 分别由 `binding.hook` / 已完成的 `syscall_prepare` 选择入口 |
| 已识别名称、无签名、无 handler | 只打印 `binding.name`，无括号；不读取参数、不猜返回类型、不压入 pending | 原目标正常执行 |
| 已识别名称、无签名、有 handler | 名称行及仅供干预结果标记的 pending | 仍执行既定干预 |
| 参数中的函数指针 | `api_match` 命中显示 `binding.name`（无签名也显示），未命中只显示地址 | 不改变调用 |

```text
本次参数格式化调用帧
├── ABI 视图：借用 CPU、位置描述、栈参数区锚点
├── 内存视图：只持有 guest 地址
└── 成员遍历：推进逻辑偏移，读取位置片段交集
    └── 间接值：解析指针 → 内存视图，不复制整份聚合值

返回时：视图、CPU 借用及展开链失效；不写入 pending
```

### 参数格式化的局部类型

**类型定义位置：** [src/backend/runtime/api/call.c](../../../../src/backend/runtime/api/call.c)（`struct text`、`struct chain`、`struct abi_source`、`enum value_source_kind`、`struct value_source`）。

```c
/* HOST 本次格式化独占；无跨线程共享，扩容只转移自有文本，不取得 guest 数据所有权。 */
typedef struct text {
    char * __ptr64 data;                 // put 取得/扩容的私有字节区；格式化读取，本次调用结束释放
    uint64_t length, capacity;    // put 维护已写长度/分配容量；本次文本构造消费
} text_t;
typedef struct chain {
    gaddr_t address;                    // 本次展开的 guest 对象地址；递归查环读取，不持有对象
    const api_value_type_t * __ptr64 type;       // 生成布局借用；与 address 共同标识当前展开节点
    const struct chain * __ptr64 next;          // 外层栈上节点借用；仅本次递归存活，不分配或释放链节点
} chain_t;
/* 借用本次已导出的CPU及原参数区；实际CS选择ABI，生成图给出值宽度和位置。
 * 普通参数在替换目标前解码；syscall使用R10/RDX/R8/R9及原RSP+0x28，
 * x86使用EDX+8或EDX，不能把封装的视图指针当成原NT参数。
 * 只读已有CPU及相关内存；内存以完整64位指针memcpy，不驱动现场安装或参数传递。 */
typedef struct abi_source {
    const runtime_cpu_state_t * __ptr64 cpu;     // runtime 已导出的 CPU，只读借用至本次格式化结束
    gaddr_t stack;                      // 普通调用/门准备提供的实际栈参数区锚点，read_piece 消费
    bool syscall;                      // 调用路径写入；选择原门寄存器取值，不影响实际调用
} abi_source_t;
typedef enum value_source_kind {
    VALUE_SOURCE_GUEST,                 // 从 guest 地址观察实际内容
    VALUE_SOURCE_ABI,                   // 按生成的 ABI 分片从已有 CPU/参数区取值
} value_source_kind_t;
/* 当前格式化帧的取值视图：guest分支持内存地址，abi分支借用来源及生成位置。
 * 遍历只推进逻辑偏移并读取相交片段，间接值解析后转为内存视图。
 * 不把视图、CPU借用或展开链保存到pending，也不复制整个聚合对象。 */
typedef struct value_source {
    value_source_kind_t kind;          // 本次构造选择有效联合体成员；读取路径逐项消费
    uint64_t offset;                     // 成员/数组遍历推进的逻辑字节偏移，不是宿主指针
    union {
        gaddr_t guest;                 // VALUE_SOURCE_GUEST 的基址借用；不缓存内容或延长对象寿命
        struct {
            const abi_source_t * __ptr64 source; // VALUE_SOURCE_ABI 的本次取值来源；不保存到 pending
            const api_abi_location_t * __ptr64 location; // 生成位置描述借用；read_piece 选择相交片段
        } abi;
    };
} value_source_t;
```

### 参数观察和格式化的内部声明

实际 ABI 直接读取当前 CPU 的 CS/模式字段，SP 从同一 CPU 的现有寄存器取得，成员遍历直接推进本次 value_source.offset；这些普通字段操作不另建访问函数。

下列函数在 HOST、无项目锁、非 VEH，只有日志写入和私有资源路径可能同步阻塞；普通取值、比较和格式化不额外等待，也不执行 guest。它们只消费本次调用的 CPU/ABI 视图、观察地址、签名与局部文本。参数和递归链均借用至返回；动态文本及 pending 存储的所有权、实际取值与真实返回的消费边界沿本节定义。文件私有同名函数分别以注释标明定义域，声明不构成模块外导出。

```c
/* runtime/api/call.c 的文件私有声明。 */
/* 追加借用 s 的 n 字节并更新 o；必要时扩容自有文本。 */
static void put(text_t * __ptr64 o, const char * __ptr64 s, uint64_t n);
/* 追加借用的 NUL 结尾本 ABI 文本；不取得 s 所有权。 */
static void put_str(text_t * __ptr64 o, const char * __ptr64 s);
/* 将无符号 value 按 base 与最小位数追加到 o；不解释 guest 类型。 */
static void put_digits(text_t * __ptr64 o, uint64_t value, unsigned base, unsigned minimum);
/* 按日志约定追加十六进制值；只修改本次文本。 */
static void put_hex(text_t * __ptr64 o, uint64_t value);
/* 追加有符号整数文本；不修改来源值或执行状态。 */
static void put_signed(text_t * __ptr64 o, int64_t value);
/* 追加浮点小数部分；所有中间数据留在当前格式化帧。 */
static void put_fraction(text_t * __ptr64 o, double v);
/* 追加浮点数文本，按已有格式处理特殊值；不安装 guest FP 状态。 */
static void put_float(text_t * __ptr64 o, double v);
/* 借用 count 个 UTF-16 代码单元，按输出契约转 UTF-8；不释放来源。 */
static void put_utf16(text_t * __ptr64 o, const uint16_t * __ptr64 s, uint64_t count);
/* 按既定文本规则追加本次借用的 count 字节；转换不改变原 API 参数。 */
static void put_ansi(text_t * __ptr64 o, const char * __ptr64 s, uint64_t count);
/* 追加带引号的宽文本表示；观察来源仅本次借用。 */
static void put_wide(text_t * __ptr64 o, const uint16_t * __ptr64 s, uint64_t count);
/* 按实际字符宽度读取终止字符串，交付私有 bytes/length，由本次调用者释放；不建立失败观察结果。 */
static void read_terminated(gaddr_t address, uint64_t unit, uint64_t limit, uint8_t * __ptr64 * __ptr64 bytes, uint64_t * __ptr64 length);
/* 按 wide/limit 直接读取并格式化实际字符串，保持完整地址和实际字符宽度。 */
static void put_string_pointer(text_t * __ptr64 o, gaddr_t address, bool wide, uint64_t limit);
/* 解码借用的 x87 值为日志数值；不修改 guest 浮点现场。 */
static double x87_to_double(const BYTE *r);
/* 读取已有 ABI 片段与逻辑区间的交集到 out，不修改 CPU；内部读取不切位数或线程上下文。 */
static void read_piece(const abi_source_t * __ptr64 source, const api_abi_piece_t * __ptr64 piece,
                       uint64_t offset, void * __ptr64 out, uint64_t size);
/* 按 source 选择内存或生成的寄存器片段，组装本次逻辑值的 size 字节到 out；
 * 内存来源直接 memcpy，不建立通用读取封装，不切线程上下文或吞掉内部错误。 */
static void source_read(value_source_t source, void * __ptr64 out, uint64_t size);
/* 将生成位置与已有 ABI 来源绑定到 out；间接位置直接读取指针，不保存参数副本或失败标记。 */
static void value_source_bind(const abi_source_t * __ptr64 source, const api_value_spec_t * __ptr64 value,
                            value_source_t * __ptr64 out);
/* 按生成字段的有效位数解释有符号值，包含位域；纯值转换，不访问 guest。 */
static int64_t sign_extend(uint64_t v, uint64_t bits);
/* 按 api 已登记的名称/地址追加函数指针表示；不调用该地址、不延长模块寿命。 */
static void put_function(text_t * __ptr64 o, gaddr_t address);
/* 按生成类型观察指向对象；chain 借用外层递归节点，按对象关系终止递归；内部非法读不转换为文本。 */
static void format_pointee(text_t * __ptr64 o, gaddr_t address, const api_value_type_t * __ptr64 type, const chain_t * __ptr64 chain);
/* 按计数字符串的生成布局观察并格式化；不改变或持有原对象。 */
static void format_counted(text_t * __ptr64 o, value_source_t source, const api_value_type_t * __ptr64 type);
/* 按生成字段布局递归追加成员，更新本次分隔标志 first；布局/chain 只读借用。 */
static void format_fields(text_t * __ptr64 o, value_source_t source, const api_value_type_t * __ptr64 type, const chain_t * __ptr64 chain, bool * __ptr64 first);
/* 分派实际值类型的格式化；所有观察及递归数据只存活至本次返回。 */
static void format_value(text_t * __ptr64 o, value_source_t source, const api_value_type_t * __ptr64 type, const chain_t * __ptr64 chain);
/* 按 signature 的 index 取参数位置和类型，追加到本次 line；不驱动实际参数传递。 */
static void format_argument(text_t * __ptr64 line, const abi_source_t * __ptr64 source, const api_signature_t * __ptr64 signature,
                            unsigned index);
/* 借用绑定/ABI 来源打印入口并追加 pending；只保存签名、地址和返回标记，不持有 binding。 */
static void log_call(call_state_t * __ptr64 state, const api_binding_t * __ptr64 b, const abi_source_t * __ptr64 source, gaddr_t return_pc);
```

## 待返回状态与接口

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h)（`struct call_pending`）。

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h)（`struct call_state`）。

state 与 pending 的指针、地址和计数固定为 64 位，标记为单字节；地址只借用当前进程对象。签名图由当前调用的格式化路径只读消费。同一真实线程按 UC 接口前提访问，不增加共享锁；跨线程 Uc 定位不转移 call 状态的所有权。

## 待返回记录与范围

call 在参数行之后建立本次调用的待返回记录，真实返回时由 `call_return` 消费。结果行文本见[本页的调用结果记录](#调用结果记录)。

本线程 HOST 后端 TLS 只有一份 `call_thread_state`，与本线程唯一 Uc 的生命周期配对。调用准备追加 pending，返回处理按实际 ABI、SP 和返回 PC 消费同一份记录；不记录执行嵌套深度、公开调用基线或层级，不保存外层日志状态。

展开期间正常返回的 API 继续消费实际结果。分析停止、执行返回与系统未处理异常通知均保留在途记录；通知没有完成系统展开或结束原调用，不清空 pending。Uc 关闭时直接释放 pending 数组并将同一 TLS 状态清零。Windows callback 使用同一份记录，不另立日志范围。

普通 Windows 调用中的在途记录按真实 SP/PC 保留，不与其它实例或其它 ABI 的 SP 比较。公开执行返回不改变 TLS Uc 引用及 call_thread_state，也不表示 Windows 调用结束；恢复执行直接使用同一份记录。TLS callback 自身不建立额外的结果日志边界；其内部普通 API 仍使用本节的真实调用和返回记录规则。

```mermaid
sequenceDiagram
    participant D as call
    participant P as call_thread_state 的待返回记录栈
    participant H as HOOK / 原 Windows 函数
    participant E as env NX landing
    participant T as trace_log
    D->>T: 参数行
    D->>P: 压入 {签名, 返回 PC, 入口 SP}
    D->>H: 进入 HOOK 或原目标
    opt HOOK 在干预日志中已表达结果
        H->>P: call_log_result 定位同一 HOST TLS 栈顶并标记已报告
    end
    H-->>E: 按原 ABI 返回样本，受管落点经 NX
    E->>D: call_return：本次实际返回现场
    loop 本线程存在待返回记录，且实际 ABI / SP / PC 表明调用已结束
        D->>P: 弹出栈顶
        opt PC 等于返回 PC、未标记已报告且 ret 非 NULL
            D->>T: 结果行
        end
    end
```

| 项 | 规则 |
|---|---|
| 写入 | call 在打印参数行后、进入 HOOK 或原目标前压入一条记录；HOOK 路径即使没有签名也压入（签名为 NULL，只用于标记），使 HOOK 执行期间栈顶就是本次调用 |
| 返回 PC / 入口 SP | 普通调用为入口栈顶返回地址与入口 SP；syscall 为门续行与适配后临时帧的入口 SP |
| 消费 | runtime 恢复 HOST 后调用 `call_return(state, returned)`。普通调用入口 SP 不低于当前 SP 时仍在进行，保留其记录；AMD64 直接系统门在 SP 等于入场值且 PC 等于门续行时消费实际结果 |
| 放弃 | 真实调用帧已结束但 PC 与返回 PC 不符时，只移除该记录。系统未处理异常通知不清空余项，也不补打印返回结果。分析停止保留在途记录，包括展开期间的停止 |
| HOOK 结果 | `call_log_result` 只标记 call_thread_state 的记录栈顶；干预行已表达返回值时不再打印结果行。没有待返回记录时只写干预行，不建立执行层状态 |
| 回收 | 本线程 Uc 关闭时直接 common_free 释放 pending 数组，并清零 call_thread_state 的指针、计数和容量；不因停止或异常通知销毁 |

### 真实返回现场

`call_return` 在同步调用期间只读借用 runtime 已有的 `runtime_cpu_state_t`，按实际 CS 选择架构并从已有 GPR、XMM/YMMH、FXSAVE 逻辑 ST0 读取生成描述涉及的片段。不新增返回现场采集、CPU 副本或 XSTATE 安装。返回值类型与位置见 [签名契约](api.md#abi-位置与取值)。

入口处在调用原目标前提取间接返回隐藏指针，pending 只持有实际隐藏返回指针地址。返回时按签名读取该对象；不保存读取成功标记，也不以不可读文本掩盖内部错误。暂停及系统未处理异常通知保留地址，真实返回消费或 Uc 关闭时随记录回收，不保存参数或对象内容。

日志在所属执行域内完成；待返回记录仍按原有规则弹出、去重与失效。TLS callback 按同原型直接调用，普通返回及 Windows 展开沿系统真实帧执行，不采集日志返回寄存器或建立 callback leave/post/abandon 协议。TLS 内普通 API 到达通用日志边界时照常记录。

## 字符串格式化接口

完整声明见[调用准备与日志公共声明](#调用准备与日志公共声明)。call_format_wide 提供本次 UTF-16 到日志文本的格式化，调用方取得返回文本并在使用后 common_free。

## 调用时记录

日志参考 [x64dbg 参数视图](https://github.com/x64dbg/x64dbg/blob/development/src/gui/Src/Gui/CPUArgumentWidget.h)和[值格式化](https://help.x64dbg.com/en/latest/introduction/Formatting.html)，直接打印 `函数名(参数内容, ...)`。普通参数不带名称和类型，结构体保留成员名。有已知内容布局的指针只打印展开内容；void 指针、不完整类型目标及函数指针打印 `0x` 十六进制地址。类型和布局只用于内部解码。

以下示例均为格式说明，不是运行证据。

API 日志包括调用前的参数行，以及满足[结果记录条件](#调用结果记录)时的结果行。call 在进入具体 HOOK 或原目标前打印参数，调用返回样本后再处理结果。名称识别见 [call 的日志、解析与签名](#日志解析与签名)。系统调用虽然已准备好封装或 NT 入口，日志仍按原始门寄存器和参数视图取值，具体见 [syscall](syscall.md#门帧与适配)。签名只用于日志，不参与参数传递。

运行时按[签名生成器](api.md#签名生成器)给出的根布局解码；已识别名称但未收录签名时，调用前只打印绑定名称，不带括号、参数或普通返回值日志，不将未知参数表示为零参数。调用名称、参数和结果日志始终开启，原调用和业务 HOOK 按既定流程执行。句柄按声明宽度输出（HANDLE 为指针宽度，HFILE 为 int 宽度）；void 或不完整目标只打印地址，不因数值恰好命中函数而改按函数指针格式化。

参数来源由本次 CPU 实际执行 ABI 决定，内容图只描述值的类型和内容大小，位置图描述寄存器、栈、分片及间接传递。运行时不按参数序号或结构体大小推算调用约定。带长度关联的字符串参数从同一参数描述取得长度索引，再通过其生成位置读取长度。

普通函数从原调用帧取值；系统调用使用原始门参数视图，AMD64 首参位置映射至 R10。直接返回值从 runtime 已有返回 CPU 现场按位置读取；间接返回值从入口保存的隐藏缓冲区地址观察读取。隐藏指针按目标 ABI 的槽宽度以 memcpy 读取后扩展为内部 64 位地址，不保留读取失败结果或默认值。生成图与读取规则见 [签名契约](api.md#abi-位置与取值)，签名不参与原生参数传递。

每行统一添加 `[tid=<真实线程 ID，十进制> t=<计数>]` 前缀。`trace_vlog` 直接调用 `QueryPerformanceCounter` 取得真实 QPC 计数，以十进制写入 `t`。该值不是毫秒，不经过 guest 时间视图，也不受 [time](../handler/time.md#时间视图与纯延时) 的时间改写影响。两种 ABI 均在本次普通日志调用帧中按系统真实原型读取 QPC，不增加计数器包装或 HOST 查询。

`t` 可用于跨线程时间对齐，但不建立全局调用顺序。不同线程的计数相差至多一个 tick 时，不能据此确定严格先后；一个 tick 等于 `1 / QueryPerformanceFrequency` 秒，见 [Microsoft QPC 时间戳说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps#guidance-for-acquiring-time-stamps)。正文由调用处按需要打印。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213377190] LoadLibraryW(L"KERNEL32.DLL")
[tid=4812 t=48213377412] GetProcAddress(0x7ffb5a2a0000, "VirtualProtect")
[tid=4812 t=48213377530] GetProcAddress(0x7ffb5a2a0000, #12)
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378950] CreateThread(NULL, 0x0, 0x401530, NULL, 0x0, NULL)
[tid=4812 t=48213379204] SetUnhandledExceptionFilter(0x7ffb5a2c4e10(UnhandledExceptionFilter))
[tid=4812 t=48213379377] SetFilePointer(0x84, -16, NULL, 0x2)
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
| 联合体 / 位域 | 联合体列出 SDK 声明的重叠成员；位域按 bit_offset / bit_size 提取并按成员有无符号解释数值 |
| 固定字符数组 / 其它固定数组 | 带引号字符串 / `[元素值, ...]`，按声明的实际元素数读取 |
| void 指针 / 不完整类型目标 | `0x` 小写十六进制地址 |
| 函数指针 | `0x` 小写十六进制地址；取得绑定名或所属模块直接导出名时附 `(名称)`，名称来源归 [call](#日志解析与签名) |

复杂结构参数可按层级阅读；下例为 x64 NtOpenFile 的对象属性参数，实际日志在同一行打印，字符串内换行转义为 `\n`：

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

成员和数组元素沿 SDK 布局递归格式化；联合体保留各声明视图，匿名成员按实际成员布局展开。结构体指针指回当前展开链中同一地址、同一布局的对象时写为 `<ref>`，表达本次对象关系；地址只用于内部识别，展开链只活在当前参数格式化期间。每个成员按实际布局读取，内部错误不转换为成员占位文本。

指针指向的结构体按成员读取，嵌套记录和非字符数组逐项展开。位域只读取覆盖该位域的字节。固定字符数组按一个字符串显示。NUL 结尾的字符串指针按字符宽度读取，到第一个 NUL 结束。计数字符串分别读取 `Length`、`MaximumLength` 和 `Buffer`，非空 `Buffer` 依赖 `Length` 确定内容长度。字段取址使用完整地址和该布局的实际宽度，不附加可读性预检。

已收录签名的参数槽和内容按本次 ABI、生成布局与真实有效期直接读取。错误位数、错误上下文、指针截断或失效借用产生的非法读属于后端 bug，不以 false、零值、不可读文本或静默跳过隐藏，不包装为样本非法。

参数的 ABI 解码和格式化在 call 的内部日志步骤中完成。寄存器值取自本承载线程本次实际调用的输入，栈与内容由实际格式化步骤通过完整 64 位指针和 memcpy 读取，字段宽度由生成的目标 ABI 布局决定，不经过 common 观察或复制协议。参数内容中的函数指针名称经 [call](#日志解析与签名) 查询 api 的模块符号索引取得。行缓冲随内容增长，结构体层级和字符串不作固定截断；内容在进入 HOOK 前一次性读取和格式化，不保留跨调用的参数副本。

字符串内容中的引号、反斜杠及控制字符生成可读转义，UTF-16 孤立代理项保留为 `\uXXXX`；格式化文本直接打印。普通 API 日志无需专用 handler。

## 调用结果记录

调用返回样本后，同一线程日志打印结果行 `函数名 返回=<值>`，返回值按签名 `ret` 布局使用上表格式（指针、句柄、无符号为十六进制，BOOL 等有符号为十进制，NTSTATUS / HRESULT 为 8 位十六进制）。签名 `ret.type` 为 NULL（void 返回）时不打印结果行。下面是格式示例，不是运行证据：

```text
[tid=4812 t=48213378001] VirtualAlloc(NULL, 0x1000, 0x3000, 0x40)
[tid=4812 t=48213378122] VirtualAlloc 返回=0x1f0000
[tid=4812 t=48213380410] NtClose(0x9c)
[tid=4812 t=48213380475] NtClose 返回=0xc0000008
[tid=4812 t=48213381230] CloseHandle(0x84)
[tid=4812 t=48213381251] CloseHandle 返回=1
```

结果行只打印返回值。SDK 中可识别的纯输出缓冲区在入口只打印地址，显式容量由其已有形参打印。源声明中可解析的字符串长度用于限制输入观察。依据 Windows SDK 10.0.26100.0 的 `shared/sal.h`，未定义 `_PREFAST_` 时，`_USE_DECLSPECS_FOR_SAL` 被取消，`_Out_` / `_Inout_` 展开为空，Clang 类型中不保留方向，生成器从原 SDK 形参声明取得可识别的直接标记。

返回值从调用返回样本时的现场读取，位置由生成的 ABI 描述决定。普通调用约定下，x64 整数、指针与 STATUS 取 RAX，FLOAT 取 XMM0；x86 整数、指针与 STATUS 取 EAX，8 字节整数取 EDX:EAX，FLOAT 取 x87 ST0。x86 vectorcall 的标量浮点返回取 XMM0；向量与同质聚合按生成描述读取对应的向量寄存器或分片，不套用普通 x86 的 ST0 规则。

待返回记录的建立、真实返回消费、停止及未处理异常通知时的保留、Uc 关闭时的回收，以及干预结果去重，由 [call 的待返回记录与范围](#待返回记录与范围)统一定义。

## 干预结果标记

真实返回和明确干预日志共同消费同一 pending 及 reported；不增加 state 副本、日志定位对象、scope、执行层地址或日志句柄副本。后端 TLS 根及字段访问约束归 [runtime](../thread.md#后端-tls-定位)，停止或公开执行返回不发布、撤销或替换该状态。

干预行的文本和消费者示例见 [common 同步日志](../../L1-common/trace.md#干预行为记录)。
