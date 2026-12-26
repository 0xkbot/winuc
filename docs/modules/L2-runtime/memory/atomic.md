# atomic：原子读改写

本页是[内存](memory.md)中 `atomic.c` 及其 Unicorn 集成补丁 的完整契约。

对应目标实现：`src/backend/runtime/memory/atomic.c`。本文件实现直接CAS与GUEST实际CAS；指令级RMW和hook接线由UC补丁消费这些接口。

## 原子值与比较交换声明

```c
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* CAS的compare/new输入或observed输出；16字节用lo/hi，小宽度只用lo。 */
} runtime_atomic_value_t;
/* atomic.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足，宽度由当前HOST可执行的原子指令承担；其余使用既有GUEST实际CAS。 */
/* observed 正常返回时为真实旧值。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value, runtime_atomic_value_t * observed);
/* wow64/memory/memory.h。PE32 HOST 进入 AMD64 HOST 执行直接 CAS，size 为 1/2/4/8/16 字节。
 * 操作数只借用至返回，observed 取得实际观察到的原值。 */
void wow64_call_amd64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed);
/* 同承载线程进入GUEST执行一次真实CAS；正常返回交付observed，匹配由observed与compare判断；异常交系统。 */
/* 本次 compare/value/observed 仅借用到实际往返结束；真实处理器决定提交与原生异常，不返回辅助故障对象。 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
```

### 同步 GUEST 调用帧

```mermaid
sequenceDiagram
    participant H as 本线程 HOST 调用帧
    participant C as context 配对环境
    participant G as GUEST 实际 CAS
    H->>C: 捕获续行到唯一 HOST 槽
    H->>C: 按 GUEST CS 选择入口，由 context_switch 安装实际现场及环境
    C->>G: 对应入口建立真实 CAS 调用帧
    G->>G: 原地址执行一次实际 CAS
    alt 正常完成（含比较不匹配）
        G->>C: observed；同一 context_switch 恢复 HOST
        C->>H: 继续原帧，消费 observed
    else 原生异常
        G->>G: Windows/Wine 原分派、恢复或展开
    end
```

compare/value/observed 借用覆盖真实往返，HOST 帧须保持存活；当前范围不考虑同一线程同时发生 NX 交接与 CAS。

```c
/* atomic.h 声明，atomic.c 实现；固定汇编调用点借用本次实参；HOST 现场直接定位配对环境的唯一槽。
 * 正常 CAS 完成后经 context_switch 交回该 HOST 帧，原生异常交 Windows。 */
__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
/* context_x86/x64.asm 的固定实际调用点，在 GUEST 安装后建立本构建 ABI 调用帧。
 * arguments 为 address/size/compare/value/observed 五个本机字；
 * 借用限于本次 HOST 帧存活期，origin_pc 填入该 GUEST 调用点的返回槽。
 * x64 使用 RBP 锚定动态对齐帧并提供 unwind 信息；不切换环境或选择其它调用目标。 */
__declspec(noreturn) void __fastcall context_atomic_call(
    const uintptr_t * arguments, uintptr_t origin_pc);

/* wow64/memory/memory.h：PE32 HOST 只取 AMD64 CAS 固定入口的映像地址。 */
extern const uint8_t wow64_amd64_guest_cmpxchg[];
```

PE32 内的 AMD64 GUEST 由 `wow64_amd64_guest_cmpxchg` 在原 GUEST 栈建立可展开的 AMD64 帧。RCX、RDX、R8、R9 交付完整目标 VA、字节数、compare 和 new，R10 携带 observed 指针，由入口写入 AMD64 第五参数位置。R11 交付原指令位置，供展开读取。入口调用已有的 `wow64_amd64_atomic_cmpxchg` 执行一次实际 CAS。正常完成后经 `wow64_amd64_context_return_host` 恢复本次 AMD64 HOST 续行，最后由原 PE32 HOST 调用帧消费 observed。三个操作数对象由本次 HOST 帧持有，实际 CAS 只在往返期间借用。 [AMD64 访存帧](access.md#guest-实际-abi-调用点)

## 原子 RMW

原子读改写（RMW）必须把读取旧值、计算和提交新值作为一次原子操作。接管实例共享同一个 Windows 真实地址空间，其翻译采用并行内存语义：LOCK 指令与隐式加锁的 XCHG 使用真实原子操作，不能拆成互相独立的读取和写入。cmpxchg、xchg、算术、位操作及 min/max 都消费真实比较交换（CAS）的结果，不以普通读取代替原子取得的旧值。普通 `uc_open` 实例保持原翻译分支。

guest cmpxchg 直接以原比较值和替换值执行一次真实 CAS，以 observed 取得实际 old，并据比较结果确定 new；比较不匹配也是本条指令的真实完成，不进入提交重试。其余需从旧值计算 new 的操作使用 CAS 循环，old/new 取自最终提交。Unicorn 仿真故障沿原 invalid hook 及必要系统投递；原生实际异常交 Windows/Wine。

```mermaid
flowchart LR
    read["READ hook<br/>stop 可取消提交，CAS 重试不重复 hook"] --> view[实际地址、权限与代码页交接]
    view --> cas{普通对齐 R/W 直接页？}
    cas -->|是| host[使用正确宽度的主机 CAS<br/>cmpxchg 执行一次，其余按提交需要循环]
    cas -->|否| guest[GUEST 实际访问执行真实 CAS]
    guest --> fault{Windows 实际结果}
    fault -->|异常| event[Windows/Wine 原分派；标准未处理入口通知 Python]
    fault -->|完成| result[一次原子提交的 old/new]
    host --> result
    result --> after["READ_AFTER 报告一次实际 old"]
    after --> write["WRITE 报告一次实际 new，保持原 hook 原型"]
    write --> use[本条结果寄存器与标志写回]
    use --> retire{实际退出请求？}
    retire -->|否| next[下一条指令]
    retire -->|是| exit[保留显式 PC 改写，否则 PC 指向下一条；退出当前执行]
```

| RMW hook / 退休阶段 | 时点与实际输出 | 停止及并发语义 |
|---|---|---|
| 16 字节事件 | 仍用 int64_t value，仅报告 old/new 低 64 位 | CPU 的 CAS 比较与结果保留完整 lo/hi，不新增长期快照 |
| 提交后的回调 | hook 修改 CPU、同地址内存或请求 stop 时，原子操作已提交 | 不回滚、不重复提交；回调再次读内存可见其它线程新写入，不保证等于事件 new；hook 重入执行受 [runtime 执行入口约束](../execute.md#执行入口与宿主续行)限制 |
| READ_AFTER / WRITE 请求停止 | 先写回本条实际结果寄存器及惰性 flags，再于下一条前退出 | PC 默认指向下一条，从该处恢复不重复 RMW；hook 显式改 PC 且设置 quit_request 时保留改写 |
| 指令退休（retire） | 已提交操作连同结果寄存器和 flags 全部写回 | 读取既有 cpu_loop_exit_requested，响应 stop、timeout 及实际退出请求；有无 CODE hook 均相同，不通过 GETPC 回到已提交指令 |
| 普通 Uc / managed 非 RMW | 保持原 hook 时序 | 不采用本表的 RMW 专属时点 |

原子指令的 hook 与退休接线见本节 [Unicorn 集成层原子类型](#unicorn-集成层原子类型)。

对于普通、已提交、可读写且对齐的真实页，后端按主机实际可直接执行的宽度使用主机原子 CAS：直接与慢路径均使用完整 64 位地址，路径选择依据真实页语义、实际执行模式及指令能力，PE32 标识或地址槽宽度不能单独代替这些条件。1/2/4/8/16 字节操作按实际处理器指令能力执行；直接路径的能力以 HOST 实际访问时的模式和处理器指令为准，本端模式变化保持 HOST 归属。需要沿 GUEST 实际 CAS 执行的路径由 context_switch 安装该样本动作的模式、现场、独立栈和环境，再由真实指令交付结果；只改变 HOST 模式不能代替安装这份样本环境。GUEST 实际访问由页面语义与真实指令需要决定，不能由内部指针宽度决定。

未对齐、跨页、TEB 环境字段改道，以及 guard、只读或未提交页的访问，由同一承载线程执行 GUEST 探测，交真实处理器和 Windows 决定访问结果与故障。

探测先安装 GUEST 端点的 TEB 字段，再在原真实地址执行；它不拼接两次访问，也不以“不支持”为由拒绝有效的 x86 访问。内部实际 ABI 调用暂时清除 TF 和 DF，原 Unicorn CPU 的 TF 与指令退休语义保持不变。原生异常保持系统原记录，由 Windows/Wine 自动分派。

| CAS 路径 | 正常结果与异常边界 |
|---|---|
| HOST 直接 CAS | 本次实际调用提供 observed；在寄存器被辅助函数覆盖前取得真实 CAS 结果 |
| GUEST 实际 CAS | 按当前 GUEST 模式的 ABI 传 compare/new 与结果地址，恢复 HOST 后消费 observed |
| 比较不匹配 | 本条 CAS 正常完成，仍返回真实 observed，不按访问失败重试 |
| 原生 #GP、guard、AV、SO | Windows/Wine 原分派，不捕获后改码、改 PC 或另行重投递 |
| 原 UC 判定的仿真访存故障 | 先交 Python invalid-memory hook；未消费时只作必要 Windows 投递，到达标准未处理入口后切回 HOST 通知 Python |
| 代码页写入 | 保留原 UC 精确 SMC 失效与跨实例代码一致性，不增加错误修补 |

## Unicorn 集成层原子类型

```c
/* 第三方 DisasContext 中本项目新增字段；其余未修改字段归 Unicorn。
 * 仅翻译本条指令期间有效，无共享运行时状态。 */
bool win_atomic_rmw; /* 原子操作生成点置位；insn_start清除；正常指令末尾消费 */
/* helper.h / mem_helper.c：只由managed原子指令在结果与flags写回后生成调用。
 * 有实际退出请求时保留quit_request的PC，否则设置next_eip；清除旧PC同步标记后直接退出。
 * 无项目锁，不重放指令，不恢复当前helper的GETPC。 */
void helper_win_atomic_retire(CPUX86State *env, target_ulong next_eip);
```

operation 由当前指令选择；result 保存实际 CAS 观察值与最终替换值。

```c
typedef enum win_atomic_op {
    WIN_ATOMIC_CMPXCHG, /* 按原比较值执行一次 CAS。 */
    WIN_ATOMIC_XCHG, /* 无条件交换。 */
    WIN_ATOMIC_ADD, /* 实际宽度加法。 */
    WIN_ATOMIC_AND, /* 按位与。 */
    WIN_ATOMIC_OR, /* 按位或。 */
    WIN_ATOMIC_XOR, /* 按位异或。 */
    WIN_ATOMIC_SMIN, /* 有符号最小值。 */
    WIN_ATOMIC_UMIN, /* 无符号最小值。 */
    WIN_ATOMIC_SMAX, /* 有符号最大值。 */
    WIN_ATOMIC_UMAX, /* 无符号最大值。 */
} win_atomic_op_t;
typedef struct win_atomic_result {
    runtime_atomic_value_t old_value, new_value; /* 最终提交的 old/new，供 hook 和结果写回使用。 */
} win_atomic_result_t;
```

## Unicorn 真实访存集成接口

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
 * fault_address 和该 Uc 的本次样本 PC 直接填写 uc->win_exit.memory_fault；
 * 设置 RUNTIME_EXIT_MEMORY_FAULT 后退出内层，由 HOST 循环安排首次机会投递。
 * synced 决定是否还需由 retaddr 恢复本条现场，不保存故障包装或读取失败状态。hook 要求重试时重新读取其修改后的 CPU/地址/页面；
 * hook 请求停止时沿原 UC 停止分支返回，不投递旧故障记录。 */
static void win_memory_failure(CPUArchState *env,
    uintptr_t retaddr, uc_err error, uint64_t fault_address, bool synced);
/* 本次 invalid hook 处理、停止和未处理故障的实际消费点；可退出内层，不重置公开预算，不建立另一层执行。 */
static void win_memory_fault_retry(CPUArchState *env, target_ulong address,
    unsigned size, uint64_t value, uintptr_t retaddr,
    uc_err error, uint64_t fault_address, bool *synced);
/* 本次填充后按值取得连续同语义范围；相同 rw/fetch/redirect 的后续区间可合并到本次访问。
 * 取指的原生交接及 UC 故障 hook 在此消费；hook 返回重试重新查询，不跨回调借用 TLB 指针。 */
static memory_access_view_t win_memory_access(CPUArchState *env, target_ulong address,
    unsigned size, TCGMemOpIdx oi, MMUAccessType type, uint64_t value,
    uintptr_t retaddr, bool *synced);
/* 比较完整 lo/hi。 */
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
/* 普通原生写入及本条 RMW 提交前按真实页键失效相交 TB，沿 UC 页成员锁完成；不取后端叶锁、不触碰代码字节。 */
static void win_memory_invalidate(CPUArchState *env, target_ulong address,
                                  unsigned size, uintptr_t retaddr);
/* 本次 HOST RMW 调用，无项目锁；compare/value 借用，observed 仅实际 CAS 正常完成后可消费，异常沿本章实际访问边界。 */
static void win_atomic_cas(CPUArchState *env, target_ulong address,
    unsigned size, uintptr_t retaddr, const runtime_atomic_value_t *compare,
    const runtime_atomic_value_t *value, runtime_atomic_value_t *observed);
/* 当前指令 HOST 调用，无项目锁；按值返回最终提交的 old/new，hook 时序和停止沿本章；不回滚已提交结果。 */
static win_atomic_result_t win_atomic_memory(CPUArchState *env,
    target_ulong address, unsigned size, win_atomic_op_t operation,
    runtime_atomic_value_t compare, runtime_atomic_value_t value,
    TCGMemOpIdx oi, uintptr_t retaddr);
```

## 原子与访问退出的集成声明

这些内部入口由当前指令真实访存路径调用；地址、操作数与恢复点只在该次指令有效，16 字节 CAS 使用完整 Int128，结果、invalid hook 和异常退出沿本章 RMW/访存契约。

```c
/* 同一 Uc 的当前 HOST helper；必要时按 retaddr 恢复现场后退出内层，不返回本 helper，不释放调用方数据。 */
static void win_access_exit(struct uc_struct *uc, uintptr_t retaddr, bool synced);
/* 本条指令借用 env/retaddr，按完整 128 位比较及替换，返回真实观察旧值；未匹配也是完成，不拆成两次 CAS。 */
Int128 uc_win_atomic_cmpxchg16(CPUArchState *env, target_ulong address,
                              Int128 compare, Int128 value, uintptr_t retaddr);
```
