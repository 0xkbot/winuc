# WoW64 跨模式执行：结构与接口审计草案

本文汇总本次讨论的目标与拟议接口，供人工审计；尚未成为已实施契约。本轮修订将 Windows 切换代码分析所得的保存范围、寄存器使用及环境边界纳入草案。审计确认后，先将通过的设计纳入架构、context、execute、thread、exception、memory、API、handler、Python 和构建文档，再实施代码迁移。

现有文档用于定位已有功能、调用链、资源所有者和失败边界。其中“PE32 只执行 x86”“同一 Uc 模式固定”等旧范围由本次设计替换，不作为拒绝本任务的依据。当前源码已将普通调用与 syscall 合并到 `api/call.c` 和同一 call 日志栈；本文沿用这一主线。

## 1. 本次目标与讨论结论

1. PE32 后端和 Python 仍执行 x86 HOST；同一 Uc 的 GUEST 从 x86 创建，允许随实际 CS 描述符在 x86 与 AMD64 之间切换。
2. HOST/GUEST 仍是同一真实线程上的两套独立线程上下文。HOST 执行 Unicorn、Python 和后端；GUEST 持有样本的 CPU、独立栈和续行所需环境。临时进入 AMD64 执行后端辅助代码，不改变其 HOST/GUEST 归属。
3. WoW64 使用独立的系统现场存储和 CPU 传输结构，不扩大或强转普通 `runtime_cpu_state_t`，不另建逻辑 CPU。
4. PE32 TLS 只预留固定、对齐的 AMD64 系统现场空间。PE32 不声明 `context_chunk`、扩展现场描述或 AMD64 `CONTEXT` 字段镜像；独立编译的 x64 OBJ 直接使用 Windows SDK 类型。
5. TLS 的 GUEST 临时现场与 context 所有者的唯一 HOST 槽分开。普通 HOST 捕获和 Suspend 仍共用原 HOST 槽，解除配对时由原所有者释放。
6. 普通函数按当前模式和真实目标地址定位；syscall 在发生时读取当前 GUEST CS 状态，再以完整 EAX 查询该 ABI 的服务号索引，进入相应 handler 和签名。
7. 最新讨论将原任务“AMD64 API/syscall 只执行”改为“AMD64 也进入对应 handler 和签名”。PE32 的 x86 监控与原生 x64 后端的完整监控继续保留。
8. 地址或服务号未命中、handler 为空、签名为空，都不阻止实际执行；签名只决定观察和格式化。
9. 保留唯一上下文切换、真实 Windows 调用帧、callback、异常搜索与展开。普通调用与 syscall 共用日志栈；日志记录不选择执行续行。
10. 不建立通用调用包、目标函数调用服务、备用栈、自动回切协议、固定 syscall 门、专用执行返回队列或“AMD64 已初始化”字段。前序讨论提到的固定门及返回匹配建议不纳入本草案。
11. 固定汇编入口只承担来源续行保存、模式与实际 ABI 衔接；目标现场最终由共用 x64 `NtContinue` 路径安装。Windows 的普通远跳转、reset 后 `iretq` 和私有 CPU 保存区用于说明责任，不直接移植为另一套现场恢复机制。

## 2. 位数、布局与执行归属

| 对象或动作 | 本次定义 |
|---|---|
| PE32 Python、Unicorn、普通后端 C 对象 | x86 ABI、4 字节普通指针 |
| WoW64 的 GUEST 逻辑 CPU | 同一 Uc，完整保存 x86/AMD64 所需寄存器；当前模式由 CS 描述符和架构状态确定 |
| 原生 x64 OBJ | AMD64 指令与 ABI；在 PE32 映像中承载，不能由 x86 C 直接调用 |
| AMD64 系统现场、系统异常记录与原生系统 API | 在 x64 实现中使用 SDK 原生类型 |
| PE32 TLS、线程记录、Uc、region 根及表项 | 保持实际 PE32 承载布局；x64 消费者按字段真实宽度读取，不按自身 C 布局重解释 |
| GUEST PC、SP、内存地址和原生目标地址 | 足够宽的整数；进入 AMD64 的实际访问点后才能无损寻址高地址 |
| Windows 的 WoW64 转换帧、工作栈、系统 TLS 和异常分派 | 继续由 Windows/Wine 维护 |

CPU 模式与现场格式分别确定：CS 描述符决定继续执行的模式，生产接口决定 `CONTEXT32` 或 AMD64 `CONTEXT` 的解释方式。不根据地址是否超过 4 GB、PE 头、初始 `uc->mode`、编译条件 `_WIN64` 或服务号数值反推当前 GUEST 模式。

## 3. WoW64 独立数据类型

以下类型拟放在 `src/backend/runtime/wow64/wow64.h`。它们是本次新增或调整的完整声明；SDK 的系统类型继续直接引用 SDK，不在本文重定义。

### 3.1 固定系统现场存储

```c
/* Windows AMD64 CONTEXT、扩展描述和现有 AVX 现场的固定存储。
 * 内容由共用 x64 实现读写，PE32 调用方只持有和传递地址。
 * 有效内容限于生产端本次填写的组；空白字节不能直接提交 NtContinue。 */
typedef struct DECLSPEC_ALIGN(64) wow64_context {
    BYTE storage[0x640];
} wow64_context_t;
```

固定输出排列如下。偏移属于 x64 实现的系统存储契约，不转写为 PE32 字段结构。

| 相对 storage 起点的区间 | 内容 |
|---|---|
| `[0x000, 0x4D0)` | SDK AMD64 `CONTEXT` |
| `[0x4D0, 0x4F0)` | 系统扩展描述空间 |
| `[0x4F0, 0x500)` | 对齐空间 |
| `[0x500, 0x540)` | XSAVE header |
| `[0x540, 0x640)` | YMM0–YMM15 上半部 |

`storage` 起点就是交给 x64 实现的 AMD64 `CONTEXT` 起点。输出端填写实际系统扩展描述、有效组、XSTATE mask 及所选排列需要的 header；不能把整块系统输入原样复制后继续使用原相对描述。输入端按原系统描述定位 XSTATE，输出端按上述固定排列归一化。此容量仅承诺现有 legacy/AVX 范围，不据此声明支持 AVX-512、AMX 或所有系统扩展组件。

### 3.2 独立 CPU 传输结构

```c
/* 仅保存数值；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 为描述符架构属性，base 为完整线性基址，不保存描述符指针。 */
typedef struct wow64_cpu_segment {
    uint64_t base;
    uint32_t limit;
    uint32_t flags;
    uint16_t selector;
} wow64_cpu_segment_t;

/* Uc 导出、系统输入转换和安装转换使用的本次传输值。
 * 普通调用帧持有；不作为第二份长期 CPU，不跨停止持续镜像 Uc。
 * gpr 顺序为 RAX、RCX、RDX、RBX、RSP、RBP、RSI、RDI、R8–R15。
 * dr 顺序为 DR0、DR1、DR2、DR3、DR6、DR7，仅线程调试组任务消费。 */
typedef struct wow64_cpu_state {
    uint64_t gpr[16];
    uint64_t pc;
    uint32_t eflags;
    uint8_t fx[512];
    uint8_t ymmh[256];
    wow64_cpu_segment_t segment[6];
    uint64_t dr[6];
} wow64_cpu_state_t;
```

`fx` 是本次转换使用的 FXSAVE 数据，`ymmh` 保存 AVX 上半部。浮点指令地址格式按当前 GUEST 模式解释，不按 HOST 位数或 Uc 创建模式解释。SDK 系统布局仍只由实际系统转换点解释。

R12–R15 与其余 GPR 一样属于 GUEST，不能长期保留为后端 TEB、CPU 槽、栈或分发表指针。固定 helper 可以按其实际 ABI 临时使用这些寄存器，但在安装 GUEST 前结束借用；原生交回后从权威 TLS 重新取得后端定位，不假定样本保留 helper 的物理寄存器值。

原文“唯一新增的存储类型”在此限定为“唯一新增的系统现场存储类型”；用户随后明确要求 CPU 传输值也采用独立结构，因此增加 `wow64_cpu_state_t` 与其段值类型。

### 3.3 环境字段按实际续行确定

TEB32 与 TEB64 是同一真实线程的系统架构视图，不能分别对应 HOST 与 GUEST。仅有两个 TEB、目标 CS 改变或系统现场使用 AMD64 格式，都不能证明要新增两端各一份完整 TEB64 环境。

已分析的 Windows 普通服务往返通过交换 SP 衔接系统已经建立的 x86 栈和原生工作栈；该路径没有逐项复制本草案此前列出的 TEB64 环境字段。这说明模式转换不自动要求一整套环境保存，也不能据此断言 WinUc 的独立 GUEST 栈无需环境安装。

| 实际消费者 | 本草案保留的边界 |
|---|---|
| 当前 x86 HOST 和 x86 GUEST | 继续由 context 的既有字段维护 TEB32 栈边界、错误值和 x86 SEH 链 |
| AMD64 GUEST 的栈查询、异常分派或实际栈增长 | 沿具体调用链确定哪些 TEB64 字段需要描述 GUEST 当前栈，哪些仍由系统的原生工作栈流程承担 |
| HOST 临时进入 x64 的固定 helper | 仍属于 HOST，沿原 HOST 实际帧使用必要的 ABI 栈空间；不因执行过 AMD64 就建立另一套 HOST 上下文 |
| LastError / LastStatus 等非 CPU 状态 | 确认所属端的真实写者、后续读取者和系统已有传递行为后，再决定是否需要新增独立保存值 |
| 静态 TLS、动态 TLS/FLS 和 WoW64 私有转换状态 | 保留系统根、系统 CPU area、工作帧和原生命周期，不由切换代码复制或替换 |

因此删除前稿预先声明的 `wow64_thread_env_t` 及 TLS 中的 `wow64_env`，不把尚未逐字段确认的环境副本作为接口前提。需要新增的 TEB64 保存值必须先沿上述真实场景确定来源、读写者、安装时点及系统未承担的动作，再交付完整结构和访问接口。第 4 节展示已确定的现场存储组合，不宣称 TEB64 环境扩展已经设计完成，也不以删除候选结构削减独立栈、错误值或异常环境的既定续行要求。

目标实际需要的环境仍由唯一 `context_transfer` 安装；不会因本节尚需补齐具体字段而交由 `NtContinue` 自动处理。高地址字段按其真实系统宽度访问，不写入 TEB32 的 4 字节地址字段。

### 3.4 原子访问传输值

```c
/* 固定原子访问接口的 compare/value/observed；不拥有目标地址。
 * 16 字节按 lo/hi 消费，小宽度只消费相应低位。 */
typedef struct wow64_atomic_value {
    uint64_t lo;
    uint64_t hi;
} wow64_atomic_value_t;
```

## 4. TLS、HOST 槽与所有权

`runtime/thread.c` 仍唯一定义 PE32 的 `runtime_host_tls_block`。新增 GUEST 存储内嵌其中，不由 x64 OBJ 另定义 TLS 变量。

### 4.1 context 环境的调整后声明

```c
typedef struct context_thread_env {
    gaddr_t host_stack_base, guest_stack_base;
    gaddr_t host_stack_limit, guest_stack_limit;
    gaddr_t host_deallocation_stack, guest_deallocation_stack;
    uint32_t host_guaranteed_stack, guest_guaranteed_stack;
    uint32_t host_last_error, guest_last_error;
    uint32_t host_last_status, guest_last_status;
#if !defined(_WIN64)
    gaddr_t host_exception_list, guest_exception_list;
#endif
    /* context 配对取得原始 allocation，解除配对释放同一 allocation。
     * PE32 的 host_context 定位其中 64 字节对齐的固定系统现场。
     * 普通捕获与 Suspend 共用此槽；不另增 wow64_host 槽。 */
    void *host_allocation;
#if defined(_WIN64)
    CONTEXT *host_context;
#else
    wow64_context_t *host_context;
#endif
    /* 原 x86 NX 输入与原生 x64 后端的既有输入存储。
     * WoW64 AMD64 NX 使用 TLS.wow64_guest，不重复写一份 CPU 输入。
     * flags 同时保留生产接口的架构位，供 HOST 选择实际输入转换路径。 */
    runtime_cpu_state_t context_nx_cpu;
    DWORD context_nx_flags;
    uint64_t context_nx_xstate;
} context_thread_env_t;
```

普通 `runtime_cpu_state_t` 仍使用原有本构建范围。WoW64 的 x86 NX 恢复 HOST 后，把其实际有效字段合入已由 Uc 填写的 `wow64_cpu_state_t`；不把该 8 寄存器输入强转成独立结构。

### 4.2 已确定的后端 TLS 组合声明

以下完整声明只纳入已确定的 CPU 现场存储；第 3.3 节尚未确定的 TEB64 环境扩展不预留字段。

```c
typedef struct runtime_host_tls {
    uint64_t thread_log_file;
    runtime_thread_record_t *record;
    runtime_tls_view_t runtime_tls_view;
    gaddr_t runtime_thread_host_stack_allocation;
    context_thread_env_t context;
#if !defined(_WIN64)
    /* 本次 GUEST 安装输入或 AMD64 原生交回输入，HOST 合入 Uc 后失效。
     * 两种用途沿同一线程顺序交替，不同时保存两份 GUEST 现场。 */
    wow64_context_t wow64_guest;
#endif
    /* 普通函数、syscall、x86 和 AMD64 观察共用，仍仅 HOST 修改。 */
    call_state_t call;
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

`runtime_thread_record_t`、`runtime_tls_view_t` 和 `call_state_t` 的既有完整定义分别归 [thread](modules/L2-runtime/thread.md) 与 [API](modules/L2-runtime/api.md)。其身份、固定样本表和已有字段不因本草案新增另一份。

| 存储 | 写者与消费者 | 有效期与回收 |
|---|---|---|
| 唯一 Uc | 原仿真执行、公开接口与接受的系统输入更新；执行和脚本消费 | Uc 期限；停止继续使用同一对象 |
| TLS.wow64_guest | HOST 的本次导出转换，或 AMD64 原生输入生产者；系统安装或 HOST 合并消费 | 本次交接；TLS 数组不单独分配释放 |
| context.host_context | 普通 HOST 捕获或成功 Suspend 后的系统采集；HOST 恢复消费 | 配对期限内复用；context 解除配对释放原 allocation |
| 调用帧中的 wow64_cpu_state_t | Uc 导出和实际输入合并；安装及日志取值消费 | 该真实调用帧，不跨原生执行逐指令同步 |

HOST 槽按固定容量及对齐取得存储，保留唯一原 allocation 地址供释放。不能只扩大声明而继续按旧 CONTEXT32 容量分配。消费后的有效组由 x64 固定接口清除；PE32 不读取 storage 内的 `ContextFlags`。

现场保存范围按真实恢复消费者区分：

| 来源与用途 | 保存及消费范围 |
|---|---|
| 普通 x86 HOST 函数续行 | 原调用者的 PC/SP、x86 ABI 非易失状态及浮点控制；AMD64 系统存储容量不扩大其保存义务 |
| Suspend 后恢复被中断的 HOST 指令 | 实际生产接口提供的易失与非易失寄存器、控制、段、浮点/XSTATE 及硬件调试组，保存到同一 HOST 槽 |
| AMD64 原生 GUEST 交回 | 原系统输入的实际有效组，供 HOST 合入同一 Uc；不能用普通服务返回的部分寄存器范围替代 |
| x86 系统输入 | 只合入 CONTEXT32 实际表达的字段，保留其未提供的高寄存器 |

Windows 普通服务边界的部分保存和异常 reset 路径说明这几类消费者不同，不要求 WinUc 再保存一份 reset 标志或增加快慢两套恢复协议。

## 5. 固定 PE32 ABI 接口

以下声明拟放在 `wow64.h`。它们是 x86 C 可调用的固定汇编入口，不是通用调用器。除明确标注外，调用点属于本线程 HOST 普通帧、非 VEH、无项目锁。指针均为本次借用，普通参数和返回遵循 PE32 ABI。

入口在改变原调用者的 PC/SP 或非易失状态之前取得其后续恢复所需内容。随后由固定汇编完成模式衔接，并为已声明的 x64 目标建立真实 AMD64 参数、对齐和 shadow space。helper 正常返回时恢复 PE32 调用方式；成功现场安装则从目标继续。临时 ABI 栈空间属于仍存活的原 HOST 帧，不另分配备用栈或使用系统私有工作栈。

### 5.1 Uc 与系统现场转换

```c
/* 读写同一 Uc 的完整逻辑 CPU；不运行 Uc 或调用 hook。
 * debug=false 时 state_set 不以传输值覆盖虚拟硬件调试寄存器。
 * 跨线程使用时，样本负责目标同步和寿命。 */
void uc_win_wow64_state_get(uc_engine *uc, wow64_cpu_state_t *cpu);
void uc_win_wow64_state_set(uc_engine *uc,
    const wow64_cpu_state_t *cpu, bool debug);

/* 读取当前 Uc 的实际架构状态；不保存第二个持久模式字段。
 * 同一接口也供 syscall 和普通调用选择 ABI。 */
bool uc_win_wow64_is_amd64(uc_engine *uc);

/* 保存原 x86 HOST 调用者的 PC/SP、非易失状态与浮点控制。
 * 包含安装该原续行所需的模式/ABI 衔接；不能捕获成桥接 helper 的续行。
 * 在占用来源非易失寄存器或调整原 SP 前保存必要值；
 * 原调用帧必须存活至恢复，调用方遵循 returns_twice 局部值规则。 */
void wow64_host_capture(wow64_context_t *target)
    __attribute__((returns_twice));

/* 从 Uc 导出的本次值构造固定 AMD64 系统表示，目标 CS 可为 x86 或 AMD64。
 * x64 实现建立描述、有效组和 mask；debug 仅在线程安装路径置 true。
 * 不从未初始化 target 读取有效组，不修改样本原参数区。 */
void wow64_cpu_write(wow64_context_t *target,
    const wow64_cpu_state_t *cpu, bool debug);

/* cpu 已由同一 Uc 填写，只合入 source_flags 指定且来源实际提供的组。
 * source_flags 由原生生产者填写既有 context_nx_flags 后传入；
 * XSTATE mask 从已归一化的 source 中读取，不由 PE32 解码系统描述。 */
void wow64_cpu_read(wow64_cpu_state_t *cpu,
    const wow64_context_t *source, DWORD source_flags);

/* CONTEXT32 系统输入的 PE32 转换；只合入有效字段。
 * 不用 ExtendedRegisters 的保留区覆盖 XMM8–15，不清零缺席的高寄存器。
 * 原始 CONTEXT 指针只在系统输入仍有效时借用。 */
void wow64_cpu_read_x86(wow64_cpu_state_t *cpu,
    const CONTEXT *source, DWORD flags, uint64_t xstate);

/* 将已保存的 x86 NX 输入合入完整 CPU；不重新借用原系统指针。 */
void wow64_cpu_merge_x86(wow64_cpu_state_t *cpu,
    const runtime_cpu_state_t *source, DWORD flags, uint64_t xstate);

/* 清除已消费的系统有效组，不表示挂起次数或执行阶段。 */
void wow64_context_clear(wow64_context_t *target);
```

相对最初接口，`wow64_cpu_write` 增加 `debug` 参数，原因是普通交接与 Suspend 安装实际消费不同组；独立 CPU 结构中的 `dr` 提供此前接口缺少的输入。普通 NX 合入 Uc 使用 `state_set(..., false)`，不把系统调试现场替换成样本虚拟调试寄存器。

x86 `ExtendedRegisters` 只导入实际有效的 x87、MXCSR 和 XMM0–7 数据；x86 AVX 只消费对应 128 字节上半部。x86 浮点单组更新继续保留不在该组中的 SSE/AVX；AMD64 `FLOATING_POINT` 按 SDK 组语义消费。XSTATE 某组件表示初始化态时按该组件语义写初值，来源未提供的组件保留 Uc 原值。

### 5.2 系统安装和暂停线程

```c
/* 模式和参数衔接后进入共用 x64 NtContinue 路径。
 * 成功安装目标后不返回；实际失败经原 PE32 调用帧返回原 NTSTATUS。
 * 此原语不负责选择 HOST/GUEST，环境交接仍归 context_transfer。 */
NTSTATUS wow64_continue(const wow64_context_t *target);

/* 原 Suspend 成功后使用；调用方维持目标暂停、同步和生命周期。
 * 采集/安装实际原生系统现场，含被中断指令和硬件调试组所需内容。
 * 不用 WoW64 的 CONTEXT32 接口代替 AMD64 系统采集。 */
NTSTATUS wow64_get_thread_context(HANDLE thread, wow64_context_t *target);
NTSTATUS wow64_set_thread_context(HANDLE thread,
    const wow64_context_t *source);
```

句柄在固定入口按真实 Windows 句柄约定扩展，保留伪句柄语义；不新增权限或身份预查。成功 Suspend 后的自定义动作、Get/Set 原调用失败直接返回原错误，以及 Resume 不覆盖 Uc 修改的规则全部保留。

### 5.3 唯一环境切换

`context_transfer` 保留所属模块与唯一跨端职责，PE32 构建的系统输入改为固定 WoW64 存储：

```c
#if defined(_WIN64)
void context_transfer(runtime_thread_record_t *thread,
    bool to_guest, const CONTEXT *next);
#else
void context_transfer(runtime_thread_record_t *thread,
    bool to_guest, const wow64_context_t *next);
#endif

/* 原 Suspend 成功后采集唯一 HOST 槽并安装 Uc GUEST；
 * 原 Resume 前恢复同一 HOST 槽和既有环境，不反向合入暂停安装值。 */
void context_thread_suspend(runtime_thread_record_t *record);
void context_thread_resume(runtime_thread_record_t *record);
```

当前线程切换保存来源端环境，安装已由实际消费者确定的目标环境字段，再安装系统现场。TEB64 的字段选择按第 3.3 节补齐，不以“切入 AMD64”为条件批量复制一组环境。目标环境安装后到系统恢复之间只执行必要现场、模式和 ABI 指令，不运行日志、资源分配或普通业务。`NtContinue` 负责提交的 CPU 现场，不替后端恢复任意被改动的 TEB 元数据。

已暂停目标由同一 context 所有者定位并读写目标环境，使用原生线程现场接口安装，成功返回后保持系统挂起。TEB64 地址和字段由原生查询消费，不用调用者的 TEB64 代替目标线程。此处的环境保存/安装是 context 的内部实现，不新增可选来源、目标端点或公共环境包。

当前线程实际恢复失败时，固定入口先恢复 PE32 调用方式，`context_transfer` 恢复来源环境，再在已有失败边界记录原状态并终止。已暂停目标的实际采集或安装失败同样在发现处进入原内部失败边界，不增加额外重试、阶段字段或默认成功。

## 6. 共用 x64 实现及代码符号

### 6.1 AMD64 ABI 下的真实原型

以下原型只交付给 x64 编译单元，拟归 `context` 的共用原生实现及 `wow64_int.h` 的实际内部协作。原生 x64 后端与 PE32 内的 x64 OBJ 复用这些系统转换和恢复算法，不强转两种 CPU 结构来达成源码复用。

```c
/* AMD64 ABI；source 只在系统原始现场有效期间借用。
 * target 不借用来源扩展区；复制后按固定输出排列重建描述和有效 mask。 */
void context_native_copy(wow64_context_t *target,
    const CONTEXT *source, uint64_t xstate);

/* AMD64 ABI；存储内容是实际 SDK AMD64 CONTEXT。
 * 成功恢复不返回，实际失败返回原系统状态。 */
NTSTATUS context_native_continue(const CONTEXT *target, BOOLEAN alert);

/* 原生 64 位异常分派调用；只认领既定我方 NX。
 * 不分配、不持项目锁、不运行 Unicorn，不跨 landing 借用原记录。 */
LONG CALLBACK context_native_veh(EXCEPTION_POINTERS *info);

/* 本次 CPU 值与系统存储之间转换；无 Uc、分配或锁。
 * debug 只决定是否为本次安装提供硬件调试组。 */
void context_native_cpu_write(wow64_context_t *target,
    const wow64_cpu_state_t *cpu, BOOLEAN debug);
void context_native_cpu_read(wow64_cpu_state_t *cpu,
    const wow64_context_t *source, DWORD source_flags);

/* 原生安装接口，供固定 PE32 入口及原生实现内部调用。 */
NTSTATUS context_native_get_thread_context(HANDLE thread,
    wow64_context_t *target);
NTSTATUS context_native_set_thread_context(HANDLE thread,
    const wow64_context_t *source);

/* VEH 外落点；保存的 GUEST 输入已独立于系统分派帧。
 * 经 context 的同一环境切换恢复 HOST；首次接入沿既有线程取得流程。 */
__declspec(noreturn) void context_native_landing(void);

/* GUEST 的 AMD64 实际投递帧使用 SDK 记录；实际返回即进入原失败边界。
 * record/context 在本次系统消费期间借用，不作为额外长期异常上下文。 */
__declspec(noreturn) void context_native_exception_raise(
    EXCEPTION_RECORD *record, CONTEXT *context, BOOLEAN first);
```

普通 HOST 捕获的汇编必须在修改原调用者非易失状态、PC/SP 之前取得续行。不能先切入 x64 调用一个普通捕获函数，再把 helper 内的 PC/SP 当作 x86 HOST 返回位置。恢复中的模式、寄存器和返回关系由固定汇编与系统安装共同衔接。

### 6.2 PE32 只声明代码地址

```c
/* 以下仅为 AMD64 代码标号；由固定汇编入口消费，不是 x86 可调用函数。 */
extern const BYTE context_native_continue[];
extern const BYTE context_native_copy[];
extern const BYTE context_native_cpu_write[];
extern const BYTE context_native_cpu_read[];
extern const BYTE context_native_get_thread_context[];
extern const BYTE context_native_set_thread_context[];
extern const BYTE context_native_veh[];
extern const BYTE context_native_landing[];
extern const BYTE context_native_exception_raise[];
```

这些声明与上一节真实原型分属不同编译单元，不在同一翻译单元混用。代码地址链接不表示可以绕过实际 ABI。

### 6.3 PE32 对象的原生定位

x64 OBJ 优先接收固定入口交付的明确存储地址。原生 VEH、landing 和 handler 需要自行定位时，从 PE32 后端 TLS 的模块索引及实际表项取得同一块，再读取所需字段。

TLS 与共享对象的偏移由 PE32 声明生成，按实际字段访问链使用。模块索引、TLS 表项、`record`、Uc 指针、HOST 槽指针等仍为 PE32 宽度；标量地址和计数按其真实声明宽度读取。不能在 x64 OBJ 中重编译整个 `runtime_host_tls_t` 后直接解引用，也不复制其镜像类型。

不能依赖 R12–R15 穿过 GUEST 原生执行仍保存定位值。普通 helper 按实际 ABI 保存恢复自身借用的寄存器，VEH 则先消费系统交付的原始现场，再取得后端定位。两者都不使用 GUEST 的高寄存器作为后端权威状态。

### 6.4 Windows 切换代码的借鉴范围

本节依据本地 Microsoft `wow64cpu.dll` 文件版本 `10.0.22621.2506` 的机器码；异常链对照同版本 `wow64.dll` 和 `ntdll.dll 10.0.22621.6060`。模块标识见 [Windows 平台与版本依据](windows.md#平台与版本依据)。下列 RVA 仅用于定位这些版本，指令行为与 Windows 私有接口的调用契约分别解释。

| 系统代码位置 | 实际动作 | 本设计采用的结论 |
|---|---|---|
| `wow64cpu +0x7000 → +0x7009` | x86 远跳转切入 AMD64，之后执行普通间接跳转 | 固定模式入口可以很短；该动作不建立函数参数、目标栈或调用完成关系 |
| `+0x1650` 起的原生执行帧 | 保存非易失状态，取得 TEB、CPU 保存区和分发表 | 来源实际帧先保留必要续行，再允许后续代码占用寄存器和栈 |
| `+0x1779` 起的服务交回准备 | 交换栈，保存 x86 EIP、ESP、非易失状态和标志 | 栈交换、保存现场和模式转移各有具体指令承担，不能只恢复 CS 就认为切换完成 |
| `+0x1687–+0x16BB` | 普通服务返回恢复部分状态后远跳转至 x86 | 这是已知服务调用边界，不能缩减 GUEST 任意现场或 Suspend 的保存范围 |
| `+0x16BE–+0x1777` | reset 分支恢复更多状态，构造机器帧并执行 `iretq` | 说明该路径需要更完整的安装；本设计继续提交系统 CONTEXT，不复制 reset 标志及自建 `iretq` 恢复器 |
| `BTCpuResetToConsistentState +0x1D90` | 检查原异常 CS；x86 来源先保存转换输入，再改写原生恢复位置 | 系统现场的来源必须先确定并保存，改写后的交接现场不能反过来当作样本原场 |

Windows 在上述原生执行帧中把 R12 用于 TEB、R13 用于 CPU 保存区、R14 用于原生栈位置、R15 用于分发表。其普通 x86 执行路径具备相应系统约定；WinUc 的 AMD64 GUEST 能使用这些寄存器，因此只借鉴局部保存责任，不沿用长期占用方式。后端仍从唯一 PE32 TLS 定位现场与元数据。

模式切入只作为固定 helper 到达共用 x64 实现的内部动作。GUEST 的最终 PC/SP、寄存器、有效组及模式继续由原生 `NtContinue` 安装，实际失败回到原失败边界；不额外实现 Windows 的普通远跳转快路径或 reset 慢路径。原生 x64 后端与 WoW64 因而复用同一系统恢复边界。

`BTCpuSimulate`、`Wow64Transition` 和 CPU reset 代码还依赖系统 CPU area、预先约定的寄存器、系统原生栈及真实异常展开帧。本文不把这些私有入口声明为可直接调用的通用切换服务，不改写其 TLS 槽、返回帧或运行循环。相应调用、异常搜索和展开继续由 Windows/Wine 原流程承担。

固定修补 Wine 的 `wow64cpu/cpu.c` 可读源码作为对照：其普通服务路径同样区分栈交换、x86 现场保存及恢复，`BTCpuResetToConsistentState` 对原生 AMD64 来源直接返回。Windows 的上述 RVA 和 Wine 的内部偏移都不变成后端硬编码的接口参数。

## 7. 执行、异常和线程控制时序

### 7.1 HOST 进入原生 GUEST

```mermaid
sequenceDiagram
    participant H as x86 HOST 实际帧
    participant U as 唯一 Uc
    participant C as context / 固定汇编
    participant N as 共用 x64 系统实现
    participant G as 实际 GUEST 续行
    H->>U: 导出独立 wow64_cpu_state_t
    H->>H: 按当前 CS 选择目标 ABI、handler 与签名
    H->>N: wow64_cpu_write 填写 TLS.wow64_guest
    H->>C: wow64_host_capture 保存独立 HOST 槽
    H->>C: context_transfer(to_guest=true)
    C->>C: 保存 HOST 环境，安装目标 GUEST 环境
    C->>N: 固定模式/ABI 衔接，进入原生 NtContinue
    N->>G: 按目标 CS 描述符恢复目标 PC/SP 与现场
```

目标是普通 Windows 函数时，沿样本原 ABI 帧进入原目标或同原型 handler。目标是 syscall handler 时，沿其具体指令 ABI 入口进入同一业务主体。上下文切换不读取函数参数包，不另建公共函数返回协议。

### 7.2 AMD64 NX 交回

```mermaid
sequenceDiagram
    participant W as Windows 原生 64 位异常分派
    participant V as context_native_veh
    participant T as 唯一 PE32 TLS
    participant L as VEH 外原生 landing / context
    participant H as 原 x86 HOST 续行
    participant U as 唯一 Uc
    W->>V: SDK EXCEPTION_POINTERS 与有效 AMD64 CONTEXT
    V->>V: 沿既定 NX 归属判定，借用同一 region 表
    V->>T: 保存有效 GUEST 系统现场及原 flags / mask
    V-->>W: 改写本次系统恢复 PC 至原生 landing
    W->>L: 系统恢复到 VEH 外落点
    L->>H: 同一环境切换恢复独立 HOST 槽
    H->>U: 先导出当前 CPU，再按来源有效组合入并写回
```

NX 处理先保存样本原 TF 等现场，再清除改写安装记录的 TF；不把 landing 的物理寄存器作为样本原现场。x86 异常保留 CONTEXT32 原路径，只合入其实际有效字段。

输入解释分两步完成：先按系统生产接口确定结构格式，再按有效控制组中的 CS 判断来源执行模式。AMD64 原生 GUEST 故障保留其原生分派与完整有效输入，不先交 x86 CPU 转换函数补造高位；x86 来源由系统的原路径处理。landing 及固定恢复 helper 不把系统内部的 reset 工作现场合入 Uc。

真实 callback、异常处理器、finally 和系统恢复到受管代码都沿本次 Windows 调用环境继续。首次线程接入仍只取得该线程唯一 Uc；已有 Uc 的 callback 不新建执行层。

### 7.3 仿真故障与通知

Unicorn 明确产生且未被原 UC hook 消费的故障，按当前 GUEST 模式准备相应系统投递。AMD64 故障使用原生 SDK 异常记录及 AMD64 现场，不先转成 CONTEXT32，也不把故障地址、PC 或参数经过 PE32 `uintptr_t` 截断。

原始 fault 现场与用于进入投递函数的安装现场分开，由本次真实调用帧持有；TLS.wow64_guest 不扩张成长期异常现场集合。真实原生辅助访问故障沿 Windows 原始记录分派，不按样本 PC 修补或重新投递。

未处理通知只在实际进入所属架构的系统登记回调、且满足已有通知消费者条件时发生。x86 未处理回调不能被假定能够消费 AMD64 记录；AMD64 通知入口的系统登记和实际可达性须单独落实。通知保留在途日志和调用帧，不宣称异常已修复、Windows 已展开或原调用已完成。

### 7.4 Suspend / Resume 与 Get / Set

1. Suspend handler 在 GUEST 沿原 Windows 入口暂停目标，失败直接返回原错误。
2. 成功后采集被暂停目标的真实 HOST 系统现场到原唯一 HOST 槽，包含易失寄存器、实际浮点/XSTATE 和硬件调试组。
3. 从目标唯一 Uc 导出独立 CPU，使用 `wow64_cpu_write(..., true)` 准备 GUEST，安装目标环境及现场，保持系统挂起。
4. Get/Set handler 在原调用成功后才读写目标 Uc；按调用者实际接口格式转换，保留未请求字段，不把调用者 TEB 基址写给目标。
5. Resume 从同一 HOST 槽恢复真实 HOST 现场与环境，再调用原 Windows Resume；不从暂停时安装的 GUEST 现场回写 Uc。

目标同步、调用时机和生命周期由样本负责。不增加目标是否正在原生 GUEST 中的识别、挂起次数、补救状态或额外等待。

## 8. AMD64 API、syscall、handler 与签名

### 8.1 分流与监控范围

| 后端与当前 GUEST | 地址/服务号查询 | 执行与观察 |
|---|---|---|
| PE32，x86 | 既有 x86 地址索引和完整 EAX 服务号索引 | 保留全部 x86 handler、签名、日志及干预 |
| PE32，AMD64 | 新增 AMD64 地址索引和完整 EAX 服务号索引 | 进入 AMD64 handler、签名、日志及干预 |
| 原生 x64，AMD64 | 既有原生 AMD64 索引 | 保留完整既有能力，复用原生实现 |

syscall 处读取的是 Uc 当前 CS 的描述符状态，HOST 硬件此时仍在执行 x86 Unicorn。恢复 GUEST 后，真实 CPU 才以 AMD64 继续。服务号本身没有可供后端统一区分两种 ABI 的模式标志；同值 EAX 不能跨索引解释。

普通 x86 NT API 的 WoW64 参数转换仍归系统。样本自行进入 AMD64 后直接 syscall，参数及所指对象必须具有原生 ABI 布局；后端不把 x86 服务号或结构参数自动转换成原生调用。

### 8.2 独立 AMD64 函数登记结构

本草案提出：WoW64 的监控索引和日志元数据由 PE32 HOST 唯一维护，AMD64 代码只消费实际需要的目标地址。为保留高地址目标，同时不扩大普通 C 指针，新增以下独立结构，而不将普通 `api_export_t` 强转或整体扩宽。

```c
/* PE32 承载的 AMD64 监控项；对象及元数据指针仍是 PE32。
 * target/hook 是实际代码地址数值，AMD64 安装/调用点消费。
 * 普通项与 syscall 项由不同登记和索引区分，不增加项内模式字段。 */
typedef struct wow64_api_export {
    const char *name;
    uint32_t ordinal;
    uint32_t rva;
    gaddr_t target;
    gaddr_t hook;
    const api_signature_t *signature;
} wow64_api_export_t;

/* 普通与 syscall 定义分别登记；function 引用所属索引项。
 * 原函数地址只能从普通定义取得，不能把 syscall 项 target 当作代码地址。 */
typedef struct wow64_api_export_define {
    const char *name;
    gaddr_t hook;
    const api_signature_t *signature;
    wow64_api_export_t *function;
} wow64_api_export_define_t;

typedef struct wow64_api_export_module {
    const wchar_t *name;
    wow64_api_export_define_t *exports;
    uint64_t count;
} wow64_api_export_module_t;
```

普通项 `target` 为真实函数地址，syscall 项 `target` 为完整 uint32_t 服务号的扩展数值，0 号有效。名称、别名、转发导出与“一个实际 API 一个业务 handler”沿现有规则。定义、函数项和签名的所有者不因代码由 x64 编译而转移给 GUEST。

### 8.3 目标 ABI 与签名图承载布局

签名描述的目标 ABI 与签名图自身 C 指针布局是两件事。本草案选择：分别按 x86、AMD64 的 SDK/Clang 目标采集函数、对象布局和参数位置；WoW64 两份签名图都作为 PE32 HOST 的只读元数据编译。AMD64 图中的指针参数大小、结构字段偏移和 ABI 位置仍取 AMD64 的结果，图内部节点链接则是实际 PE32 指针。

因此，现有 `api_signature_t` 及完整签名图类型保持其 PE32 承载布局，HOST 可以直接观察两种目标 ABI。不能把 x64 OBJ 内按 8 字节指针编译的签名图直接当作 PE32 图读取。原生 x64 后端继续按自身承载 ABI 编译同一目标的签名图。

这是本草案为共用 HOST 日志栈提出的具体实现选择，需人工审计；它修正了前序答复中“AMD64 签名必须作为 x64 C 对象编译”的过度绑定。AMD64 handler 本身仍必须编译成真正的 AMD64 代码。

### 8.4 HOST 监控接口

```c
/* HOST 初始化，非 VEH、无项目锁；建立实际原生模块的 AMD64 监控登记。
 * 静态元数据及签名归 PE32，原生模块发现和高地址读取由固定 x64 实现承担。
 * 已有 x86 api_init 不因本入口而重复取得线程或 Uc。 */
void wow64_api_init(void);

/* 系统装载通知/初始化帧交付实际模块；name 借用本次 PE32 字符串。
 * 锁外读取和构造、叶锁内发布；实际移除时撤销对应项和定义引用。 */
void wow64_api_register_module(gaddr_t base, uint64_t size,
    const wchar_t *name, uint32_t name_length);
void wow64_api_unregister_module(gaddr_t base);

/* 返回 PE32 元数据的借用，至实际所属模块移除；非 VEH。
 * 调用方负责模块使用与卸载的同步；未命中只表示未监控。 */
const wow64_api_export_t *wow64_api_match(gaddr_t target);
const wow64_api_export_t *wow64_api_match_syscall(uint32_t number);

/* 读取本进程实际 AMD64 服务入口的完整编号，非执行接口。
 * 已选入口实际读取/解析失败沿内部失败边界，不猜版本或相邻服务。 */
uint32_t wow64_syscall_number(gaddr_t target);

/* 接收 AMD64 查询结果，进入与 x86 相同的 call 记录过程。
 * signature 不控制执行；有 hook 时只改本次安装目标 PC。
 * 原寄存器和参数区不因日志改写，不执行样本或安装系统现场。 */
void wow64_call_prepare(call_state_t *state, wow64_cpu_state_t *cpu,
    const wow64_api_export_t *function, gaddr_t stack,
    bool syscall, gaddr_t return_pc);

/* 匹配同一 call 栈中的真实返回；从完整已有 CPU 读取返回值。
 * 普通函数与 syscall、两种模式均不另设队列。 */
void wow64_call_return(call_state_t *state,
    const wow64_cpu_state_t *returned);
```

`wow64_call_prepare` 与既有 `call_prepare` 只是两种实际输入类型的固定入口，内部共用记录、名称复制、实参保存与格式化算法；不复制一套独立 call 状态。`wow64_call_return` 能消费完整 CPU，WoW64 恢复 HOST 后统一用它观察同一栈中的两种目标 ABI 返回。

现有 `call_pending_t` 的完整布局为：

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

这些字段仍由 HOST call 唯一取得和回收。签名的 ABI 位置已表达如何读取实际值，不为了日志再保存完整 CPU 或持久执行模式。跨模式停止、callback、展开和未处理通知保留同一 pending 栈。

### 8.5 原生 handler 的原函数定位

```c
/* 仅 AMD64 编译单元声明；definition 是实际 PE32 普通定义地址。
 * 按 PE32 生成的字段偏移和宽度读取同一元数据，返回真实原函数地址。
 * 不查询另一份镜像表，不读取 syscall 定义，不执行目标或运行 Uc。
 * 调用方维护所属模块的使用期；无项目锁、非 VEH。 */
gaddr_t api_native_original_target(const BYTE *definition);
```

AMD64 handler 使用自己的真实原型调用该地址。不能直接用 x64 编译得到的 `wow64_api_export_define_t` 布局读取 PE32 对象；其静态元数据标号由构建连接为字节地址。该固定定位函数只解决真实存在的 PE32 定义到原生函数地址的访问，不是通用跨位数读取或调用服务。

原生 handler 的线程身份、唯一 Uc、region、缓存发布、日志句柄及策略状态同样必须沿实际声明访问唯一所有者，不能把所有 handler 加入 x64 构建表就视为完成接入。涉及原 C32 指针对象的具体共享访问须在各所属模块补齐真实接口；不能编译出第二套硬件画像、线程记录或 region 状态来绕开布局责任。

### 8.6 syscall 的实际执行与返回

AMD64 门处的服务号为完整 EAX；原生参数为 R10、RDX、R8、R9，以及从原 RSP+0x28 开始的后续参数。普通 AMD64 函数入口的第一参数则为 RCX，两种入口的日志取值和具体 handler ABI 分别处理。

有 handler 时，选择其已有具体指令 ABI 入口，该入口在 GUEST 的真实函数帧中进入同一业务主体，并保存自身返回实际需要的值。签名不参与构造执行参数。不另建通用参数转换层或按 SP 查找续行的执行队列。

没有 handler 时保留原服务号、寄存器、SP、参数区和实际调用位置，沿系统执行。原调用位置若处于我方 NX 覆盖中，如何沿当前原执行主线到达并完成该条指令，必须追踪到实际代码闭环；不能恢复后再次命中同一 NX，也不能在本次迁移中悄悄恢复历史固定门及公共返回出口。此项属于第 13 节待审计的真实执行接口边界。

## 9. 高地址取指、读写、原子与公开 UC 内存

### 9.1 固定原生内存原语

以下为 PE32 ABI 入口，地址和长度是完整数值，输出缓冲由调用方真实取得。它们分别转入 x64 SDK 系统入口或实际访问代码，不接收通用操作号或调用包。

```c
/* HOST 的实际系统查询，非 VEH、无项目锁。
 * 输出为 SDK 已定义的 MEMORY_BASIC_INFORMATION64，不自定义字段镜像。
 * 系统状态原样返回；调用者按既有页面/公开接口语义消费。 */
NTSTATUS wow64_query_memory(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 *information);

/* HOST 可直接访问的已确定页面内容；按实际地址在 AMD64 执行 memcpy。
 * 内部取址错误不变成默认值；公开 UC 的访问异常边界另由其实际实现维护。 */
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
void wow64_memory_write(gaddr_t address, const void *bytes, uint64_t size);

/* Windows VM 原语，base/size 为该次系统调用的实际输入输出。
 * 只返回原系统状态，不发布 region、取得 Uc 归属或补做备用地址申请。
 * 上层沿已有实际完成点维护归属、NX 和缓存。 */
NTSTATUS wow64_allocate_memory(gaddr_t *base, uint64_t *size,
    DWORD allocation_type, DWORD protection);
NTSTATUS wow64_protect_memory(gaddr_t *base, uint64_t *size,
    DWORD protection, DWORD *old_protection);
NTSTATUS wow64_free_memory(gaddr_t *base, uint64_t *size, DWORD free_type);
NTSTATUS wow64_flush_instruction_cache(gaddr_t base, uint64_t size);

/* 当前 Uc 的真实 GUEST 访问；本次 HOST 帧保存续行，经唯一切换执行一次。
 * 正常完成才返回结果，原生故障由 GUEST 的 Windows 分派处理。
 * 不将原生故障截获后改造成 UC 故障或重放同一次访问。 */
uint64_t wow64_access_read(uc_engine *uc, gaddr_t address, unsigned size);
void wow64_access_write(uc_engine *uc, gaddr_t address,
    unsigned size, uint64_t value);

/* 1/2/4/8/16 字节实际 CAS；compare/value/observed 仅在本次往返借用。
 * 处理器决定提交和 observed；不拆成多个低宽度非原子操作。 */
void wow64_atomic_cmpxchg(uc_engine *uc, gaddr_t address, unsigned size,
    const wow64_atomic_value_t *compare, const wow64_atomic_value_t *value,
    wow64_atomic_value_t *observed);
```

### 9.2 实际消费者与边界

| 访问链 | 需要落实的行为 |
|---|---|
| 高地址取指 | 页查询、代码字节读取和译码均无截断；HOST32 不能把高地址直接放入 JIT 直接访存指针 |
| 软件 TLB 与普通读写 | 低地址可沿原直接路径；不能由 HOST 指针表达的地址进入固定原生访问路径，不产生截断后的 addend |
| 原子操作 | 高地址和 16 字节沿实际原生原子指令，保留内存 hook、缓存失效及原故障边界 |
| TEB32/TEB64 | 仿真地址按实际 TEB 和字段宽度改道；不把两个 TEB 的同名字段混为一份 |
| `uc_mem_*` / `uc_vmem_*` | 保留原权限、实际复制、失败结果和已完成前缀语义，含实际保护恢复与写入后的缓存失效 |
| 映射、改权、解除映射与关闭释放 | 实际 Windows 完成后由原 owner 发布 region/缓存；地址和大小直到系统入口保持完整宽度 |
| 参数日志与返回格式化 | AMD64 指针和对象按签名目标布局读取；HOST32 遇到高地址使用固定原生读取，不先转成 uintptr_t |

UC 自身判定的指令访存错误仍先交原 hook；实际 GUEST 访问的 guard、NOACCESS、栈增长和系统异常沿原生流程处理。公开 UC 内存访问的异常边界与样本指令访问分开，不能因为都使用 x64 代码就统一成一个故障协议。

静态 TLS 样本寻址表继续按样本 PE32 的实际索引及 4 字节表项维护，只用于相应仿真 TEB 字段；切入 AMD64 不创建另一套样本表，不安装到真实 TEB64，也不复制系统 TLS 根。

## 10. region 的原生读侧

AMD64 VEH 复用现有不可变表和原子读者计数。原对象仍由 PE32 `region.c` 定义和发布，其完整逻辑布局保持：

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

/* 唯一实例仍由 region.c 定义；跨 OBJ 只放开必要定位符号。
 * 不在 x64 OBJ 中另定义对象，不按 x64 指针宽度加载根。 */
extern _Atomic(region_table_t *) region_current_table;
extern _Atomic(uint64_t) region_readers;
```

上面声明仅用于 PE32 所有者；x64 对象连接的是同名字节定位标号，按 PE32 生成的字段偏移读取根和块。读侧顺序仍是原子登记读者、加载当前根、读取不可变块、原子结束借用；其原子宽度与顺序必须与 PE32 写者一致。VEH 不等待写者、不取得 region 叶锁，不复制表，也不把共享根指针类型改成 x64 来方便访问。

PE32 写者在读者归零后回收旧表的责任继续保留。新增原生读者不新增第二套引用计数、快照缓存或 ready 状态。

## 11. 动态 CPU、公开接口和 context 保存恢复

Unicorn 集成需沿以下真实消费者修改，不能只将 `gpr[8]` 改成 `gpr[16]`：

1. 创建时建立在同一逻辑 CPU 中执行两种用户模式所需的架构状态和可用描述符，初始 CS 仍为 x86。
2. 远转移、CS 写入和系统现场导入更新当前段缓存与执行标志；译码使用当前模式。
3. 对 `uc->mode` 的使用逐处区分“创建配置”和“当前指令模式”；不全局改写创建配置来代替架构状态。
4. 公开寄存器读写能访问完整 GPR、XMM/YMM 高寄存器、x87 和实际段状态，不因初始 UC_MODE_32 丢弃高寄存器。
5. `emu_start` 的 begin/until、退出地址及 PC 读写按当前实际执行和接口宽度消费，AMD64 PC 不截断。
6. context 保存恢复包含完整寄存器银行、当前模式相关架构状态及其拥有的描述符存储；恢复后按该现场继续。
7. x86 系统 CONTEXT 未提供的字段保留同一 Uc 原值；不能借系统转换后的临时硬件寄存器补造。

`run` 的参数准备按本次实际目标 ABI 处理；装载与开始执行仍分开，构造不提前调用目标入口。两种模式继续使用同一 Python Uc 对象，不新增会话、RPC 或第二套执行控制接口。

## 12. 构建、初始化与模块迁移

### 12.1 源码与编译归属

| 内容 | 拟议归属与构建 |
|---|---|
| 固定系统存储、独立 CPU、PE32 固定接口 | `runtime/wow64/wow64.h` 与实际固定汇编实现 |
| PE32 TLS、线程记录、唯一 Uc | 现有 thread 所有者；只按本文调整组合与实际输入转换 |
| 共用原生捕获、系统转换、恢复和 NX | 从现有 x64 context 提取；原生 x64 正常编译，WoW64 另编译 AMD64 OBJ |
| 原生高地址访存、系统投递 | 从所属 memory/exception 实现提取完整功能，复用原生 x64 路径 |
| AMD64 handler | 按 AMD64 ABI 编译对应业务实现及具体入口；共享元数据访问显式落实 PE32 来源 |
| AMD64 目标签名及 HOST 索引 | 按 AMD64 SDK 目标采集；按第 8 节选择的 PE32 元数据布局编译 |
| COFF 承载转换及符号连接 | 随构建功能维护生成规则和工具，不单独建立运行期调用框架 |

COFF 转换处理实际生成的节、符号、重定位和 `.pdata/.xdata` 引用；仅修改 Machine 字段不能代替承载转换。保留真实展开信息，按同一原生代码基址解释函数表 RVA，并在代码实际进入前由原生系统登记。函数表、展开信息和代码的期限覆盖全部消费者。

原生调用目标从本进程实际原生模块定位，不能连接 PE32 IAT 项。只连接实际需要的系统入口、代码和定位符号，不建立通用 NT 调用表或可传任意目标的调用器。服务号从实际 x86/AMD64 服务入口分别解析，不硬编码、不按地址排序推算，也不维护版本差异表。

### 12.2 初始化和回收顺序

1. 建立共用原生代码所需的真实系统入口定位与展开登记。
2. context 建立本线程配对、唯一 HOST 存储和实际环境初值；GUEST 初态保持 x86。
3. 登记 x86 与原生 AMD64 的我方 NX 处理入口，保证实际所属分派链能调用。
4. 分别建立两种 ABI 的模块、handler、签名和服务号监控关联，随后允许样本执行。
5. Uc 关闭清唯一 Uc 槽、缓存登记及其 call 自有记录；保留配对记录、HOST 槽和固定样本 TLS 视图至原期限。
6. 线程解除配对结束消费者后，由原所有者释放 HOST allocation、自有栈及线程元数据；系统 TLS、TEB、转换栈和模块块交系统回收。

不新增每次模式切换初始化、AMD64 首次使用标记或执行期绑定。模块及服务号项随真实登记和移除维护，其寿命不由某次 emu_start 决定。

### 12.3 实施顺序

1. 审计本文中的新增结构、真实原型、共享布局和行为边界。
2. 更新架构、context、execute、thread、exception、memory、API、handler、Python 及构建契约。
3. 提取共用 x64 系统捕获、恢复、转换、异常和访存实现，完成 AMD64 OBJ 承载及展开登记。
4. 接通固定 TLS GUEST 存储、独立 HOST 槽和一次完整原生往返。
5. 接通同一 Uc 的动态 CS 模式、完整寄存器、停止继续和 context 保存恢复。
6. 接通高地址取指、读写、原子、公开 UC 内存接口及相关缓存完成点。
7. 接通两种 ABI 的 API/syscall handler、签名和共用日志主线，逐模块完成原生 handler 的共享状态访问。
8. 在三个运行环境完成实际回归。

## 13. 本轮需要人工审计的具体决定

本文已给出可讨论的类型和原型，但以下内容不能由“接口已经列出”推定实现链成立：

| 审计点 | 需要决定的具体内容 |
|---|---|
| 独立数据边界 | 固定系统存储、独立 CPU/段值和调试寄存器输入按已列消费者交付；R12–R15 不保留为长期后端定位，普通 runtime CPU 不扩大 |
| TEB64 环境 | 逐字段确定真实调用场景、来源、写者、读取者和系统已有维护行为后，补齐必要保存值及完整接口；不恢复前稿未证明必要性的整套环境副本 |
| 有效组输入 | 是否采用 `wow64_cpu_write(..., bool debug)`；原始 flags 继续由生产端填写既有字段，PE32 不解码 AMD64 存储 |
| 唯一 HOST 槽 | PE32 槽改为固定 AMD64 系统表示；原 x86 HOST 捕获和原生暂停采集共用该槽，恢复目标可为 x86 |
| 固定汇编与系统恢复 | 以短模式入口进入真实 AMD64 ABI 调用，先保存原 HOST 续行；最终安装继续使用共用原生 NtContinue，不另设远跳转/iretq 两套 GUEST 恢复协议 |
| AMD64 监控元数据 | 是否采用第 8 节“独立函数项 + PE32 承载的 AMD64 目标签名图”，以保留一个 HOST 日志栈和原生高地址目标 |
| handler 的共享服务 | 各原生 handler 对 PE32 线程、Uc、region、缓存及策略状态的实际访问和回收接口，需要逐项交付，不能通过重编译头文件取得错误布局 |
| 无 handler 的实际 syscall | 原调用位置、我方 NX 和系统执行之间的完整链需要落实；不得以循环 NX、签名拒绝或历史执行队列掩盖缺口 |
| 原生异常通知 | 原生 VEH 登记、仿真 AMD64 故障投递、断点 PC 调整及系统未处理回调实际可达性分别落实，不借 x86 通知承诺 AMD64 行为 |

这些是设计中影响执行结果或接口使用的审计决定，不增加运行期预检、拒绝码、校验脚本、hash、清单或部署闸门。审计确认前不据本文开始实现代码。

## 14. 实际回归范围

分别运行原生 Windows WoW64、固定修补 Wine 新 WoW64，以及原生 x64 后端。固定 Wine 从项目补丁和实际构建入口分析，不以未修补上游行为替代依据。

| 场景 | 实际观察的结果 |
|---|---|
| 同一 Uc 反复跨模式 | CS 及译码随实际转移改变，CPU 和样本栈连续，无第二个 Uc |
| 停止继续与 context 保存恢复 | 在两种模式及真实 callback/展开中停止后，恢复同一逻辑现场继续 |
| 完整 GPR、XMM/YMM 高寄存器与 x87 | 原生往返保留所需内容；x86 部分系统输入不破坏未提供的高寄存器 |
| R12–R15 与后端定位 | GUEST 将这些寄存器用于自身计算并经原生执行/NX 交回后，仍保留其有效值，后端通过 TLS 找到同一 Uc 和 HOST 槽 |
| Suspend/Get/Set/Resume | 恢复被中断 HOST 指令及硬件调试组，保留对 Uc 的 Set 修改 |
| 高地址取指、读写与原子 | 无地址截断；含跨页、向量及 16 字节 CAS 的实际语义 |
| 两种模式真实调用与 callback | 实际 ABI 参数、原调用帧和返回关系连续，NX 交回同一 Uc |
| 仿真故障与原生异常 | 分别进入对应架构真实分派；不把 AMD64 原场经 CONTEXT32 补造 |
| 公开 UC 内存接口 | 映射、读写、改权、解除映射与关闭按既有错误、归属和完成点语义运行 |
| x86 监控 | 既有 API/syscall、反调试、时间、硬件、WMI/DXGI、传感器和日志能力保留 |
| AMD64 监控 | 按 CS 和完整 EAX 命中相应 handler/签名；与 x86 索引不串用，无签名仍执行 |
| 原生 x64 后端 | 共用实现迁移后保留原有完整能力和实际 ABI，不退化成 WoW64 专用路径 |

本表描述实施后的实际功能回归，不表示本草案已经运行或通过这些场景。本轮只有设计文档变更。

## 15. 实现依据与后续归档

- [文档入口](README.md)、[架构](architecture.md)：定位现有功能整体、执行链与状态所有者。
- [context](modules/L2-runtime/context.md)、[thread](modules/L2-runtime/thread.md)、[exception](modules/L2-runtime/exception.md)：现场生产、环境交接、首次接入、系统分派和失败边界。
- [API](modules/L2-runtime/api.md)：普通函数与 syscall 的共同准备、handler 入口、签名图、唯一日志栈及真实返回观察。
- [memory](modules/L2-runtime/memory/memory.md)：region、真实页访问、公开 UC 内存与缓存完成点。
- [WoW64 系统参考](windows/wow64.md)、[Wine 补丁](../patches/wine-wow64-context.patch)、[Wine 构建](../scripts/build-wine.sh)：实际系统转换与固定平台依据。
- [Windows 平台与版本依据](windows.md#平台与版本依据)：第 6.4 节采用指定版本实际机器码分析，不把系统私有寄存器约定和 RVA 当作公共 ABI。
- [Microsoft XSTATE 定位](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)：系统扩展组件按描述定位及有效 mask。
- [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[动态函数表](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)：实际原生调用与展开责任。

审计通过的完整声明与时序最终分别归所属模块文档维护；本文在该轮迁移完成后按审计记录处理，不长期建立另一份与模块契约并行的权威定义。
