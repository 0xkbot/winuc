# 系统调用门（syscall.c）

本页是 [API 分发](api.md) 中 `src/backend/runtime/api/syscall.c` 的完整契约。

## 系统调用门与静态服务槽位

本部分从 guest 执行系统调用指令开始，说明后端如何按服务号读取静态槽位、选择 syscall handler 或经原生门入口执行真实门指令，并在回到样本后继续仿真。本页的“门”指样本实际执行的 SYSCALL、SYSENTER 或 INT 2E 指令。只有 Unicorn 实际执行到这些指令且用户 hook 未处理时才进入本部分；普通 Windows API 调用沿其原调用链进入系统服务，不经过本部分。

系统调用与普通函数调用分开记录：门指令的下一条指令就是返回地址，进入目标前把它压入本线程的系统调用待返回记录，返回现场 PC 等于返回地址时弹出并打印结果行。系统调用记录、状态与接口归本模块，普通函数调用记录见 [call](call.md#待返回状态与接口)。

- 门种类与返回地址来自本次内层退出（`runtime_syscall_exit`）。返回地址是本条门指令的下一条指令，必定存在。
- 门准备在 HOST 完成，把交接 CPU 的 PC 指向 syscall handler 或本 ABI 的原生门入口，并在本线程门帧栈压入一帧；寄存器、SP 和原参数区保持样本原样，不写 guest 栈，不生成代码，不持有跨调用状态。
- 系统服务以及 Windows/Wine 内部如何执行、如何回到返回地址，不在本契约范围；后端只消费控制回到返回地址（受管页）后经 NX 交回的实际现场。
- 跨端只使用[同一环境切换机制](../execute.md#唯一环境切换契约)。
- 系统调用与普通函数共用 handler 主体与只读签名图，但定位独立：槽位只持有名称、签名及 syscall handler 入口，不引用普通导出函数项，不扫描 ntdll 动态建表、排序或搜索服务号。

## 系统调用控制流

服务槽位在编译期分别生成 Wine 与 Windows 两个平台版本，每个平台再按实际 ABI 分表，具体来源见[构建期槽位数据](#构建期槽位数据)。运行期只读借用 common 的既有 `g_platform_wine` 选择平台表，再按实际 ABI 和 EAX 直接取槽；不读取 ntdll 导出或入口指令，不分配、排序或建立服务索引，也不保存另一份平台标识或选表状态。

```mermaid
flowchart TD
    WINE["构建期：固定 Wine 12 的各 ABI 服务号"] -.-> SLOTS["分别生成 Wine / Windows 静态槽位<br/>共用同 ABI 的名称、签名与 syscall handler"]
    WINDOWS_DATA["构建期：测试机提取或微软官方下载的<br/>对应版本 x86/x64 ntdll.dll 服务号"] -.-> SLOTS
    SLOTS -.-> SLOT["按 g_platform_wine 和实际 ABI 选择数组<br/>按 EAX 直接读取槽位"]
    INSN["Unicorn：SYSCALL / SYSENTER / INT 2Eh<br/>用户 hook 未消费"] --> EXIT["runtime_syscall_exit<br/>或 runtime_cpu_exception 的 INT 2Eh 路由<br/>写入门种类与返回地址（下一条指令）"]
    EXIT --> LOOP["退出内层 → runtime_execute 内部循环<br/>uc_win_x86_state_get"]
    LOOP --> PREP["syscall_prepare<br/>按门 ABI 取得原参数区地址"]
    PREP --> SERVICE{"本次服务是否属于 NT 服务范围？"}
    SERVICE -->|是| SLOT
    SERVICE -->|否，win32u / win32k| DIRECT
    SLOT --> KIND{"slot.entry 是否非零？"}
    KIND -->|否| DIRECT["PC = context_syscall_gate[code64][gate]<br/>门帧栈压入 {sp, next_pc}<br/>寄存器、SP、原参数区保持原样"]
    KIND -->|是| HANDLER["PC = slot.entry<br/>门帧栈压入 {sp, next_pc}<br/>寄存器、SP、原参数区保持原样"]
    DIRECT --> LOG["call_log_syscall：槽位名称与签名<br/>ret 非 void 时压入系统调用待返回记录：返回地址"]
    HANDLER --> LOG
    LOG --> TRANSFER["context_transfer：安装 GUEST"]
    TRANSFER --> GUEST["GUEST：原生门入口执行真实门指令，或 syscall handler<br/>内部执行不在契约范围"]
    GUEST --> RETURN["原生出口跳到 next_pc（受管页）→ NX → HOST<br/>导入 CPU → syscall_return 按返回 PC 匹配并弹出 → 打印结果行 → 继续仿真"]
    GUEST -->|原生异常| SYSTEM["Windows/Wine 原异常路径<br/>不截获、不重写 PC 或 ExceptionAddress"]
```

门指令或 handler 产生的原生异常直接交 Windows/Wine，不保存异常 PC 映射，不改写 ContextRecord 或 ExceptionAddress。待返回记录归 syscall：分析停止、执行返回与系统未处理异常通知均保留在途记录，控制回到返回地址并匹配后才消费。

## 系统调用记录

系统调用只在 HOST 记录与消费，与普通函数调用的记录互不读写。`runtime_host_tls_t.syscall` 位于唯一的 HOST 后端线程块，唯一持有待返回记录数组；只有 syscall 的 HOST 调用路径读写，GUEST 的 syscall handler 不接触。

```c
/* syscall 私有记录：本线程 runtime_host_tls_t.syscall 持有 LIFO；只有 syscall 改写计数与容量。
 * 入口只在槽位签名有非 void 返回时压入；返回现场 PC 等于 return_pc 时弹出并打印结果行。
 * 分析停止、执行返回及未处理异常通知均保留在途记录；Uc 关闭时回收。 */
typedef struct syscall_pending {
    _Alignas(8) const api_signature_t * __ptr64 signature; // 入口槽位签名借用；返回解码读取，记录不拥有签名图
    gaddr_t return_pc;      /* 门指令的下一条指令；入口写入，返回选定记录的唯一依据 */
} syscall_pending_t;
typedef struct syscall_state {
    _Alignas(8) syscall_pending_t * __ptr64 pending; // syscall 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
} syscall_state_t;
/* syscall 唯一权威槽；
 * 为 runtime_host_tls_t.syscall 字段（见 thread 的后端线程 TLS 统一布局），只在 HOST 调用路径读写同一字段。
 * 初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭释放 pending 并清零三个字段。 */
```

| 项 | 规则 |
|---|---|
| 写入 | `call_log_syscall` 在按槽位签名打印参数行后、进入 syscall handler 或真实系统服务前，对签名有非 void 返回的系统调用压入一条记录；无签名或 void 返回不压入 |
| 返回地址 | 门指令的下一条指令，由本次门退出提供；入口写入 `return_pc` |
| 消费 | runtime 恢复 HOST 后调用 `syscall_return(state, returned)`。从栈顶向下找第一条 `return_pc` 等于返回现场 PC 的记录；找到则丢弃其上记录（该调用已返回，其上记录已结束），弹出该记录，按签名从返回现场读值并打印结果行 |
| 未匹配 | 没有记录的 `return_pc` 等于返回现场 PC 时记录栈不变，不补打印结果；系统未处理异常通知不清空记录 |
| 停止 | 分析停止保留在途记录，包括展开期间的停止 |

`syscall_pending` 与 `syscall_state` 的指针、地址和计数固定为 64 位；地址只借用当前进程对象。系统调用不经普通函数的 SP 或位数判定，返回地址与门处原参数区都不写入记录。

## 静态服务槽位声明

```c
/* runtime_int.h；syscall 所有，构建时生成并链接，进程期只读。
 * 所属数组确定平台与实际 ABI，数组下标就是该平台的服务号；不保存普通导出函数项或目标地址。 */
typedef struct syscall_slot {
    const char * __ptr64 name; /* 静态服务名称；本次入口日志消费。 */
    const api_signature_t * __ptr64 signature; /* 同 ABI 生成签名图的只读借用；参数和结果日志消费。 */
    gaddr_t entry; /* 本 ABI 的 syscall handler 入口；0 表示不干预，经原生门入口进入真实系统服务。 */
} syscall_slot_t;
/* 由现有签名生成流程分别输出 Windows / Wine NT 槽位，具体编号来源归构建期槽位数据。
 * syscall_prepare 只读 g_platform_wine 选平台，再按实际门 ABI 选数组。
 * 两个平台数组引用同 ABI 的既有签名和 handler，名称、签名和入口随映像存活，
 * 不分配、不登记，也不依赖 DLL 导出索引发布。 */
#if !defined(_WIN64)
extern const syscall_slot_t syscall_slots_windows_x86[];
extern const syscall_slot_t syscall_slots_wine_x86[];
#endif
extern const syscall_slot_t syscall_slots_windows_x64[];
extern const syscall_slot_t syscall_slots_wine_x64[];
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
void runtime_syscall_exit(uc_engine * __ptr64 uc, runtime_syscall_gate_t gate);
```

**类型定义位置：** `src/backend/runtime/runtime.h`（`enum runtime_syscall_gate`）。

服务号取 EAX。`g_platform_wine` 决定使用 Wine 还是 Windows 编号，实际 CS 决定本次 ABI：AMD64 使用 SYSCALL，x86 使用 SYSENTER / INT 2E；不同平台、不同 ABI 的静态服务槽位互不混用，后端编译位数不参与运行期选表。下表只说明门指令处参数的原始位置，即 handler 与日志读取参数的位置；原 `UC_HOOK_INSN` 及其它中断仍按其既定语义消费。

| 门 | 前四参数 | 原参数区起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

其它模式下的指令语义、CPU 故障和系统异常沿 Unicorn 与 Windows/Wine 原流程处理；后端不为判断错误类型另行复制并原生执行一条原门指令。

## 原生门代码与返回出口

门指令本身不留栈返回地址，硬件只回到门指令的下一条。每个 ABI 在后端映像的原生代码段提供一份门入口，入口执行真实门指令；门返回后与 syscall handler 共用一段原生返回出口，从本线程门帧栈（`runtime_host_tls_t.syscall_gates`）取得 `next_pc` 并跳转。原生代码位于后端模块的非受管页，不被仿真，也不生成代码。

门帧栈按在途门调用嵌套记录：`syscall_prepare` 在 HOST 按 `context` 的 SP（门指令处）与 PC（下一条）压入一帧；返回出口在 GUEST 按当前 SP 从栈顶向下找第一条匹配帧，丢弃其上记录，弹出命中帧后跳转到它的 `next_pc`。kernel user callback 中嵌套执行的门各自成帧；异常展开丢弃的门帧在其后的匹配中一并丢弃，不残留状态。线程内同时最多 `SYSCALL_GATE_DEPTH` 帧，满时 `syscall_prepare` 沿 common 致命边界记录并终止。

```c
/* runtime_int.h；syscall 所有；位于 runtime_host_tls_t.syscall_gates。
 * HOST 在门准备时压入；GUEST 原生返回出口按当前 SP 匹配并弹出；两者都只由本线程顺序执行。 */
typedef struct runtime_syscall_gate_frame {
    uint64_t sp;      /* 门指令处的 SP（交接 context 的 SP） */
    uint64_t next_pc; /* 门指令的下一条指令，返回出口的目标 */
} runtime_syscall_gate_frame_t;
enum { SYSCALL_GATE_DEPTH = 8 };
typedef struct runtime_syscall_gate_stack {
    runtime_syscall_gate_frame_t frames[SYSCALL_GATE_DEPTH];
    uint64_t count; /* 有效帧数 */
} runtime_syscall_gate_stack_t;
```

| 项 | 规则 |
|---|---|
| x64 门入口 `context_syscall_gate_syscall` | 执行真实 `syscall`；返回后只用 SYSCALL 本身允许破坏的 RCX/R11 取得 HOST 后端块与门帧栈，匹配当前 SP 后跳到 `next_pc`；RAX 的服务结果与其余寄存器保持不变 |
| x86 门入口 `context_syscall_gate_sysenter` | 按 Windows 快速系统调用约定以 EDX=ESP 执行 `sysenter`；返回后用门约定允许破坏的寄存器走同一出口 |
| x86 门入口 `context_syscall_gate_int2e` | 按 Windows `INT 2Eh` 约定执行真实 `int 2eh`；返回经同一出口 |
| 返回出口 `context_syscall_exit_tail_x64` / `context_syscall_exit_tail_x86` | 每 ABI 一段；handler 主体以 NTSTATUS 返回后进入，按当前 SP 匹配门帧栈并跳到 `next_pc`；只使用该 ABI 门约定允许破坏的寄存器 |
| HOST 后端块定位 | 与 `common_thread_tls()` 相同的 TLS 访问路径读取本模块的 `common_host_tls_slot`，其值即 HOST 后端块地址，再按固定偏移读门帧栈：原生 x64 经 TEB64 TLS vector 本模块槽；WoW64 的 PE32 内嵌 AMD64 代码经 TEB64 与 TEB32 的实际关系读 TEB32 TLS vector 本模块槽（[WoW64 关系](../../../windows/wow64.md#跨模式执行与-wow64)）；x86 经 TEB32 槽 |
| 受管返回 | `next_pc` 位于受管页，到达时按我方 NX 交回 HOST，`syscall_return` 按返回 PC 匹配 |

x86 门在 WoW64 下的语义：门入口按原样执行该 ABI 的门指令，指令在兼容模式下的实际效果、故障与异常由处理器及 Windows/Wine 如实处理；后端不做 32→64 位转换，不替样本生成 `Wow64Transition` 路径，也不改写指令。样本按真实 Windows 方式经其他转换入口进入系统的代码不经过本模块。

```c
/* 原生门入口与返回出口：属于 context_carrier 的原生代码承载，x64 位于 PE32 内嵌 AMD64 段。
 * 入口按门 ABI 进入，不接收 C 形参，不写 guest 栈；出口按当前 SP 匹配 runtime_host_tls_t.syscall_gates。 */
extern const uint8_t context_syscall_gate_syscall[];   /* x64 */
extern const uint8_t context_syscall_gate_sysenter[];  /* x86 */
extern const uint8_t context_syscall_gate_int2e[];     /* x86 */
extern const uint8_t context_syscall_exit_tail_x64[];
extern const uint8_t context_syscall_exit_tail_x86[];
```

`SYSCALL_HANDLER` 入口由每 ABI 的进入包装建立正常 C 调用帧：包装在样本栈上按该 ABI 写入返回地址并预留 shadow space 与对齐，以普通调用进入 handler 主体，主体以 NTSTATUS 返回后由包装进入返回出口。这是该 ABI 的正常调用帧，不是向 guest 写入业务数据。无 handler 的服务由门入口直接执行门指令，不建包装帧。

## syscall handler 入口与参数宏

syscall handler 按系统调用惯例进入，不是带 C 形参的函数调用：入口状态就是样本门指令处的寄存器、SP 与原参数区，handler 完成后以 NTSTATUS 回到返回地址。参数由宏直接从入口寄存器和原参数区读取，没有参数副本、视图指针参数或额外调用帧。

```c
/* runtime_int.h。读取原参数区中第 slot 个机器字（从 0 开始）；area 是原参数区的完整地址。
 * 槽宽是本次门 ABI 的机器字，属于外部布局；读出的标量扩展为 64 位内部表示。 */
#define SYSCALL_STACK_ARG(area, type, slot) \
    (*(type const * __ptr64)((const BYTE * __ptr64)(area) + (slot) * sizeof(uintptr_t)))
/* SYSCALL_HANDLER(name)：声明按系统调用入口惯例进入的 handler。入口即门指令处的寄存器、SP
 * 与原参数区，无 C 形参；完成时 RAX/EAX 为 NTSTATUS，控制回到返回地址。
 * SYSCALL_ARG(type, index)：在该 handler 内读取第 index 个参数（从 0 开始）。
 * AMD64 的 0–3 取入口 R10/RDX/R8/R9，其余为 SYSCALL_STACK_ARG(原 RSP+0x28, type, index-4)；
 * x86 为 SYSCALL_STACK_ARG(原参数区, type, index)。只读取当前原型实际需要的参数。
 * 两个宏按门 ABI 由构建定义；入口寄存器的取得属于宏展开，不形成调用帧或参数包。 */
#define SYSCALL_HANDLER(name)     /* 按门 ABI 由构建定义 */
#define SYSCALL_ARG(type, index)  /* 按门 ABI 由构建定义 */
```

各模块的 syscall handler 用 `SYSCALL_ARG` 读取参数后，普通调用同一同原型 handler 主体；需要原函数时由所属模块已有的普通导出关联提供原目标，不从服务号反查地址。无 handler 的服务不增加逐服务入口，也不转调普通 NT 导出。原参数区借用至调用返回或 Windows 展开，不存入 TLS、实例或全局对象；读取的实际异常沿 Windows 分派与展开，不作预检，不转为后端致命失败。

普通 NT 导出按函数地址取得导出函数项的 `hook`；系统调用按 Windows/Wine 平台、实际 ABI 和服务号直接取得 `slot.entry`，两者没有槽位到导出函数项的引用。

## 门准备接口

```c
/* 内层 CPU 已经停止，由本线程在 HOST 中调用；调用方不持项目锁，不能位于 VEH 中。
 * context 是本次交接 CPU，gate 来自本次门指令退出。arguments 返回原参数区的完整地址，供日志取值。
 * NT 服务按 g_platform_wine、实际 ABI 与 EAX 直接读取对应平台静态槽位并返回只读借用；非 NT 服务返回 NULL。
 * slot.entry 非零时把 context 的 PC 设为 slot.entry；否则设为本 ABI 该门的原生门入口
 * （见原生门代码与返回出口）。两种情况都按 context 的 SP 与 PC（门指令下一条）压入
 * runtime_host_tls_t.syscall_gates 一帧；门帧栈满沿 common 致命边界处理。
 * 其余寄存器、SP 与原参数区保持原样；不写 guest 栈、不生成代码、不取得资源，也不经过 api_match、
 * 导出解析或名称/服务号搜索。context/arguments 只借用到返回；返回槽位不转移所有权。 */
const syscall_slot_t * __ptr64 syscall_prepare(runtime_cpu_state_t * __ptr64 context,
    runtime_syscall_gate_t gate, gaddr_t * __ptr64 arguments);
```

```c
/* 本线程在 Unicorn 仿真内层退出后调用；调用方不持项目锁，且不在 VEH 回调中执行。
 * 只记录已经准备好的系统调用，不负责选择目标、不选择普通 hook、不修改 PC。
 * name / signature 直接借用静态服务槽位；arguments 为原参数区地址，context 的 SP 为门指令处的原 SP。
 * 按门寄存器与原参数区格式化参数行；槽位签名有非 void 返回时压入本线程 syscall 待返回记录，return_pc 为 continuation。
 * continuation 是返回地址，即本条门指令的下一条指令；不取得名称、签名或参数区所有权，日志 IO 可阻塞，设施按可用契约使用。 */
void call_log_syscall(syscall_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 context,
                      const char * __ptr64 name, const api_signature_t * __ptr64 signature,
                      gaddr_t arguments, gaddr_t continuation);
/* 本线程 HOST、非 VEH、无项目锁；只读返回现场的 PC 与返回值。
 * runtime 传入 &runtime_host_tls_block.syscall；按返回现场 PC 匹配 syscall 记录栈，不读取 Uc。
 * returned 仅本次借用，来自已有 runtime CPU；结果日志 IO 可阻塞，不捕获内部地址错误并伪装为日志结果。 */
void syscall_return(syscall_state_t * __ptr64 state, const runtime_cpu_state_t * __ptr64 returned);
```

`syscall_prepare` 选定目标后，runtime 把槽位 `name` / `signature`、原参数区地址和返回地址交给 `call_log_syscall`，按需压入系统调用记录；之后沿现有 context 交接进入 GUEST。win32u / win32k 服务与 `entry == 0` 的 NT 服务一样以原服务号经原生门入口进入真实系统服务，不关联 NT handler 或日志签名；后端不把槽位当作系统服务白名单，不自行拒绝系统调用。本模块只认实际系统调用指令，不把普通间接 CALL 当作系统调用。

## 构建期槽位数据

完整布局与数组声明见[静态服务槽位声明](#静态服务槽位声明)。服务号是构建输入，Wine 与 Windows 分别采集、生成，不能共用一套编号：

| 平台版本 | 构建数据来源 | 按 ABI 生成的槽位 |
|---|---|---|
| Wine | 项目附带的固定 Wine 12.0-rc2，使用项目补丁后的实际系统模块；固定提交与补丁归 [Wine 构建与运行](../../../guide.md#wine-构建与运行) | `syscall_slots_wine_x86` / `syscall_slots_wine_x64` |
| Windows | 从 Windows 测试机器提取的实际 x86/x64 `ntdll.dll`，或从微软官方取得的对应版本 DLL 映像 | `syscall_slots_windows_x86` / `syscall_slots_windows_x64` |

从测试机器提取时，使用 64 位采集工具读取 `System32` 的 x64 模块与 `SysWOW64` 的 x86 模块，以实际映像的架构和版本确定构建来源。也可从微软官方符号服务器取得对应版本的 DLL 二进制，支持依据见 [Microsoft Debugging with Symbols](https://learn.microsoft.com/en-us/windows/win32/dxtecharts/debugging-with-symbols#symbol-servers)。构建期解析这些实际映像的 NT 导出与服务入口编号，再以服务名关联既有签名及 syscall handler；这项离线采集不改变运行期按编号直接取槽的契约。Windows 表的编号对应所采集的 Windows 系统版本，不由 Wine 编号推导，也不将单个版本的编号视为全部 Windows 10/11 版本的共同编号。

现有签名生成流程输出实际消费者需要的两个平台版本的 syscall 槽位及对应签名引用：WoW64 为 Wine、Windows 各生成 x86/x64 槽位，原生 x64 为两平台各生成 x64 槽位；生成定义按 HOST 数据布局编译，不在内嵌 AMD64 单元重复定义。同 ABI 的名称、签名及 handler 在两个平台表间共用，平台差异只体现在编号到槽位的映射。数组下标直接编码所属平台的服务号；handler 所属模块的 syscall handler 入口作为 runtime 内部链接符号供生成数组引用，按目标 ABI 选择实际链接版本，不新增发布地址函数、注册回调或第二份策略实现。未干预的 NT 服务仍保留名称及已知签名，`entry` 为 0；没有 SDK 签名时按既有名称日志契约处理。

运行期只读取初始化已发布的 `g_platform_wine`，按平台、实际 ABI 和原服务号直接取槽，不探测系统版本、遍历 ntdll 或从入口指令提取编号，也不另建按 Windows build 选择的运行期服务表。

普通 API 地址登记、DLL 装卸、别名归并和 `api_match` 不写入、不清除这些槽位。日志参数里的真实函数指针仍可按既有规则识别名称；待返回记录只保存返回实际需要的签名和边界，不保存槽位或普通导出函数项副本。

## 状态、所有权与期限

- 静态服务槽位归 syscall 所有，构建期生成并链接，进程期只读；不分配、不登记、不回收，不依赖普通函数地址索引的发布或 DLL 装卸。
- 系统调用不持有门代码；在途门帧由 `runtime_host_tls_t.syscall_gates` 按嵌套记录，返回出口匹配弹出，异常展开丢弃的门帧在后续匹配中一并丢弃；日志返回记录见[系统调用记录](#系统调用记录)，随匹配弹出或在 Uc 关闭时回收。
- 原参数区归样本，handler 与日志只在本次调用内借用。

## 失败边界

- `entry == 0` 的 NT 服务与非 NT 服务（win32u / win32k）以原服务号经原生门入口进入真实系统服务，不借用 NT 槽位、不增加逐服务入口，也不自行拒绝系统调用。
- `syscall_prepare` 只改写 PC 并在门帧栈压入一帧，不写 guest 栈、不取得资源；门帧栈满沿 common 致命边界记录并终止。
- 门指令或 handler 产生的原生异常直接交 Windows/Wine 系统异常路径，不截获、不保存异常 PC 映射、不改写 ContextRecord 或 ExceptionAddress。
- 系统服务的实际返回结果由 Windows 决定，后端不替换；门准备不等待系统服务完成，也不执行样本。
