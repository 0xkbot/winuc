# 系统调用门与服务号表

> 所属：[runtime 模块](../runtime.md)。

本文从 guest 执行系统调用指令开始，说明后端如何取得原参数、选择真实系统门或内置策略，并在 Windows 返回后继续仿真。服务号表只关联已有绑定和日志，不替代系统服务分派。

普通 Windows API 调用没有 handler 时，直接执行原函数，沿 Windows 的原调用链进入和返回系统服务，不经过本章的门准备。只有 Unicorn 实际执行到系统调用指令、且用户 hook 未处理时，才进入本章流程；没有 syscall handler 时直接进入真实系统门，不构造自定义 handler 调用帧。

## 类型与接口

### 系统门类型与退出接口

```c
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* 由实际 SYSCALL 指令退出产生；门准备选择相应真实 ABI 系统门。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 退出，参数视图按原 EDX 门帧解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;
/* Unicorn 在当前线程 HOST 执行段中调用；uc 只借用当前实例，
 * next_pc/gate 来自本条实际指令。本函数只提交退出输入，不执行 Windows 门，
 * 不阻塞或取得资源；内层完全退出后，由 runtime_execute 内部循环消费。 */
void runtime_syscall_exit(uc_engine * __ptr64 uc, uint64_t next_pc, runtime_syscall_gate_t gate);
```

```c
typedef const uintptr_t * __ptr64 syscall_args_t;
/* 此处描述真实 Windows 参数区，uintptr_t 保持本次外部 ABI 的机器字宽度，
 * 不改为统一内部元数据宽度。slot 从零开始，按该机器字大小计数。 */
#define SYSCALL_STACK_ARG(args, type, slot) \
    (*(type const * __ptr64)((const BYTE * __ptr64)(args) + (slot) * sizeof(uintptr_t)))
#if defined(_WIN64)
#define SYSCALL_PARAMETERS uintptr_t syscall_a0, uintptr_t syscall_a1, \
    uintptr_t syscall_a2, uintptr_t syscall_a3, syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) ((type)(uintptr_t)( \
    (index) == 0 ? syscall_a0 : (index) == 1 ? syscall_a1 : \
    (index) == 2 ? syscall_a2 : (index) == 3 ? syscall_a3 : \
    SYSCALL_STACK_ARG(syscall_args, uintptr_t, (index) - 4)))
#else
#define SYSCALL_PARAMETERS syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) SYSCALL_STACK_ARG(syscall_args, type, index)
#endif
```

### 系统门准备与回收内部声明

```c
/* 初始化线程在 API 索引和 ABI 绑定完成后、guest 执行前调用一次。
 * 调用方不持项目锁，也不能位于 VEH 中。本函数构造进程期只读服务表，
 * 不调用样本；实际分配失败沿 common 处理，普通读取异常交 Windows。 */
/* api导出索引完成后，从实际映射ntdll提取服务号并关联稳定binding；
 * PE64建立AMD64表，WoW64建立x86和AMD64表。读取异常沿Windows，分配失败记录后终止。 */
void syscall_init(void);
/* 所属线程在 HOST 中关闭唯一 Uc 或回收线程资源时调用。
 * 调用方不持项目锁，不能位于 VEH 中，且已保证在途调用不再使用门代码。
 * 本函数释放本线程代码链并清空链头，不执行 GUEST，也不取消 Windows 调用。 */
void syscall_close(void);
/* 内层 CPU 已经停止，由本线程在 HOST 中调用；调用方不持项目锁，不能位于 VEH 中。
 * context 是本次交接 CPU，continuation/gate 来自本次门指令退出。
 * arguments 返回原参数视图完整地址；收录时返回进程期只读 binding 借用，
 * context 已包含最终封装/系统门入口及实际 SP。未收录返回 NULL，仍交真实门。
 * context/arguments 只借用到返回。
 * 门帧写入不改权，普通写入异常沿 Windows 原流程；实际资源取得失败沿所属资源边界。
 * 本次准备不等待系统服务完成，也不调用样本；返回绑定不转移所有权。 */
const api_binding_t * __ptr64 syscall_prepare(runtime_cpu_state_t * __ptr64 context,
    gaddr_t continuation, runtime_syscall_gate_t gate, gaddr_t * __ptr64 arguments);
```

```c
/* 按 GUEST 实际 ABI 门帧进入，不作普通 C 调用；消费本帧并转到原续行，无额外资源。 */
void syscall_handler_return(void);
/* PE32 中的 AMD64 对应落点，仅按真实原生门帧进入；期限随后端映像。 */
void context_native_syscall_handler_return(void);
```

## 源文件、类型与接口

| 声明或类型定义 | 实现源文件 | 职责与消费者 |
|---|---|---|
| [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/syscall.c](../../../../src/backend/runtime/api/syscall.c) | `runtime_syscall_gate_t` 与指令退出；Unicorn 生产门输入 |
| [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h) | [src/backend/runtime/api/syscall.c](../../../../src/backend/runtime/api/syscall.c) | 门准备、参数宏、`syscall_entry_t`、`syscall_table_t`、`syscall_code_t`；call 记录原门参数，GUEST 执行真实门 |
| [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h) | [src/backend/runtime/context/context_x64.asm](../../../../src/backend/runtime/context/context_x64.asm) | 系统门返回桩；PE32 内 AMD64 对应代码随 context_x64.asm 的同源入口承载 |

跨模块接口统一归 runtime.h，层内协作声明归 runtime_int.h；服务号表由 syscall.c 唯一持有。门种类与续行 PC 来自本次内层退出，按参数交给门准备；门帧只属于当前真实调用，不保存跨调用的参数或返回协议。

门准备在 HOST 中完成，实际系统门及 syscall handler 在 GUEST 中执行。跨端交接只使用[同一环境切换机制](../execute.md#唯一环境切换契约)，而且两端 ABI 必须相同；必要的 ABI 变化先在所属端完成。门帧适配只满足实际系统门的输入与返回约定，不承担 x86 ↔ x64 的我方 ABI 切换，也不构成独立线程上下文。Windows 自身的 WoW64 服务链继续管理其工作栈、参数转换和系统返回，后端不把它改造成自有换栈接口。

阅读顺序为[门输入](#门种类) → [自定义入口](#自定义入口与参数宏) → [门帧与返回](#门帧与适配)。初始化与查找规则见[服务号表](#服务号表)。

## 函数控制流交接图

服务号表在初始化时构建，执行时只使用本次实际指令、CPU 和原参数地址。HOST 准备实际入口后，GUEST 执行真实系统门，或由自定义 syscall 入口提取参数并调用同原型 NT handler。

```mermaid
flowchart TD
    INIT["HOST 初始化：syscall_init<br/>syscall_table_init：解析两种 ABI 的 ntdll 门<br/>关联 api_binding_t"] -.-> FIND["syscall_find：按实际 ABI 与 EAX 查找"]
    INSN["Unicorn：SYSCALL / SYSENTER / INT 2Eh<br/>用户 hook 未消费"] --> EXIT["runtime_syscall_exit<br/>或 runtime_cpu_exception 的 INT 2Eh 路由<br/>写 gate、continuation、实际系统门指令退出"]
    EXIT --> LOOP["退出内层 → runtime_execute 内部循环<br/>uc_win_x86_state_get"]
    LOOP --> PREP["syscall_prepare<br/>从原 SP / EDX 取得参数地址"]
    PREP --> FIND
    FIND --> KIND{"是否有 syscall_hook？"}
    KIND -->|否| DIRECT["syscall_direct_code → syscall_code_install<br/>保留原参数，生成本次 ABI 门续行"]
    KIND -->|是| FRAME["构造实际 ABI handler 返回帧<br/>PC = binding->syscall_hook"]
    DIRECT --> LOG["有绑定：call_log_syscall"]
    FRAME --> LOG
    LOG --> TRANSFER["context_transfer：安装 GUEST"]
    TRANSFER --> GUEST["GUEST：真实门或 syscall handler<br/>syscall_handler_return / 原生对应桩恢复续行"]
    GUEST --> RETURN["实际返回受管代码 → NX → HOST<br/>恢复 HOST 后导入 CPU<br/>call_return → runtime_execute 内部循环"]
    GUEST -->|原生异常| SYSTEM["Windows/Wine 原异常路径<br/>不截获、不重写 PC 或 ExceptionAddress"]
    CLOSE["所属唯一 Uc 关闭 / 线程回收<br/>HOST：syscall_close()"] --> FREE["沿 syscall_thread_codes 释放门代码<br/>清空本线程链头"]
```

门指令原生异常直接交 Windows/Wine，不保存异常 PC 映射，不改写 ContextRecord 或 ExceptionAddress。直接门代码链归 syscall，pending 日志归 call；停止后同一线程的唯一 Uc 继续使用，Uc 关闭或线程回收时分别释放；准确栈布局及实际 Windows 门行为见[门帧与适配](#门帧与适配)。

## 门种类

本页的门指实际SYSCALL、SYSENTER或INT 2E指令；续行是本条指令的下一PC。
参数视图只借用原参数区，门帧和返回桩满足当前GUEST真实调用和清栈约定，不是业务函数请求或另一线程上下文。
原UC_HOOK_INSN及其它中断仍按其既定语义消费。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h)（`enum runtime_syscall_gate`）。

服务号取 EAX。实际 CS 决定本次执行 ABI：AMD64 使用 SYSCALL，x86 使用 SYSENTER / INT 2E；WoW64 的两种 ntdll 表互不混用，后端编译位数不参与选择。

| 门 | 前四参数 | 参数视图起点 |
|---|---|---|
| AMD64 SYSCALL | R10、RDX、R8、R9 | 原 RSP+0x28，第五参数 |
| x86 SYSENTER | 全部在参数区 | EDX+8，第一个参数；[EDX] 是 KiFastSystemCall 存根返回地址，[EDX+4] 是调用方返回地址 |
| x86 INT 2E | 全部在参数区 | EDX，第一个参数 |

上述表只定义实际 Windows 门的调用 ABI。其它模式下的指令语义、CPU 故障和系统异常沿 Unicorn 与 Windows/Wine 原流程处理；后端不为判断错误类型另行复制并原生执行一条原门指令。Python 用户 hook 保留原指令入口语义。

`syscall_prepare` 按上表读取本次门输入，并按下述门帧契约安排实际 NT 入口或自定义封装及返回续行。

## 自定义入口与参数宏

原 NT handler 保留完整 NT 函数原型及原策略。自定义 syscall 入口仅提取参数并调用该 handler；不另写画像、内存或线程策略。入口在 GUEST 域、样本栈及本次样本 TEB 环境运行，参数区借用至真实调用返回或 Windows 展开，不存入 TLS、实例或全局对象。

| 封装动作 | ABI 与访问边界 |
|---|---|
| AMD64 参数 | R10 → C ABI 的 RCX，RDX/R8/R9 保持；第五个内部参数为原始栈参数视图 |
| x86 参数 | 只传原参数视图 |
| 宏读取 | 只读取当前原型实际需要的参数，不提前复制整段参数 |
| 指针内容 | 原 handler / Windows 在原路径访问 |
| 读取实际异常 | Windows 沿真实封装及 handler 帧分派、展开；不作预检，不转为后端致命失败 |

普通 NT 导出继续选择 api_binding_t.hook；syscall 选择 syscall_hook。两个固定入口由所属绑定初始化写入一次，封装直接调用同一原型 handler。无 handler 的服务不增加逐服务封装，也不转调普通 NT 导出。AMD64 保持原参数现场进入系统门；x86 以原参数区进入线程的真实 WoW64 转换门。

## 门帧与适配

`syscall_prepare` 只在 HOST 准备本次入口，不执行 handler。之后 call 使用原门寄存器和 arguments 格式化参数，并以实际入口 SP 登记待返回项（直接系统门仍为原 SP），不把封装输入当作普通 NT 参数帧。签名只用于日志取值；按真实 ABI 直接读取，不把内部地址错误转换为观察失败。runtime 沿现有 context 交接进入 GUEST，HOST 续行仍由系统 CONTEXT 恢复，见 [runtime](../runtime.md)。

AMD64 自定义 syscall 封装使用下列布局。S 表示封装返回到返回桩时的 RSP，因此封装函数入口 RSP 为 S-8。home 区是普通 x64 调用方为寄存器参数预留的存储空间，不是另一份参数副本：

| 位置 | 内容 |
|---|---|
| S-8 | 门返回桩地址 |
| S+0x00…0x1F | Win64 home 区（调用方预留的寄存器参数槽） |
| S+0x20 | 原始栈参数视图指针 |
| S+K | 用于返回及 Windows 展开的机器帧：续行 RIP、CS、入口 RFLAGS（去掉 RF）、原 RSP、SS |

自定义封装 K=0x30，只传一个视图指针。AMD64 无自定义入口时不构造门帧、不调用普通 NT 函数入口，也不复制栈参数：保持原 RSP、R10/RDX/R8/R9 与 EAX 服务号进入真实系统门。Windows 使用 SYSCALL；固定 Wine 使用其 ntdll 相同的共享页分派门，依据固定 Wine 12.0-rc2 的 [__ASM_SYSCALL_FUNC](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/include/wine/asm.h) 与实际 AMD64 ntdll 入口。该版本分派器将 call 返回地址回退 11 字节至首个系统门返回位置，原生落点按这一真实返回布局放置续行跳转，不增加参数副本；依据 [__wine_syscall_dispatcher](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/signal_x86_64.c)。返回后只把 RCX 归一为 guest 续行 PC，再从该 PC 恢复仿真。服务号未收录时同样交系统决定结果。日志始终观察原始门寄存器与原 RSP+0x28，不以转交布局或 SDK 参数数量驱动执行。

**类型定义位置：** [src/backend/runtime/api/syscall.c](../../../../src/backend/runtime/api/syscall.c)（`struct syscall_code`）。

```c
/* HOST生成并串接本线程代码，按指令字节复用，不保存另一份查找键或CPU快照。
 * AMD64代码固化续行，x86固化必要恢复常量，原参数始终留在原地址。
 * 原生CPU只执行bytes；停止和callback保留在途代码，Uc关闭/线程回收由syscall_close释放。 */
typedef struct syscall_code {
    struct syscall_code * __ptr64 next; /* 本线程 HOST 串接取得的代码节点；syscall_close 遍历并释放。 */
    BYTE bytes[48]; /* 本次续行/ABI 恢复常量生成的代码；CPU 借用执行，存活至在途使用结束后关闭。 */
} syscall_code_t;
/* syscall_code_install发布唯一链头，HOST读写；syscall_close遍历释放并清零。 */
static __declspec(thread) syscall_code_t * __ptr64 syscall_thread_codes;
```

代码链仅在本线程 HOST 读写，不加跨线程锁，不因 GUEST 执行 bytes 而允许其访问链元数据；定位遵守[后端 TLS 定位](../thread.md#后端-tls-定位)。真实在途调用收尾前代码始终有效，停止不释放，关闭不取消或展开 Windows 调用。

AMD64 自定义入口返回桩以 MASM PROC FRAME / PUSHFRAME / ALLOCSTACK 0x30 描述实际布局。正常返回时，该桩将续行 PC 写入 RCX、入口 flags 写入 R11，再通过 `iretq` 恢复 PC、flags 和原 SP；RAX 保留 NTSTATUS。异常越过真实 NT handler、封装及门帧时，由 Windows 搜索和展开到 guest 调用方，不另设 leave/post/abandon 协议。

机器帧与栈分配的展开描述遵守 [x64 展开码](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。PE32 携带对应 AMD64 桩及展开信息，随既有函数表登记。

x86 自定义封装以 `F = 原 ESP - 8` 为返回桩入口，封装入口为 `ESP = F - 12`：

| 位置 | 内容 |
|---|---|
| F-12 | 门返回桩地址，真实 x86 返回地址占 4 字节 |
| [F-8, F) | 参数视图的完整 64 位指针；x86 地址零扩展后填入 |
| F | 入口 flags，去掉 RF |
| F+4 | 续行 PC |

封装接收一个 64 位内部参数视图指针，以 x86 NTAPI `ret 8` 回到 F；handler 返回桩以 `popfd / ret` 恢复原 ESP 和续行 PC，EAX 保留 NTSTATUS。

x86 无自定义入口时不读取参数内容、不计算长度、不构造普通 NT 参数帧；syscall 持有的原生落点只固化本次参数地址、续行、原 ESP、EBP 和去 RF 的入口 flags。

```mermaid
flowchart TD
    ENTRY["GUEST 原生落点"] --> STACK["按真实门 ABI 设置 ESP = arguments-4<br/>原参数仍在原地址"]
    STACK --> CALL["原 EAX 服务号<br/>直接 call FS:[0xC0]"]
    CALL --> DOOR["门入口 ESP = arguments-8<br/>使用 ESP+8 的原参数区"]
    DOOR --> SYSTEM["Windows/Wine<br/>WoW64 转换、原生工作栈、APC、异常处理"]
    SYSTEM -->|正常返回| RESTORE["恢复控制字、原 EBP、ESP、flags<br/>经易失 ECX 跳向 guest 续行"]
```

恢复常量不放在临时改写 ESP 后的栈顶下方：系统 APC 和 callback 会在那里建立真实分派帧。EBP 的跨门保存由系统 ABI 承担，代码落点保留至所属唯一 Uc 关闭或线程回收，因此实际 APC 暂停与继续不依赖已经退出的 HOST C 帧。图中的系统原生工作栈属于 Windows/Wine 在 GUEST 内的 WoW64 服务流程，不表示 HOST/GUEST 换栈，也不作为我方本端 ABI 转移入口的参数。
此布局依据 Windows 11 23H2 实际模块观察：x86 ntdll 10.0.22621.5624 的 `NtClose` RVA 0x76f10 调用共享门 0x9a9e0，再经 `Wow64Transition` 到 wow64cpu 10.0.22621.2506 的转换入口 0x1779；该入口从门栈取得返回 PC、返回 ESP 与 `ESP+8` 参数区。固定 Wine 12.0-rc2 的 [syscall_32to64](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/wow64cpu/cpu.c) 使用同一布局，转换门由系统安装在 TEB32.WOW32Reserved（`FS:[0xC0]`）。这些观察不作为固定 RVA 或服务编号写入实现。

Windows x86 沿 `FS:[0]` 的实际异常链处理；改变现场而不返回的服务继续走系统流程，当前控制帧随 Windows 真实转移或展开而放弃，不建立独立收尾协议。

handler 返回桩位于后端映像中，guest 栈只保存本次控制数据，不合成桩代码；无 handler 的系统门落点由 syscall 的本线程链持有。正常返回后，这些数据失效；异常越过门帧时随真实栈展开而放弃。门帧不持有待释放的参数堆块，也不保留跨调用状态。callback 的分析暂停与继续仍沿本次真实 Windows 调用帧执行，遵循 runtime 契约。

### 系统门的返回入口声明

返回桩由真实门帧按当前 ABI 进入，恢复原参数栈与续行，不作为普通 C 函数调用；不持项目锁，不取得长期状态。PE32 的原生版本只作为 AMD64 代码地址交给门准备逻辑，参数和返回布局沿本章门帧契约。

### 门准备和服务表构造的内部声明

初始化构造的服务表只借用稳定 binding；门准备只改写本次 CPU/原参数视图，syscall 通过 HOST 后端 TLS 持有本线程生成代码链。各函数的临时输入和缓冲借用至返回，真实资源失败沿 common，普通系统服务结果交 Windows 决定。

服务表构造直接以完整 64 位指针和 memcpy 读取进程期 ntdll 的映像内容。真实门帧仍按本次外部 ABI 构造；内存读取与 ABI 调用分工独立，不经通用复制故障结构、过滤器或复制失败终止协议。实际访存异常沿 Windows 原调用帧处理。

```c
/* runtime/api/syscall.c 的文件私有声明。 */
/* 初始化线程以 code64 选择实际 ntdll；构造并发布对应进程期表，分配失败沿 common，原读取异常交 Windows。 */
static void syscall_table_init(bool code64);
/* 任意当前调用的只读查询；number/code64 来自实际门输入，返回表内借用或 NULL；无锁、无分配、不阻塞。 */
static const syscall_entry_t * __ptr64 syscall_find(uint32_t number, bool code64);
/* 本线程在 HOST 中调用，调用方不持项目锁，也不能位于 VEH 中。
 * 将 bytes 的 size 字节复制到本线程持有的可执行代码节点，输入只借用到返回。
 * entry_offset 指定节点内的实际执行落点；系统资源失败沿本模块边界处理，
 * 取得的代码由 syscall_close 在使用期限结束后回收。 */
static gaddr_t syscall_code_install(const BYTE * __ptr64 bytes, uint64_t size, uint64_t entry_offset);
/* 借用本次 CPU 与原参数地址，只生成门续行；返回本线程代码链内落点，不执行系统服务。 */
static gaddr_t syscall_direct_code(const runtime_cpu_state_t * __ptr64 context,
    gaddr_t continuation, gaddr_t arguments);

```

## 服务号表

**类型定义位置：** [src/backend/runtime/api/syscall.c](../../../../src/backend/runtime/api/syscall.c)（`struct syscall_entry`、`struct syscall_table`）。

```c
/* syscall.c 私有。syscall_init 构造一次，随后进程期只读，不使用运行期锁。 */
typedef struct syscall_entry {
    uint32_t number; /* 初始化从真实 ntdll 存根提取并排序；syscall_find 按 EAX 查询，发布后只读。 */
    const api_binding_t * __ptr64 binding; /* 借用 api 唯一持有的目标、名称、签名及两种入口。 */
} syscall_entry_t;
typedef struct syscall_table {
    const syscall_entry_t * __ptr64 entries; /* 初始化分配并发布的排序表；查询只读，进程期由 syscall 持有。 */
    uint64_t count; /* 初始化写入的有效项数；二分查询使用，与 entries 同寿命。 */
} syscall_table_t;
static syscall_table_t syscall_tables[2];
```

建表时，后端只读取当前进程已映射的对应架构 ntdll，遍历名称以 `Nt` 开头、但不以 `Ntdll` 开头的直接导出。服务号取自入口中的完整 imm32，表项按服务号值排序，并通过二分查找访问，不依赖服务号连续或 Windows 固定编号。当前实现识别下列存根形态：

| 位数 | 入口形态 | 提取 |
|---|---|---|
| x64 | `4C 8B D1 B8 imm32` | 服务号，后续门代码不参与建表 |
| x86 | `B8 imm32` | 服务号，后续门与返回代码不参与建表 |

Windows 与 Wine 均从当前映像按上述服务号前缀提取，不使用固定 RVA 或预置服务号。服务号表只关联 handler 与日志，不承担系统服务白名单或参数布局描述。

win32u / win32k 服务不收录，不关联 handler 或日志签名；两种 ABI 均将未收录服务交真实系统门决定结果。导出目录的普通读取异常沿 Windows 原调用帧处理，不转换为通用复制致命失败。

本模块只认上述实际系统调用指令，不把普通间接 CALL 认作 SYSCALL 门；进入 Wine 系统分派器的普通原生 API 调用仍沿其真实调用帧执行。
