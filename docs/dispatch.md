# dispatch：调用准备、普通 API 日志与签名缓存

本文定义调用准备契约；实现文件为 `src/backend/dispatch/call.c` 与 `call.h`。参数格式、SDK 签名和同原型 HOOK 行为由各自所属模块定义，执行域切换见 [runtime](runtime.md)。

调用准备阶段只选择实际目标，按原 ABI 记录参数，并修改本次 GUEST CPU 现场 的入口。该阶段不安装现场、不执行 Windows 调用，也不返回 NX 或完成分类。

## 职责

```mermaid
flowchart LR
    target[原 Windows 目标 / COM 原方法] --> identify{命中长期业务绑定？}
    identify -->|是| bound[借用绑定的静态 name / hook / target]
    identify -->|否且开启参数日志| local[本次局部查询当前模块直接导出，持有命中的 SDK 签名指针]
    identify -->|否且日志关闭| native[保留实际原目标]
    bound --> trace[开启参数日志且有签名时同步格式化并打印]
    local --> trace
    trace --> select{本次有具体 HOOK？}
    select -->|是| entry[按所属绑定进入具体 HOOK 入口]
    entry --> prepared[调用准备正常返回 runtime]
    prepared --> hook[context 恢复原帧，同原型 HOOK 完成调用]
    hook --> effects[所属模块状态 / 干预记录]
    select -->|否| native
    native --> prepared_native[调用准备正常返回 runtime]
    prepared_native --> original[context 恢复原帧，直接进入 Windows]
    effects --> sample[按原 ABI 返回样本]
    original --> sample
    sample --> landing[门路径先经门返回桩恢复门续行<br/>受管落点 NX；landing 恢复 host_env 后 NtContinue 本层 host_context]
```

对于需要接管的导出，api 按[导出解析](api.md#导出解析)中的直接导出规则，在每个提供直接导出的模块各登记一个具体 HOOK 绑定，并按 `pe_export_lookup` 的解析结果填写原目标。后端不保留业务类别枚举或普通调用参数个数。无业务处理的目标沿原帧执行，SDK 签名只用于日志。

[api_match](api.md#注册与填表) 统一按已实际绑定的原方法地址选择注册的同原型入口；具体画像结果由 [WMI / DXGI 接口 handler](handlers/hardware.md#com-接口-handler) 处理。

dispatch 把原 `target` 交给 `api_match`，命中时借用返回的绑定读取 `name` 与 `hook`；普通 API 与 COM 方法共用同一次匹配。`hook` 非零时进入同原型接管入口；`hook` 为零时，该项为纯日志绑定，记录 SDK 参数后按原 `target` 执行，不增加空转发。

CLSID 和真实工厂来源只用于所属模块的固定绑定步骤；准确的 `this` 由具体 HOOK 的原型承接。方法地址由 WMI / DXGI 的[专项方法绑定](handlers/hardware.md#专项方法绑定)或初始化阶段的自有只读 vtable 登记，dispatch 不维护逐对象日志关联。COM 绑定名（如 `IWbemClassObject::Get`）直接用于查询由 SDK vtable 字段生成的同名签名。COM 方法与导出 API 共用参数、返回值的记录方式，以及干预行与结果行的去重规则。`This` 只打印对象地址，不展开实现 vtable；结果视图和枚举状态仍由 wbem 拥有，dispatch 不消费这些状态。

## 接口

绑定结构见[注册与填表](api.md#注册与填表)。runtime 在用户 hook 返回、内层执行退出后，把当前 Uc CPU 导出为本次调用帧拥有的 GUEST CPU 现场。call 只修改同一现场的目标和 syscall 门帧，随后正常返回 runtime；context 负责安装该现场并切换执行域。

初始化时先由 `call_init` 建立日志签名缓存，再由 `api_init` 登记模块通知、填充绑定，之后才允许 guest 执行。内部声明归 `call.h`。

```c
/* 本承载线程、CPU 已停、无项目锁/VEH；context 借用本次 HOST 调用帧，
 * target 为实际原目标。选择绑定、记录参数及待返回项后仅修改入口 PC。 */
void call_prepare(call_scope_t *scope, runtime_cpu_state_t *context, gaddr_t target);
/* 同上；先由 syscall_adapt 以实际门输入建立临时帧并适配 NT ABI，
 * target 是已收录服务的实际 NT 入口，continuation 为门续行 PC。 */
void call_prepare_gate(call_scope_t *scope, runtime_cpu_state_t *context,
                       gaddr_t target, gaddr_t continuation);
/* 本承载线程、非 VEH、无项目锁；只读实际现场的 PC/SP 与返回值。
 * runtime 选择实际帧的 call_scope 并传入，只消费本范围的待返回日志，不读取 Uc。
 * callback 返回只提供这些日志字段，不提供完整 CONTEXT 或 HOST 完成信号。 */
void call_return(call_scope_t *scope, const call_return_t *result);
/* 后端初始化，guest 执行前单线程调用；关闭参数日志时不建立缓存。 */
void call_init(void);
/* api 的 DLL 卸载通知持 loader 锁调用；只清缓存，不分配、不打印。 */
void call_forget(gaddr_t base, size_t size);
```

每个绑定的入口都是一个薄包装，保持目标函数的真实原型（x86 含调用约定，自行清栈）。包装以 `&api_exports[i].binding`（`i` 为该绑定的 `api_export_index_t`）作为内部实现的第一个实参，原目标取自 `b->target` 这一全局发布值。

`call_prepare` 命中绑定时，只把交接 CPU 现场 的 PC 改为 `b->hook`，参数与返回地址仍保留在样本原帧中。包装在 GUEST 域的样本栈上执行，返回样本代码时经 NX 与 landing 回到宿主。HOOK 不依赖线程暂存，也没有“入口读一次”的时序约束。原型相同的别名（含同一 HOOK 在不同模块的直接导出）各自使用一个包装，共享内部实现。

syscall 门帧布局、ABI 适配、门续行恢复及未收录服务号的进入方式统一归 [syscall](syscall.md#syscall)；runtime 完成适配后，将实际 NT 目标和日志续行交 dispatch；dispatch 识别具体 NT HOOK 及打印参数。

## 同原型 HOOK 完成一次调用

```mermaid
sequenceDiagram
    participant E as runtime / emu
    participant D as dispatch
    participant H as 具体 API 或 COM HOOK
    participant W as 原 Windows 函数
    participant S as 所属模块 / trace
    E->>E: hook 已返回、内层已停，把当前 CPU 导出为本次交接 CPU 现场
    E->>D: emu 已停，本次确定的原目标及调用输入
    opt syscall 门路径
        D->>D: 保存门续行，先适配本次交接输入与临时帧为 NT 函数 ABI
    end
    D->>D: api_match 取得绑定；按 g_log_calls 打印参数行并压入待返回记录
    D-->>E: 调用准备结束，同一 CPU 现场包含实际入口
    E->>H: context 安装现场并进入 GUEST 域
    H->>H: 真实形参；取得准确类型原函数指针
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
    E->>D: call_return：按 g_log_calls 打印结果行
    E->>E: 继续仿真；门帧已恢复执行续行
```

HOOK 的 C 帧保留在样本栈上；原 API、回调前后的执行以及结果处理均使用样本环境。真实形参、必要的原请求和局部返回值共同表达本次业务。嵌套公开执行返回只结束本次 HOST 执行帧，不撤销仍在 Windows 栈上的待返回日志；记录由真实返回消费，到达异常或关闭完成落点时丢弃本范围余项。完整环境交接见 [runtime](runtime.md#环境切换)。

对于创建模拟、进程目标重定向，以及我方参数或画像输出改写，具体 HOOK 在消费完本次输出和状态后，直接调用 [trace_log / call_log_result](trace.md#干预行为记录)，打印动作、必要的前后值和实际结果。干预行包含返回值时使用 `call_log_result`，使该调用不再另行输出结果行。日志值来自准确原型的形参及局部返回值；没有取得的原值直接省略，不为日志额外执行原 API。干预日志独立于 SDK 签名和 `g_log_calls`。

HOOK 不保存或恢复 LastError、TEB.LastStatusValue。内部辅助操作在各自边界保证不污染这两个值；模拟或重定向需要设置错误值时，直接写入当前真实环境。私有资源按实际取得时点和所有权处理。

## 内存效果完成点

内存 HOOK 在返回样本前完成结果消费、我方输出修正和 region 提交；成功、部分完成与失败的提交时序、Protect 收束、SEC_IMAGE 去 X 以及样本原有保护与普通模块行为的边界归 [memory](handlers/memory.md#handler-处理)。原调用或回调产生的原生异常沿 Windows 搜索、继续及展开，不捕获后转为返回值或后端 fatal，也不重放调用。

## 控制流入口

Suspend/Resume 直接调用 Windows；受管 Get/Set 在 [thread handler](handlers/thread.md#控制流操作时序) 内直接读写目标 Uc CPU。样本的异常、继续、展开及线程退出/终止入口经 runtime 恢复样本环境和原调用帧后直入 Windows。仿真故障的投递归 [exception](exception.md#仿真指令故障向-windows-投递)，call 不参与异常分派。

## 日志、解析与签名

内部日志开关 `g_log_calls` 默认为 true。dispatch 先按实际目标查询已登记的导出或 COM 业务绑定，命中时使用绑定的静态名称。没有 HOOK 且开启参数日志时，dispatch 在本次调用的局部范围内取得普通 API 名称：

```mermaid
flowchart LR
    target[本次实际目标地址] --> cache{日志签名缓存命中？}
    cache -->|是，签名非 NULL| decode
    cache -->|是，签名为 NULL| skip
    cache -->|否| module[common_query_guest：NtQueryVirtualMemory / MemoryBasicInformation]
    module --> image{Type 为 MEM_IMAGE？}
    image -->|是| exports[以 AllocationBase 读取当前映像现有导出表]
    image -->|否| skip
    exports --> direct[按名称表顺序：名称序号对应的直接 RVA 等于实际目标 RVA]
    direct --> sdk{该名称有生成 SDK 签名？}
    sdk -->|否| next[继续下一个同址直接名称]
    next --> direct
    sdk -->|是| local[写入缓存；dispatch 持有 const api_signature_t *，名称取 signature.name]
    local --> decode[从本次实际输入解码，按 SDK 布局展开内容]
    decode --> print[trace_log 同步打印]
    module -->|实际查询失败| skip[跳过本次 API 日志，原调用继续]
    exports -->|扫描完成且没有可用签名| none[以 NULL 签名写入缓存]
    none --> skip
    exports -->|导出读取未完成，不写缓存| skip
```

导出地址表中落在导出目录范围的 RVA 表达 forwarder 字符串，不是当前模块代码地址。查询仅选择 RVA 与实际目标对应的直接导出，按名称表顺序使用首个命中 sigdb_find 的名称；不为打印调用 GetProcAddress、不追转发链，也不触发额外装载。映像归属由 [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information) 的 MEM_IMAGE 与 AllocationBase 表达；[NtQueryVirtualMemory / ZwQueryVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-zwqueryvirtualmemory) 的 MemoryBasicInformation 返回该结构。直接导出依据 [PE 导出表](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#export-address-table)。

模块定位只使用当前地址在真实映像内存中的归属，不进入 LDR、不取得 loader lock，也不保存模块索引或新增引用。因此，其它线程的真实 TLS 回调持有 loader lock 时仍可执行日志。普通 API 签名查询与参数内函数指针的名称格式化共用这一定位方式。

[common_query_guest](common.md#完整-guest-地址与原生-nt-辅助调用) 保留两个当前错误值。查询失败或地址不属于 MEM_IMAGE 时，`module_of` 返回 `0`。普通 API 签名查询此时跳过本次 API 日志，继续执行原请求，不写签名缓存，也不投递 guest 异常。

导出扫描的完成状态与结果分开传递。普通 API 日志只在扫描完成后写入签名或空结果。函数指针名称只在本次打印使用，读取中断时仍打印地址。

```c
/* dispatch 内部；在本承载线程调用，不持项目锁，也不在 VEH 中。临时 MEMORY_BASIC_INFORMATION64 由本次 Nt 查询写入，
 * MEM_IMAGE 的 AllocationBase 仅借用为本次导出读取基址，不保活，也不取得 LDR 锁。 */
static gaddr_t module_of(gaddr_t address);
```

dispatch 通过 `sigdb_find(const char *name, bool code64)` 取得 `const api_signature_t *`。命中绑定时使用绑定的静态名称和当前 CPU 的执行架构。普通 API 先查日志签名缓存，未命中时按映像可选头确定架构，用直接导出名查询签名。名称借用生成表中 `signature.name` 的静态字符串；映像导出名只用于本次签名查询，不保存其指针。参数文本同步写入后释放。后端不保存 GetProcAddress / LdrGetProcedureAddress 请求名、动态名称副本或长期无 HOOK 绑定；跨越调用的只有日志签名缓存与下文的待返回记录。

### 日志签名缓存

普通 API 每次调用都经过名称识别，模块查询与导出扫描位于原生交接热路径；缓存按目标地址保存扫描结果，命中时跳过两者。

```c
/* dispatch 拥有；g_log_calls 开启时由 call_init 建立，存储来自私有堆，进程期有效；g_log_calls=0 时不建立、不访问。
 * 写：dispatch 名称识别插入；api 的 DLL 卸载通知经 call_forget 清项。读：dispatch 名称识别。 */
typedef struct call_log_entry {
    gaddr_t target;                    /* 键：普通 API 实际目标地址；仅收录已通过真实 MEM_IMAGE 的 AllocationBase 定位所属映像的目标 */
    const api_signature_t *signature;  /* 导出扫描结果，借用生成表；NULL 表示该目标没有可用签名，同样缓存 */
} call_log_entry_t;

/* 叶锁：dispatch 查表持共享，插入持独占；卸载通知清项持独占。锁内只做表操作与表满时的私有堆扩容，
 * 不执行模块定位、导出读取或 loader 入口，不访问 guest、不回调；不与其它后端锁嵌套。 */
static SRWLOCK call_log_lock;
/* 表容器：私有堆，call_init 建立；插入时表满在 call_log_lock 独占下扩容；进程期有效。 */
static call_log_entry_t *call_log_entries;
static size_t call_log_count, call_log_capacity;

```

| 项 | 契约 |
|---|---|
| 写 | dispatch 查表未命中，并通过 MemoryBasicInformation 取得 MEM_IMAGE 的 AllocationBase 后，按导出扫描结果插入：取得签名时写入签名，没有可用直接名称时写入 NULL；未取得模块或导出读取未完成时不写入 |
| 读 | dispatch 每次无 HOOK 的普通 API 调用先在共享锁下查表；命中即使用缓存结果 |
| 失效 | 模块实际卸载时由[卸载通知](api.md#实际卸载与登记资源)的 UNLOADED 分支清除目标落在该模块范围内的项，只清项、不释放存储；同址再装载的模块重新扫描 |

参数内容中函数指针的名称识别不进缓存，仍按次查询。

Windows 已经完成的静态导入直接按调用终点取得名称，无需先经过 GetProcAddress；动态解析所得指针使用同一流程。转发和同址别名输出当前实际终点的已知直接导出名，不声称恢复原导入名或原解析请求别名。终点没有可用直接 SDK 名称或支持的签名时跳过此次 API 日志。SDK 提供已知 Windows API 的签名和布局，不能仅凭任意私有 DLL 的同名导出承诺其原型正确。

日志签名缓存未命中时，dispatch 线性扫描当前目标模块的导出名称，不建立模块副本或导出地址索引。`g_log_calls=0` 时，dispatch 不查缓存、不扫描模块与导出，也不压入待返回记录；业务绑定和实际干预记录仍照常执行。GetProcAddress / LdrGetProcedureAddress 的 guest 请求沿普通原生路径执行，不为日志登记请求名或另设解析 HOOK。内置导出的初始化与装载填表仍由 api / dispatch 负责。

取得名称与签名后，dispatch 在替换目标前，从本次交接 CPU 现场及对应调用帧读取参数，按声明顺序打印 `函数名(参数内容, ...)`。普通 API 使用原调用帧；syscall 使用已经适配为真实 NT 函数 ABI 的输入和临时帧，不按原始门寄存器直接套用函数签名。复杂结构体沿生成布局展开并保留字段名，普通参数不带名称或类型；各类值的打印形式归 [trace](trace.md#签名与内容类型)。实际参数观察失败的表达归 [trace](trace.md#调用时记录)，不投递 guest 异常或改变本次调用。

参数行之后，dispatch 为本次调用压入待返回记录；调用返回样本时经 NX landing 由 `call_return` 消费并打印结果行。结果行格式、HOOK 已报告时的去重及 landing 时序归 [trace 的调用结果记录](trace.md#调用结果记录)。

`call_return` 在同步调用期间，以只读方式借用 [runtime 返回边界](runtime.md#公开执行与返回)交付的实际返回现场；普通 NX 路径从本次固定 CPU 输入提取这些字段。整数返回值遵守原 ABI。浮点返回值在 x64 上取自 XMM0，在 x86 上取自 `ExtendedRegisters` 中 FXSAVE 的逻辑 ST0，即首个 16 字节寄存器槽中的 80 位值。日志复用现有数值解码，不生成 FNSAVE。线程 API 的表示转换见 [thread](handlers/thread.md#控制流操作时序)。日志会保护两个当前错误值；待返回记录仍按既有规则弹出、去重与失效。

loader 的真实 TLS callback 只在普通返回处采集日志所需的返回值，以及 `loader_tls_returned` 的 PC / SP。消费这些字段后，callback 沿原 Windows 帧正常 `ret`。HOST 根保持暂停；callback 返回不会触发完整现场采集、HOST 收尾或第二次现场安装。分析停止时保留 callback 的实际调用帧，Windows 展开沿真实帧处理。

```c
/* dispatch 私有记录：每实例 call_state_t 持有 LIFO；只有 dispatch 改写计数、容量及 reported。
 * 每个实际执行帧持有 call_scope_t；分析返回保留仍在途记录，到达异常或关闭完成落点时丢弃本范围余项。 */
typedef struct call_pending {
    _Alignas(8) uint64_t signature_address; /* 借用签名地址；零表示无签名，只供标记 */
    gaddr_t return_pc;                /* 普通调用：入口栈顶返回地址；syscall：门续行 */
    gaddr_t entry_sp;                 /* 进入目标时的 SP；landing SP 高于它表示调用帧已弹出 */
    uint8_t reported;                 /* HOOK 已在干预行中打印返回值 */
    uint8_t code64;                   /* 本次调用 ABI；只与相同 ABI 的返回现场比较 SP */
} call_pending_t;
```

待返回记录不增加逐项 owner。每个 Uc 实例拥有自己的 call_state，同实例嵌套以当前记录计数作为 `call_scope_t.base`，新进入或恢复另一实例时基线为零。公开执行返回不按嵌套深度撤销记录；仍在途的调用保存在所属实例数组中，不与其它实例的 SP 或返回地址比较。展开期间正常返回的 API 继续消费实际结果，分析暂停保留在途记录。到达公开异常完成落点或[实例关闭](runtime.md#实例关闭)完成落点时，runtime 调用 `call_scope_discard` 将记录数退回本范围基线。实例关闭时释放数组；真实线程的日志文件仍由线程资源所有者管理。

消费循环按实际 HOST 续行帧的基线与 guest SP 判断哪些调用帧已结束，不比较不同实例或不同 guest ABI 的 SP。Windows callback 使用所属实例的实际 HOST 续行范围，在普通返回处立即消费尾调用的结果，因此不依赖未来再次发生 NX。分析暂停后仍使用同一实例 LIFO，供原 Windows 帧实际返回时消费；结束 HOST 嵌套帧本身不表示 Windows 调用已经结束。

SDK 头文件批量提供常见 Windows API 的签名和布局。生成阶段排除不支持的 ABI，运行时只消费生成结果。SDK 类型只用于 ABI 解码和内容格式化，生成结果不保留供输出的类型名；参数取值类别直接复用根值布局。

参数内容中的函数指针先经 `api_match` 取得业务绑定名；未命中时，按上图的同一定位方式查询指针所属模块的直接导出名，不要求该名称有 SDK 签名，按名称表顺序取首个。该查询不建立索引，名称只在本次打印期间有效。签名不参与 HOOK 选择、参数传递或模拟清栈。结构和格式见 [trace](trace.md#签名与内容类型)。

## 干预结果标记

```c
typedef struct call_state call_state_t;
typedef struct call_scope { _Alignas(8) uint64_t state_address; uint64_t base; } call_scope_t;
struct call_state {
    _Alignas(8) uint64_t pending_address;
    uint64_t pending_count, pending_capacity;
};
typedef struct call_return {
    gaddr_t pc, sp;
    uint64_t integer;
    uint64_t floating; /* XMM0 低 64 位 */
    BYTE x87[10];     /* FXSAVE 逻辑 ST0；由本次签名所属 ABI 选择 */
    bool code64;      /* 本次实际返回现场的执行架构；不跨架构比较栈位置 */
} call_return_t;
call_state_t *call_state_create(void); /* 实例取得；关闭参数日志时不分配 */
void call_state_destroy(call_state_t *state); /* 实例关闭时回收 */
call_scope_t call_scope_begin(call_state_t *state, bool nested);
void call_scope_discard(call_scope_t *scope); /* 到达异常或关闭完成落点时丢弃本范围余项 */
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，分配失败沿 common 致命路径处理。 */
char *call_format_wide(const wchar_t *text, size_t count);
void call_log_result(const char *format, ...);
void call_log_result64(const char *format, ...); /* AMD64 ABI，本次真实原生帧 */
```

scope、state 及 pending 的共享字段使用固定 64 位地址/计数与单字节标记，保留 x64 原有计数能力；每实例只有一份数组，由 dispatch 写入，实例关闭时回收。同一实例的执行同步遵循 UC 接口前提，不增加共享锁。地址只借用当前进程对象，签名图仍由原 HOST 格式化路径消费。

`call_log_result64` 从当前真实原生帧借用稳定 scope 地址，在实际报告时重新读取该 scope 的 state、当前 pending 根和计数，再标记本范围栈顶。原 Windows 调用中的回调或嵌套执行可使数组增长，禁止缓存 pending 元素或 reported 指针。原生参数列表仅在本地 AMD64 ABI 消费，trace 只接收借用的 tid/file 和格式化参数。普通 call_prepare、签名查找、参数展开与返回处理留在原 HOST 阶段。

runtime 只保存不透明 state 与本层 scope，并明确传给 call_prepare / call_return。call_log_result 经 runtime_current_calls 取得当前实际帧范围，只标记本范围栈顶，再调用 trace_vlog 写文本。trace 不包含 dispatch 或 runtime 内部布局。参数日志关闭时仍打印干预行。

普通调用及系统调用准备借用本次 `runtime_cpu_state_t`，按 CS 段缓存的实际执行架构选择 ABI。签名表携带其指针宽度；参数、指针内容、返回地址及函数名称观察均使用完整 guest 地址。返回记录同时带实际 XMM0 与 ST0 字节，由签名所属 ABI 选择消费。Windows CONTEXT 转换和安装仍只归 runtime。
