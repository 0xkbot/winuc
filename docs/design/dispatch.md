# 调用准备与 API 日志

本文定义调用准备契约；实现文件为 `src/backend/dispatch/call.c`、`call_log.c` 与 `call.h`。参数格式、SDK 签名和同原型 HOOK 行为由各自所属模块定义，执行域切换见 [runtime](runtime.md)。

普通调用准备选择实际目标，按原 ABI 记录参数，并修改本次 GUEST CPU 入口。系统调用日志只观察 syscall 已准备的入口及原参数。两者均不安装现场或执行 Windows 调用。

本文的 frame 指一次实际函数调用在栈上保留的调用帧；scope 指 `call_scope_t` 划定的待返回日志范围，由数组及其基线位置表示。landing 是 NX 异常返回后执行的后端入口，负责恢复 HOST 续行；它不表示 Windows 调用已经结束。

阅读顺序：[调用接口](#接口) → [同原型调用时序](#同原型-hook-完成一次调用) → [参数观察](#日志解析与签名) → [待返回状态](#待返回状态与接口)与[消费范围](#待返回记录与范围) → [干预结果标记](#干预结果标记)。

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

对于需要接管的导出，api 按[导出解析](api.md#导出解析)中的直接导出规则，在每个提供直接导出的模块各登记一个具体 HOOK 绑定，并在模块登记时填写原目标和签名。后端不保留业务类别枚举或普通调用参数个数。无业务处理的目标沿原帧执行，SDK 签名只用于日志。

[api_match](api.md#注册与填表) 统一按已实际绑定的原方法地址选择注册的同原型入口；具体画像结果由 [WMI / DXGI 接口 handler](../handlers.md#com-接口-handler) 处理。

dispatch 把原 `target` 交给 `api_match`，命中时借用返回的绑定读取 `name`、`signature` 与 `hook`；普通 API 与 COM 方法共用同一次匹配。`hook` 非零时进入同原型接管入口；`hook` 为零时，该项为纯日志绑定，记录 SDK 参数后按原 `target` 执行，不增加空转发。

WMI / DXGI 在后端初始化时取得固定方法地址，详见[专项方法绑定](../handlers.md#专项方法绑定)。COM 方法与导出 API 共用参数、返回值记录及干预结果去重；This 只打印对象地址，不展开实现 vtable。dispatch 不消费 WMI 结果视图和枚举状态，也不在对象创建、连接或释放时重新取得方法。

## 接口

绑定结构见[注册与填表](api.md#注册与填表)。runtime 在用户 hook 返回、内层执行退出后，把当前 Uc CPU 导出为本次调用帧拥有的 GUEST CPU 现场。`call_prepare` 只修改同一现场的普通调用目标，syscall 门帧由 syscall 准备，随后正常返回 runtime；context 负责安装该现场并切换执行域。

初始化由 `api_init` 登记模块通知、建立模块及符号索引，之后才允许 guest 执行。内部声明归 `call.h`。

```c
/* 本承载线程、CPU 已停、无项目锁/VEH；context 借用本次 HOST 调用帧，
 * target 为实际原目标。选择绑定、记录参数及待返回项后仅修改入口 PC。 */
void call_prepare(call_scope_t *scope, runtime_cpu_state_t *context, gaddr_t target);
/* 本承载线程、CPU已停、无项目锁/VEH。只观察已准备的系统调用。
 * binding 来自服务号表，arguments 为原始栈参数视图，context 的 SP 为实际封装 / 系统门入口 SP。
 * 不选择普通 hook，不修改 PC；按门寄存器与原参数区格式化并登记实际返回边界。 */
void call_log_syscall(call_scope_t *scope, const runtime_cpu_state_t *context,
                     const api_binding_t *binding, gaddr_t arguments, gaddr_t continuation);
/* 本承载线程、非 VEH、无项目锁；只读实际现场的 PC/SP 与返回值。
 * runtime 选择实际帧的 call_scope 并传入，只消费本范围的待返回日志，不读取 Uc。
 * returned 仅本次借用，来自已有 runtime CPU；不新增 callback 返回采集。 */
void call_return(call_scope_t *scope, const runtime_cpu_state_t *returned);
```

每个内置导出的 HOOK 入口都是一个薄包装，保持目标函数的真实原型；x86 的调用约定和清栈责任也遵循该原型。包装以 `&api_exports[i].binding`（`i` 为该绑定的 `api_export_index_t`）作为内部实现的第一个实参，原目标取自 `b->target` 这一全局发布值。

`call_prepare` 命中绑定时，只把交接 CPU 现场的 PC 改为 `b->hook`，参数与返回地址仍保留在样本原帧中。包装在 GUEST 域的样本栈上执行，返回样本代码时经 NX 与 landing 回到宿主。HOOK 不依赖线程暂存，也没有“入口读一次”的时序约束。原型相同的别名（含同一 HOOK 在不同模块的直接导出）各自使用一个包装，共享内部实现。

syscall 的自定义入口、门帧和续行归[syscall](syscall.md)。服务号表直接提供固定 binding 和 syscall_hook；runtime 准备实际入口后调用 call_log_syscall。普通 call_prepare 不参与 syscall 入口选择。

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
    E->>E: 从实际返回现场继续仿真
```

HOOK 的 C 帧保留在样本栈上；原 API、回调前后的执行以及结果处理均使用样本环境。真实形参、必要的原请求和局部返回值共同表达本次业务。嵌套公开执行返回只结束本次 HOST 执行帧，不撤销仍在 Windows 栈上的待返回日志；记录由真实返回消费，到达异常或关闭完成落点时丢弃本范围余项。完整环境交接见 [runtime](runtime.md#环境切换)。

对于内存保护、延时、反调试、画像输出及 UI 自动确认等干预，具体 HOOK 在消费完本次输出和状态后，直接调用 [trace_log / call_log_result](trace.md#干预行为记录)，打印动作、必要的前后值和实际结果。干预行包含返回值时使用 `call_log_result`，使该调用不再另行输出结果行。日志值来自准确原型的形参及局部返回值；没有取得的原值直接省略，不为日志额外执行原 API。干预日志独立于 SDK 签名和 `g_log_calls`。

HOOK 不保存或恢复 LastError、TEB.LastStatusValue。内部辅助操作在各自边界保证不污染这两个值；模拟或重定向需要设置错误值时，直接写入当前真实环境。私有资源按实际取得时点和所有权处理。

## 内存效果完成点

内存 HOOK 在返回样本前完成结果消费、我方输出修正和 region 提交；成功、部分完成与失败的提交时序、Protect 收束、SEC_IMAGE 去 X 以及样本原有保护与普通模块行为的边界归 [memory](../handlers.md#内存-api-处理)。原调用或回调产生的原生异常沿 Windows 搜索、继续及展开，不捕获后转为返回值或后端 fatal，也不重放调用。

UI 的直接确认结果及保留真实回调的确认消息由 [ui](../handlers.md#ui-自动确认) 承担。dispatch 不运行 GUI 策略，不合成 DLGPROC 或 TaskDialog 的生命周期与返回值。

## 控制流入口

Suspend/Resume 直接调用 Windows；受管 Get/Set 在 [thread handler](../handlers.md#控制流操作时序) 内直接读写目标 Uc CPU。样本的异常、继续、展开及线程退出/终止入口经 runtime 恢复样本环境和原调用帧后直入 Windows。仿真故障的投递归 [exception](exception.md#仿真指令故障向-windows-投递)，call 不参与异常分派。

## 日志、解析与签名

内部日志开关 g_log_calls 默认为 true。call_prepare 对普通目标执行一次 api_match，并按 binding.hook 选择入口；call_log_syscall 直接借用服务号表提供的 binding，入口已由 syscall_prepare 确定。两者均借用 binding.signature 打印参数。签名关联、导出别名选择和模块生命周期全部归 [api 的模块索引](api.md#注册与填表)。dispatch 不查询内存归属、不读取导出表、不执行 sigdb_find，也不维护独立日志符号缓存。

已识别名称但没有签名时，调用前直接打印 binding.name，不带括号，不读取参数或猜测返回类型；有 handler 时仍执行既定干预。没有 handler、也没有签名的普通导出只打印名称，不压入待返回记录。无签名的 handler 仍按既有规则压入仅供干预结果标记的记录。日志关闭时不打印名称或参数、不压入记录，handler 和干预日志照常执行。

参数内函数指针同样使用 api_match，命中时显示 binding.name，即使该名称没有 SDK 签名；未命中只显示地址。GetProcAddress / LdrGetProcedureAddress 沿 Windows 原流程执行，不另存请求名或建立解析 HOOK。转发和同址别名的选择使用模块登记结果，不恢复原导入名。SDK 签名只适用于对应真实原型，私有 DLL 同名导出不能据此承诺原型正确。

取得名称与签名后，dispatch 在替换目标前，从本次交接 CPU 现场及对应调用帧读取参数，按声明顺序打印 `函数名(参数内容, ...)`。普通 API 使用原调用帧；syscall 按原始门映射读取：AMD64 首参取 R10，其余寄存器参数取 RDX/R8/R9，栈参数来自原 RSP+0x28；x86 来自 EDX+8 或 EDX。封装所接收的参数视图不作为 NT 参数打印。复杂结构体沿生成布局展开并保留字段名，普通参数不带名称或类型；各类值的打印形式归 [trace](trace.md#调用时记录)。实际参数观察失败的表达归 [trace](trace.md#调用时记录)，不投递 guest 异常或改变本次调用。

SDK 头文件批量提供常见 Windows API 的签名和布局。生成阶段排除不支持的 ABI，运行时只消费生成结果。内容分类使用根值布局，传递位置只使用生成的位置描述，不保留供输出的类型名。

普通调用准备及系统调用日志借用本次 `runtime_cpu_state_t`，按 CS 段缓存的实际执行架构选择 ABI。指针宽度来自参数根布局；参数、指针内容和返回地址使用完整 guest 地址。参数和直接返回值使用生成的位置描述，从本次已有 CPU 只读取值；间接返回只保存入口隐藏指针地址及实际读取结果。Windows CONTEXT 转换和安装仍只归 runtime。

取值视图仅属于本次格式化调用栈：ABI 视图借用 CPU、位置描述及栈参数区锚点，内存视图只持有 guest 地址。成员遍历推进逻辑偏移，从位置片段的交集读取所需字节；间接值解析指针后转为内存视图，不分配整份聚合值副本。视图、CPU 指针与展开链均不进入 pending，也不驱动目标调用或参数传递。

## 待返回状态与接口

```c
/* dispatch 私有记录：每实例 call_state_t 持有 LIFO；只有 dispatch 改写计数、容量及 reported。
 * 每个实际执行帧持有 call_scope_t；分析返回保留仍在途记录，到达异常或关闭完成落点时丢弃本范围余项。 */
typedef struct call_pending {
    _Alignas(8) uint64_t signature_address; /* 借用签名地址；零表示无签名，只供标记 */
    gaddr_t return_pc;                /* 普通调用：入口栈顶返回地址；syscall：门续行 */
    gaddr_t entry_sp;                 /* 进入目标时的 SP；landing SP 高于它表示调用帧已弹出 */
    gaddr_t result_address;          /* 间接返回入口读取的隐藏缓冲区地址 */
    uint8_t reported;                 /* HOOK 已在干预行中打印返回值 */
    uint8_t code64;                   /* 本次调用 ABI；只与相同 ABI 的返回现场比较 SP */
    uint8_t direct_syscall;          /* 无handler系统门返回时SP不变，只在PC等于续行时完成 */
    uint8_t result_address_read;      /* 仅间接返回有效，表示实际读取隐藏指针成功 */
} call_pending_t;
```

```c
typedef struct call_state call_state_t;
typedef struct call_scope { _Alignas(8) uint64_t state_address; uint64_t base; } call_scope_t;
struct call_state {
    _Alignas(8) uint64_t pending_address;
    uint64_t pending_count, pending_capacity;
};
call_state_t *call_state_create(void); /* 实例取得；关闭参数日志时不分配 */
void call_state_destroy(call_state_t *state); /* 实例关闭时回收 */
call_scope_t call_scope_begin(call_state_t *state, bool nested);
void call_scope_discard(call_scope_t *scope); /* 到达异常或关闭完成落点时丢弃本范围余项 */
```

scope、state 及 pending 的共享字段使用固定 64 位地址/计数与单字节标记，地址与计数在两种 ABI 下均保持 64 位；每实例只有一份数组，由 dispatch 写入，实例关闭时回收。同一实例的执行同步遵循 UC 接口前提，不增加共享锁。地址只借用当前进程对象，签名图仍由原 HOST 格式化路径消费。

## 待返回记录与范围

dispatch 在参数行之后建立本次调用的待返回记录，真实返回时由 `call_return` 消费。结果行文本见 [trace 的调用结果记录](trace.md#调用结果记录)。

待返回记录不逐项保存 owner，因为每个 Uc 实例已经拥有独立的 `call_state`。同实例嵌套执行以当前记录数作为 `call_scope_t.base`；新进入或恢复另一实例时，基线为零。公开执行返回不按嵌套深度撤销记录；尚未返回的 Windows 调用仍保存在所属实例数组中，不与其它实例的 SP 或返回地址比较。

展开期间正常返回的 API 继续消费实际结果，分析暂停保留在途记录。到达公开异常完成落点或[实例关闭](runtime.md#实例关闭)完成落点时，runtime 调用 `call_scope_discard` 将记录数退回本范围基线。同层 Windows 回调共用当前范围。实例关闭时释放数组；实例存活期间复用已有容量，真实线程的日志文件仍由线程资源所有者管理。

消费循环按实际 HOST 续行帧的基线与 guest SP 判断哪些调用帧已结束，不比较不同实例或不同 guest ABI 的 SP。Windows callback 使用所属实例的实际 HOST 续行范围；TLS 普通返回不建立专用结果日志边界，其尾调用 API 不在此补记结果。分析暂停后仍使用同一实例 LIFO，供原 Windows 帧实际返回时消费；结束 HOST 嵌套帧本身不表示 Windows 调用已经结束。

```mermaid
sequenceDiagram
    participant D as dispatch
    participant P as 所属 Uc 的待返回记录栈
    participant H as HOOK / 原 Windows 函数
    participant E as env NX landing
    participant T as trace_log
    D->>T: 参数行
    D->>P: 压入 {签名, 返回 PC, 入口 SP}
    D->>H: 进入 HOOK 或原目标
    opt HOOK 在干预日志中已表达结果
        H->>P: call_log_result 标记当前层栈顶已报告
    end
    H-->>E: 按原 ABI 返回样本，受管落点经 NX
    E->>D: call_return：本次实际返回现场
    loop 记录数高于当前层 calls.base，且栈顶入口 SP 低于当前 SP
        D->>P: 弹出栈顶
        opt PC 等于返回 PC、未标记已报告且 ret 非 NULL
            D->>T: 结果行
        end
    end
```

| 项 | 规则 |
|---|---|
| 写入 | g_log_calls 开启时，dispatch 在打印参数行后、进入 HOOK 或原目标前压入一条记录；HOOK 路径即使没有签名也压入（签名为 NULL，只用于标记），使 HOOK 执行期间栈顶就是本次调用 |
| 返回 PC / 入口 SP | 普通调用为入口栈顶返回地址与入口 SP；syscall 为门续行与适配后临时帧的入口 SP |
| 消费 | runtime 在原生交接返回后调用 `call_return`，仅消费当前帧 `calls.base` 以上的记录。范围内普通调用若入口 SP 不低于当前 SP，表示调用仍在进行（如原 API 内回调），予以保留；AMD64 直接系统门在 SP 等于入场值且 PC 等于门续行时消费结果 |
| 放弃 | 调用帧已弹出但 PC 与返回 PC 不符时，只移除该条记录。到达公开异常完成落点或[实例关闭](runtime.md#实例关闭)完成落点时，记录数退回本范围基线，余项不打印结果。嵌套执行返回和分析暂停均保留在途记录，包括展开期间的暂停 |
| HOOK 结果 | `call_log_result` 只标记当前层范围内的栈顶；已在干预行表达返回值时不再打印结果行，未产生干预、沿原调用返回时照常打印；无活动层或本层没有记录时只写干预行 |
| 回收 | 所属 Uc 实例关闭时释放记录数组 |

### 真实返回现场

`call_return` 在同步调用期间只读借用 runtime 已有的 `runtime_cpu_state_t`，按实际 CS 选择架构并从已有 GPR、XMM/YMMH、FXSAVE 逻辑 ST0 读取生成描述涉及的片段。不新增返回现场采集、CPU 副本或 XSTATE 安装。返回值类型与位置见 [签名契约](trace.md#abi-位置与取值)。

入口处在调用原目标前提取间接返回隐藏指针，pending 由所属 Uc 持有地址及 `result_address_read`。此标记区分实际指针槽读取成功或失败，不检查指针内容是否合法。返回时读取指针所指对象；入口槽或对象读取失败只打印 `<unreadable>`。暂停保留地址，实际异常/关闭完成后随本范围记录丢弃，不保存参数或对象内容。

日志保护两个当前错误值；待返回记录仍按原有规则弹出、去重与失效。TLS callback 按同原型直接调用，普通返回及 Windows 展开沿系统真实帧执行，不采集日志返回寄存器或建立 callback leave/post/abandon 协议。TLS 内普通 API 到达通用日志边界时照常记录。

## 干预结果标记

```c
/* 本线程、无项目锁、非 VEH。按 UTF-16 代码单元数读取借用的文本，返回带 L 前缀和引号的 UTF-8 文本。
 * 调用方打印后用 common_free 释放，分配失败沿 common 致命路径处理。 */
char *call_format_wide(const wchar_t *text, size_t count);
void call_log_result(const char *format, ...);
```

`call_log_result` 在 call_log.c 中共源编译。HOST 调用从 runtime_current_calls 借用当前 scope，PE32 中 AMD64 调用从当前原生帧借用同一 scope 地址。两者都在实际报告时重新读取 state、当前 pending 根和计数，再标记本范围栈顶；不缓存 pending 元素或 reported 指针。地址槽按同一固定 64 位布局访问，x86 取回原指针不增加来源判断或窄化校验。两种编译版本都将本地 va_list 交给同 ABI 的 trace_vlog，不增加同步切回 C32 的日志协议。

runtime 只保存不透明 state 与本层 scope，并明确传给 call_prepare / call_return。call_log_result 经 runtime_current_calls 取得当前实际帧范围，只标记本范围栈顶，再调用 trace_vlog 写文本。trace 不包含 dispatch 或 runtime 内部布局。参数日志关闭时仍打印干预行。
