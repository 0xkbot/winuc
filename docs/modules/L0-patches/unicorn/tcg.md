# tcg：翻译块执行与真实地址访存

本主题属 [Unicorn 补丁](unicorn.md)。Unicorn 的动态代码生成器 TCG 在 HOST 上将 GUEST 指令译成翻译块（TB），并执行同一 Uc 的 GUEST 逻辑 CPU。译码交付指令、访存和执行边界，runtime 消费需要真实 Windows 执行的退出事件。 [运行时执行主线](../../L2-runtime/execute.md#执行调用与内层退出)

## 代码缓冲区与 HOST 续行

Windows 用一次 `VirtualAlloc(MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)` 建立 TCG 生成代码区。Windows 和 Wine 的 x86、x64 构建中，每个受管 Uc 默认取得 128 MiB，主线程和首次接入的工作线程各自使用自己的缓冲区。实例的 TCG 上下文在停止与继续时保留缓冲区，整体清刷重置生成区，实例销毁时用 `VirtualFree(MEM_RELEASE)` 释放。生成代码区在引擎初始化阶段取得。 [缓冲区补丁](../../../../patches/unicorn/eager-jit/qemu/accel/tcg/translate-all.c.patch) · [实例字段补丁](../../../../patches/unicorn/eager-jit/include/uc_priv.h.patch)

AMD64 Windows 的 clang-cl 构建将 QEMU 内部 `sigsetjmp` / `siglongjmp` 接到 `uc_setjmp` / `uc_longjmp`。调用帧持有既有 256 字节 `jmp_buf`，保存调用者续行栈指针、返回地址、ABI 非易失通用寄存器、XMM6–XMM15、MXCSR 与 x87 控制字。退出直接恢复本线程仍存活的 HOST 执行帧，生成代码帧无需参与系统展开。首次返回为 0，恢复时传入 0 会得到 1。实际 HOST/GUEST 交接沿 runtime 的 `context_switch` 进行。 [Windows 跳转声明](../../../../patches/unicorn/win-integration/qemu/include/sysemu/os-win32.h.patch) · [AMD64 实现](../../../../patches/unicorn/win-integration/qemu/util/setjmp-wrapper-win32.asm.patch) · [平台约束](../../L2-runtime/exception.md#平台约束)

```c
/* AMD64 clang-cl。env 由本线程仍存活的捕获帧持有并复用。 */
__attribute__((returns_twice)) int uc_setjmp(jmp_buf env);
__declspec(noreturn) void uc_longjmp(jmp_buf env, int val);
```

## 执行入口与退出

`uc_emu_start` 按逻辑 CPU 设置 PC，沿原 Unicorn 准备本轮执行，受管路径调用 `runtime_execute`。`cpu_exec` 在查找下一块前消费 `until` 和指令预算，按剩余 `count` 限制下一块的指令数。直接链接到已生成的块时，由 `helper_win_tb_entry` 再按块入口 PC 消费当前停止条件、异步退出及预算。受管 x86 译码在下一个停止地址或下一页的首条新指令之前截断顺序翻译。单出口的 `until=0` 表示无地址条件，多出口取显式列表。修改出口后，`uc_win_sync_exits` 在 HOST 执行边界失效相关旧块。 [UC 执行入口](../../../../patches/unicorn/win-integration/uc.c.patch) · [CPU 执行循环](../../../../patches/unicorn/win-integration/qemu/accel/tcg/cpu-exec.c.patch) · [通用译码循环](../../../../patches/unicorn/win-integration/qemu/accel/tcg/translator.c.patch) · [块入口 helper](../../../../patches/unicorn/win-integration/qemu/accel/tcg/tcg-runtime.c.patch) · [退出地址同步](../../../../patches/unicorn/win-integration/qemu/include/sysemu/cpus.h.patch)

```mermaid
flowchart TD
    RUN["HOST · uc_emu_start → runtime_execute → vm_start"] --> FIND["cpu_exec 按当前 PC、模式和预算查找或生成 TB"]
    FIND --> ENTRY["helper_win_tb_entry 消费停止和退出请求"]
    ENTRY -->|允许执行| TB["命中时派发 BLOCK hook 并消费退出请求<br/>随后执行指令与 helper"]
    TB -->|直接链接| ENTRY
    ENTRY -->|退出| LOOP["tcg_cpu_exec 消费 CPU 执行结果"]
    TB -->|回调、故障或执行退出| LOOP
    LOOP -->|仅需重译| FIND
    LOOP -->|停止、错误、原生交接或内部缓存退出| RUNTIME["返回 runtime_execute"]
```

`tcg_cpu_exec` 对单纯的 `quit_request` 在本次执行内继续重译。收到停止、UC 错误或原生交接事件时将结果交给外层。缓冲区耗尽等内部退出也回到 `runtime_execute`，由原执行范围继续。恢复仿真时保留原生执行期间到达的退出请求。 [虚拟 CPU 循环](../../../../patches/unicorn/win-integration/qemu/softmmu/cpus.c.patch) · [事件处理](../../L2-runtime/execute.md#事件处理)

### 停止地址同步

公开执行入场、RUN 安装目标限制或公开设置出口后，新的 `until` 或多出口地址可能位于已有翻译块内部。出口的写入方交付一项待消费的本 Uc 翻译失效，HOST 在下一次内层执行或从当前 hook 继续前消费。普通原生交回沿用本次已生效的出口。仅检查块首会错过这个停止点。接管实例在 HOST 中复用 Unicorn 对出口前一字节的局部失效，撤销覆盖该边界的旧块和直链。重新翻译时，上一条指令结束在出口处便结束本块，下一块入口沿已有停止语义返回，不在块中嵌入本次出口的 HLT。变更只影响当前 Uc 的翻译，不发布内存写事件。普通 Unicorn 仍在执行后清除带有出口指令的块。

```c
/* 当前 HOST，消费本 Uc 待应用的出口边界，失效覆盖这些边界的块。 */
void uc_win_sync_exits(uc_engine *uc);
```

```mermaid
flowchart LR
    UPDATE["公开执行入场 / RUN 目标限制 / 出口配置"] --> PENDING["同一 Uc 持有待生效的出口失效"]
    PENDING --> APPLY["HOST 在内层入场或 hook 返回时消费"]
    APPLY --> NEXT["失效交叉 TB，沿实际出口继续"]
```

### 内层退出接口

```c
/* uc_priv.h 声明，Unicorn 补丁的 cpu-exec.c 实现。当前 HOST 内层执行调用，
 * 设置 uc->exit_request 并通知逻辑 CPU；调用点负责所需的现场同步及离开内层。 */
void uc_win_request_exit(uc_engine *uc);
/* 当前执行线程在 HOST 的 Unicorn 故障生产处调用，调用时不持项目锁，也不位于 VEH 中。
 * 原 hook 未消费后填写 uc->win_exit.cpu_fault，设置 RUNTIME_EXIT_CPU_FAULT 并请求退出。
 * pc 是故障指令或 TF trap 提交后的下一指令，next_pc 是软件中断的续行。 */
static void win_cpu_exception(CPUState * cpu, int vector, bool software,
                              uint64_t pc, uint64_t next_pc);
```

`cpu_handle_exception` 先派发无效指令或中断 hook。未消费的受管 CPU 故障由 `win_cpu_exception` 填入本轮退出输入，HOST 循环消费后沿实际 GUEST 模式安排系统投递。 [x86 异常事实](x86.md#异常事实与系统门) · [Windows 记录转换](../../L2-runtime/exception.md#cpu-故障事实与记录转换)

## 接管实例的执行计时

非零 `timeout` 取得一次计时线程及完成事件。普通 `emu_start` 的受管计时从计时线程开始计算，RUN 从目标入场的单调时间开始。线程等待事件或预算到期，到期设置超时并提交 `uc_emu_stop`。收尾设置事件，按 `_beginthreadex` 返回的原句柄等待计时线程结束，随后回收句柄和事件。RUN 记录目标耗时供工作线程等待使用。实际事件、线程或等待失败由发现处写后端诊断并终止。 [计时实现](../../../../patches/unicorn/win-integration/uc.c.patch) · [线程句柄所有权](../../../../patches/unicorn/win-integration/qemu/util/qemu-thread-win32.c.patch) · [RUN 启动帧](../../L3-loader/init.md#启动帧与实际调用点)

```mermaid
flowchart LR
    START["本次执行启动计时"] --> EVENT["Uc 持有本次完成事件"]
    START --> THREAD["原线程句柄由计时线程记录持有"]
    EVENT -.-> WAIT["计时线程借用事件，以剩余预算等待"]
    WAIT -->|预算用尽| STOP["请求 uc_emu_stop"]
    END["本次目标返回 / 公开停止 / 错误退出后的计时收尾"] -->|发送完成信号| EVENT
    END --> JOIN["等待实际线程退出"]
    THREAD -.-> JOIN
    JOIN --> RELEASE["关闭线程句柄和完成事件"]
```

```c
/* uc.c：本轮完成事件使用通知事件类型。 */
typedef enum win_event_type {
    WIN_NOTIFICATION_EVENT,
    WIN_SYNCHRONIZATION_EVENT,
} win_event_type_t;

NTSYSAPI NTSTATUS NTAPI NtCreateEvent(PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES attributes, win_event_type_t type, BOOLEAN initial_state);
/* 计时线程在退出前借用本轮事件和 Uc。 */
static void *win_timeout_fn(void *arg);
/* 执行方唤醒并等待计时线程，随后关闭完成事件。 */
static void win_emu_timer_join(uc_engine *uc);
/* Unicorn 私有集成接口；在请求目标调用前、实际返回后于 GUEST 普通帧调用。
 * 本次公开控制为 RUN 时，调用前以 until VA / timeout 微秒安装目标限制，
 * 实际返回以 0/0 结束限制，包括唤醒并 join 已启动的计时线程。
 * 新的 emu_start 按其自身参数执行，本接口不以旧 RUN 参数覆盖该次控制。
 * 不执行 Uc、不运行用户 hook；公开停止时仍由原 UC 收尾 join 该次计时线程。 */
void uc_win_run_target(uc_engine * uc, uint64_t until, uint64_t timeout);
```

## 仿真停止与重新翻译

x86 接管的 CODE 和 BLOCK 回调由生成点借用当前 TB，MEM 回调从实际 JIT 返回地址定位。每个回调返回都消费缓存变更及已请求的停止，再以回调前的 `tb_flush_count` 确认 TB 存储仍有效；局部失效由当前 TB 的 `CF_INVALID` 表达。CODE、BLOCK 和提交前 MEM 撤销当前指令后立即结束旧事件分派并退出重取指，后续回调取得实际重译后的指令。内部重试按 BLOCK 尚未计数、CODE／提交前 MEM 已计数的时点只退回一次计数。

READ_AFTER 和原子提交后回调已经消费真实访存。此时失效只请求在本条指令完成结果、标志和实际续行位置后退出，不能从访存 helper 回退或重放读取，也不退回指令计数。顺序续行和控制转移沿各自已有指令出口消费请求；hook 显式写入 PC 时保留该目标。整块 flush 后不再借用旧 TB 或其查找地址。

接管实例的成功访存不再使用普通 UC 紧接 load/store 的指令内退出点；实际访存失败和读写前取消仍在访存 helper 内立即退出。译码器为含访存或指令 helper 调用的顺序指令生成提交后出口，间接跳转及 RET 在安装实际目标前消费同一请求。同条指令后续访存借用已有的退出请求，完成既已开始的指令，不新增跨指令阶段字段。

指令前 hook 写入 PC、装载代码段或恢复改变取指位置与译码条件的 CPU 快照时，复用 `quit_request` 退出当前块。快照恢复依据 Unicorn 的线性 PC、CS 基址和翻译标志确定是否需要重新取指。该请求与块失效同时发生时，未执行的指令只退回一次计数。后续从已安装的 PC 和段缓存继续，`skip_sync_pc_on_exit` 仅覆盖这一次退出，内部继续前结束其有效期。复用既有计数器、退出标记和 timer，不新增全局计数、控制模型或 hook 收尾协议。TB 缓冲区耗尽时仍通过原 UC 执行请求的既有退出分支返回 runtime 内部循环，再继续执行，不把它当作公开调用完成。

`do_tb_flush` 更新 `uc_struct.tb_flush_count`。停止在当前指令边界返回。恢复前先消费实际退出条件，后续按已安装的 PC 和本次剩余预算重新取指。 [UC 回调分派](../../../../patches/unicorn/win-integration/uc.c.patch) · [runtime 缓存同步](../../L2-runtime/memory/cache.md#缓存同步控制流)

```c
/* hook 调用点读取 uc_struct.tb_flush_count，判断当前 TB 是否经过整体 flush。 */
/* flush_count 为 callback 前代次；counted 为本条未完成指令已经过 count hook。 */
/* 所属 HOST 的 MEM hook 返回；jit_return 定位调用者的 TB。无项目锁。 */
void uc_win_hook_return(uc_engine * uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);
/* 已完成访存的回调返回；失效只请求在当前指令完成后退出，不回退计数。 */
void uc_win_hook_return_after(uc_engine * uc, uintptr_t jit_return,
                              unsigned flush_count);
/* 所属 HOST 的 CODE/BLOCK hook 返回；tb 由生成点借用，flush_count 匹配时才读取。无项目锁。 */
void uc_win_hook_return_tb(uc_engine * uc, struct TranslationBlock * tb,
                           unsigned flush_count, bool counted);
/* helper.h / mem_helper.c：当前指令的结果与 flags 已写回，无项目锁。
 * 有退出请求时保留 hook 显式写入的 PC，否则安装实际 next_eip；不重放指令。
 * 顺序指令与间接控制转移的生成出口共用本 helper。 */
void helper_win_memory_retire(CPUX86State *env, target_ulong next_eip);
```

### CODE 回调长度

`gen_uc_tracecode` 和 `gen_win_uc_tracecode` 在生成回调时交付装载长度常量的 `TCGOp *`。译码完成后沿这个操作直接写入字节数。接管路径的非法或未知编码在各自译码出口填入已消费的字节数。超过 x86 指令长度上限而提前退出译码时，CODE 回调接收初始值 `0`。这项长度语义适用于当前回调，下一次重译使用届时的代码和 hook。 [TCG 回调生成](../../../../patches/unicorn/win-integration/qemu/include/tcg/tcg-op.h.patch) · [长度回填](../../../../patches/unicorn/code-hook-size/qemu/include/tcg/tcg-op.h.patch) · [x86 译码出口](../../../../patches/unicorn/code-hook-size/qemu/target/i386/translate.c.patch) · [零长度分派](../../../../patches/unicorn/code-hook-size/uc.c.patch)

```c
/* tcg-op.h：返回装载回调长度的 TCG 操作，供本次译码写入。 */
static inline TCGOp *gen_uc_tracecode(TCGContext *tcg_ctx, int32_t size,
                                      int32_t type, void *uc, uint64_t pc);
static inline TCGOp *gen_win_uc_tracecode(TCGContext *tcg_ctx, int32_t size,
    int32_t type, uc_engine *uc, uint64_t pc, TranslationBlock *tb);
/* 未生成回调时 size_op 为空，size 以字节计。 */
static inline void gen_uc_tracecode_set_size(TCGOp *size_op, uint32_t size);
```

## 翻译缓存与代码页

Windows 构建用 64 位 `ram_addr_t` 和目标物理地址位数承载翻译页索引。接管实例以真实 GUEST 线性地址作为代码页键，PE32 的高地址仍可关联 TB。`PageDesc` 持有代码页和 TB 的关联，新增代码页关联时刷新页 TLB，写入时按实际字节范围精确失效。过大的失效范围或尾后地址溢出使用 TB 和 TLB 整体清刷。请求生成 TB 时先同步已有失效，再按当前取指状态查找或生成。 [地址类型](../../../../patches/unicorn/win-integration/qemu/include/exec/cpu-common.h.patch) · [TB 页索引与失效](../../../../patches/unicorn/win-integration/qemu/accel/tcg/translate-all.c.patch) · [清刷代次字段](../../../../patches/unicorn/win-integration/qemu/include/exec/tb-context.h.patch) · [变更发布与代码一致性](../../L2-runtime/memory/cache.md#代码一致性)

| 时点 | 动作 |
|---|---|
| 生成翻译块 | 沿原 `PageDesc` 链登记块覆盖的页，并清除本实例该页 TLB 写入口 |
| 填 TLB | `PageDesc.first_tb` 非空时写入口带 `TLB_NOTDIRTY` |
| `notdirty_write` | 接管实例不查 `memory_mapping`，以实际写入地址和长度调用原精确 SMC 失效流程；该页已无翻译块时写入口恢复直通 |

普通 store 与原子写沿 UC 的精确失效及当前 TB 退出路径。UC 持有 TB、页成员及失效链，数据页没有 TB 时直接写入。

```c
/* page 为引擎实际页键，查询既有 PageDesc 成员。 */
bool uc_win_page_has_code(struct uc_struct *uc, uint64_t page);
```

## 取指与普通访存

接管 TLB 填充从 `memory_access_query` 取得 Windows 区间视图，按读写权限和取指分类生成 TLB 项。IOTLB 保留属性一致区间的长度、取指分类、页面类别和改道标志，供本次 helper 消费。高地址或改道页的取指可保留真实代码页键，字节经 helper 读取。TLB 命中后若执行路径调用 hook 或实际 Windows 访问，后续访问重新取得当时的页视图。 [TLB 表项](../../../../patches/unicorn/win-integration/qemu/include/exec/cpu-defs.h.patch) · [访存实现](../../../../patches/unicorn/win-integration/qemu/accel/tcg/cputlb.c.patch) · [区间交付字段](#unicorn-区间交付字段)

| 本次访问 | TCG 的处理和后续消费者 |
|---|---|
| 可仿真取指 | 使用当前页视图，按 GUEST 地址取得指令字节。PE32 中地址超出 HOST 指针范围的读取经固定原型进入 AMD64 HOST |
| 原生执行目标 | 请求退出内层，`runtime_execute` 用同一 Uc 的现场准备原生调用 |
| 需由 Windows 实际处理的访问 | guard 和相应的只执行页读取交给同步 GUEST 访问，沿系统实际结果继续 |
| 普通数据读写 | 命中时在实际读取或写入前派发原 MEM hook。按访问顺序解析标量操作数的区间，处理跨区间或改道，代码写入在提交前失效相交 TB |
| UC 访存失败 | 先按错误种类派发原 invalid-memory hook。处理成功时，译码取指重试原访问，JIT 路径从恢复后的指令现场再执行。故障未被消费时向 `win_exit` 写入实际访存地址和访问种类，交 runtime 投递 |

[页面与访问语义](../../L2-runtime/memory/access.md#页面语义) · [AMD64 HOST 地址访问](../../L2-runtime/memory/uc_memory.md#amd64-host-地址访问) · [仿真故障投递](../../L2-runtime/exception.md#仿真指令故障向-windows-投递)

普通读写前的 hook 可以在访存提交前停止。`READ_AFTER` 已取得数据，原子读改写的 `READ_AFTER` 和 `WRITE` 已取得原子操作结果。此时请求退出由 x86 译码生成的指令末尾入口消费，先完成寄存器、标志和续行地址。间接跳转及 RET 使用实际目标。TCG 对普通实例仍生成紧随访存操作的原检查点。 [TCG 访存操作生成](../../../../patches/unicorn/win-integration/qemu/tcg/tcg-op.c.patch) · [x86 指令出口生成](../../../../patches/unicorn/win-integration/qemu/target/i386/translate.c.patch) · [提交后退出](../../../../patches/unicorn/win-integration/qemu/target/i386/mem_helper.c.patch)

### 访存 helper

当前 HOST 的访存帧借用逻辑 CPU、JIT 返回位置和本条操作数。回调结束或 GUEST 实际访问后，后续访存重新取得页面视图。

```c
/* 同一 Uc 的当前 HOST helper；必要时按 retaddr 恢复现场后退出内层，不返回本 helper，不释放调用方数据。 */
static void win_access_exit(struct uc_struct *uc, uintptr_t retaddr, bool synced);
/* 本条访存的 HOST 执行帧调用，无项目锁；env/retaddr 借用，synced 为本次现场同步输出。
 * 每个回调返回消费缓存失效；committed 表示已发生访存，退出延后至指令结果完成。 */
static void win_memory_hook(CPUArchState *env, target_ulong address,
    unsigned size, int hook_index, uc_mem_type event, uint64_t value,
    uintptr_t retaddr, bool *synced, bool committed);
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
```

### Unicorn 区间交付字段

```c
/* qemu/include/exec/cpu-defs.h：CPUIOTLBEntry 中的项目新增字段。
 * 原生布局；仅由 WinUc 填充和本次慢路径消费，不改变 TCG 快路径项布局。 */
uint64_t win_size; /* 从本 TLB 页首开始的连续同语义长度。 */
uint8_t win_fetch; /* memory_access_fetch_t。 */
uint8_t win_page; /* memory_access_page_t。 */
bool win_redirect; /* 本次填充是否落在 TEB 或共享页。 */
```

## 原子访存

接管 TB 默认采用 `CF_PARALLEL`。TCG 按操作数宽度与字节序选择 helper，Windows 构建包含 64 位表项。PE32 的受管 `CMPXCHG16B` 也能调用 runtime 的完整 16 字节比较交换。 [默认编译标志](../../../../patches/unicorn/win-integration/qemu/include/exec/exec-all.h.patch) · [原子模板](../../../../patches/unicorn/win-integration/qemu/accel/tcg/atomic_template.h.patch) · [TCG helper 声明](../../../../patches/unicorn/win-integration/qemu/accel/tcg/tcg-runtime.h.patch) · [64 位表项声明](../../../../patches/unicorn/win-integration/qemu/include/tcg/tcg.h.patch) · [16 字节入口](../../../../patches/unicorn/win-integration/qemu/include/exec/cpu_ldst.h.patch) · [runtime 实际访问](../../L2-runtime/memory/atomic.md#原子-rmw)

`CMPXCHG` 使用原比较值和替换值执行一次比较交换（CAS），按实际观察值和比较结果交付 `old` 与 `new`。比较不匹配按本条指令正常完成。其余需根据旧值计算新值的原子读改写使用 CAS 循环，结果取自最终提交。仿真故障沿原 invalid hook 及系统投递，原生实际异常由 Windows/Wine 分派。

```mermaid
flowchart LR
    view[代码页写入前精确失效] --> read["READ hook<br/>stop 可取消提交，本次 CAS 重试沿同一访问事件"]
    read --> cas{普通对齐 R/W 直接页？}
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
| 提交后的回调 | hook 修改 CPU、同地址内存或请求 stop 时，原子操作已提交 | 不回滚、不重复提交；回调再次读内存可见其它线程新写入，不保证等于事件 new；hook 重入执行受 [runtime 执行入口约束](../../L2-runtime/execute.md#执行入口与宿主续行)限制 |
| READ_AFTER / WRITE 请求停止 | 先写回本条实际结果寄存器及惰性 flags，再于下一条前退出 | PC 默认指向下一条，从该处恢复不重复 RMW；hook 显式改 PC 且设置 quit_request 时保留改写 |
| 指令退休（retire） | 已提交操作连同结果寄存器和 flags 全部写回 | 读取既有 cpu_loop_exit_requested，响应 stop、timeout 及实际退出请求；有无 CODE hook 均相同，不通过 GETPC 回到已提交指令 |
| 普通 Uc / managed 非 RMW | 保持原 hook 时序 | 不采用本表的 RMW 专属时点 |

### 原子访存类型与 helper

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

```c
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
/* 本条指令借用 env/retaddr，按完整 128 位比较及替换，返回真实观察旧值；未匹配也是完成，不拆成两次 CAS。 */
Int128 uc_win_atomic_cmpxchg16(CPUArchState *env, target_ulong address,
                              Int128 compare, Int128 value, uintptr_t retaddr);
```
