# cache：代码变更与缓存同步

`cache.c` 将实际内存变更交付各登记 Uc，所属 HOST 消费事件并使翻译失效。本页也定义 Unicorn 集成补丁对现有代码页和执行边界的消费。 [内存变更完成点](memory.md#变更失效发布)

## 缓存变更发布接口

```c
/* cache.h：HOST/GUEST，调用方不持项目锁，且不在 VEH 回调中执行；按统一内部接口普通发布实际变更，不操作其它实例的缓存、不切域。 */
/* address/size 为实际完成或已尝试写入的范围；发布者只借用值，可短暂等待 cache 叶锁，分配失败沿 common。
 * 跨度页数超过 CACHE_RANGE_PAGE_LIMIT 时按全清事件发布，失效成本不随地址跨度增长。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
/* 整进程刷新或共享 section 执行别名使用明确全清；不等待其它 Uc。 */
void runtime_cache_flush(void);
```

## 缓存事件与登记内部声明

```c
/* cache.h：cache 发布与 Unicorn 内部缓存请求共用相同页数阈值，超过时全清。 */
enum { CACHE_RANGE_PAGE_LIMIT = 0x400 };
/* cache.c 文件私有常量：登记节点未消费事件达到上限时折叠为该 Uc 的全清请求。 */
enum { CACHE_PENDING_LIMIT = 64 };
/* 向登记的 Uc 发布的一次缓存失效。 */
typedef struct runtime_cache_event {
    struct runtime_cache_event * next; /* 事件链的下一项，在缓存叶锁内串接。 */
    uint64_t begin, end; /* 发布后只读的变更半开区间。 */
    uint64_t readers; /* 尚未归还的 Uc 引用数，含正在消费的引用，由缓存叶锁保护。 */
    bool all; /* 为 true 时失效全部 TB 和 TLB。 */
} runtime_cache_event_t;
/* 将线程的 Uc 接入缓存失效发布链。 */
typedef struct runtime_cache_registration {
    struct runtime_cache_registration * next; /* 在缓存叶锁内维护的下一条借用节点。 */
    _Atomic(struct runtime_cache_event *) pending; /* 待消费链首或本 Uc 全清标记，NULL 表示无请求。 */
} runtime_cache_registration_t;

/* cache.h：uc 必须属于本承载线程；无请求不变更缓存。 */
void runtime_cache_sync(uc_engine * uc);
```

```c
/* HOST 创建路径从本线程记录登记唯一 Uc，可短暂等待 cache 叶锁。 */
void runtime_cache_attach(void);
/* 本线程 HOST/GUEST 关闭或回收路径调用，无调用方锁、非 VEH；
 * 撤销引用后才允许释放 Uc；不操作 TB/TLB 或执行 Uc。 */
void runtime_cache_detach(void);
```

## 缓存同步控制流

```mermaid
flowchart TD
    CHANGE["HOST/GUEST 实际写入或内存变更"] --> ALLOC["cache_publish：锁外分配事件"]
    ALLOC --> PUB["cache 叶锁内发布<br/>各登记节点领取事件或折叠为本 Uc 全清<br/>向其它执行中 Uc 请求内层退出"]
    PUB --> RETURN["锁内摘下无引用事件前缀<br/>释放叶锁后回收存储并返回"]
    EDGE["所属 Uc HOST 到达同步点"] --> PENDING{"acquire 读取 pending"}
    PUB -.-> PENDING
    PENDING -->|空| DONE
    PENDING -->|有请求| SYNC["runtime_cache_sync<br/>锁内取走并清空节点的请求"]
    SYNC -->|本 Uc 全清标记| FLUSH["锁外全清本 Uc 的 TB / TLB 一次"]
    SYNC -->|事件链| APPLY["锁外消费 TB 失效：有全清则整批全清一次<br/>否则按范围应用，最后全清 TLB 一次"]
    APPLY --> DROP["重新取得 cache 锁，撤销消费引用"]
    DROP --> RETIRE["cache_retire：锁内摘下无引用事件前缀"]
    RETIRE --> FREE["cache_events_free：锁外释放摘下链"]
    FREE --> DONE["返回所属 HOST 调用点"]
    FLUSH --> DONE
```

`runtime_cache_sync` 在 HOST 的内层入场、hook 返回等同步点执行。GUEST 发布后沿真实调用链返回 HOST 才消费，公开 UC 写入在返回前同步本 Uc。发布者向其它执行中的 Uc 请求内层退出，由各自 HOST 操作翻译缓存。 [UC 集成补丁](../execute.md#unicorn-集成补丁)

## 代码一致性

本节定义接管实例的变更驱动失效；普通 Uc 保留原有缓存行为。

接管实例在实际写入地址上复用 Unicorn 的精确 SMC 失效流程，`PageDesc` 提供代码页成员关系。Windows 构建的 RAM 偏移和 TB 页键保留完整 GUEST 地址，后端对象与链指针使用承载 ABI 宽度。 [动态代码与指令缓存](../../../windows/memory.md#动态代码与指令缓存)

| 时点 | 动作 |
|---|---|
| 生成翻译块 | 沿原 `PageDesc` 链登记块覆盖的页，并清除本实例该页 TLB 写入口 |
| 填 TLB | `PageDesc.first_tb` 非空时写入口带 `TLB_NOTDIRTY` |
| `notdirty_write` | 接管实例不查 `memory_mapping`，以实际写入地址和长度调用原精确 SMC 失效流程；该页已无翻译块时写入口恢复直通 |

普通 store 与原子写沿 UC 的精确失效及当前 TB 退出路径。UC 持有 TB、页成员及失效链，数据页没有 TB 时直接写入。

| 实际变更 | 缓存动作与完成边界 |
|---|---|
| 本实例仿真 store / 原子写 | 写入路径按实际地址与长度失效相交 TB，并解除直链；再次执行才重译 |
| `uc_mem_write` / `uc_vmem_write` | 写入区段在返回前失效相交 TB；复制可能部分完成时也失效本次尝试区段，不谎报精确完成量、不回滚字节；原生指令缓存刷新失败不撤销已经发生的 TB 失效 |
| 受监控的 GUEST 本进程 `FlushInstructionCache` / `NtFlushInstructionCache` 成功 | 整进程请求（`lpBaseAddress == NULL`）或涉及 section 执行别名（`MEM_IMAGE` / `MEM_MAPPED`）时发布全清，其余私有内存按请求范围发布。 [指令缓存同步](../handler/memory_hook.md#指令缓存同步) |
| 原 UC 显式范围失效或全部清除 | 保留原接口与语义；范围失效直接消费接管实例的真实 guest 页键，不先读取已改权或解除映射的代码 |

原生取指遵守 Windows 的[动态代码与指令缓存](../../../windows/memory.md#动态代码与指令缓存)契约。HOST 脚本通过原生指针修改后续要仿真的代码时，使用 `uc.ctl_remove_cache` 或 `uc.ctl_flush_tb` 使 Unicorn 重新翻译。HOST 直接调用 Windows 刷新只同步系统指令缓存。GUEST 命中受监控的刷新入口时，handler 发布 Unicorn 翻译失效。仅发生指针写入时，已存在的 TB 仍可被复用。

### 跨实例变更与所有权

```mermaid
flowchart LR
    CREATE["HOST 完成 Uc 创建与 CPU attach"] --> ATTACH["runtime_cache_attach<br/>叶锁内登记线程记录的 cache 字段"]
    ATTACH --> INDEX["cache_registrations 借用线程记录内的节点<br/>停止与返回期间保留登记"]
    INDEX -.->|pending 引用| EVENTS["cache.c 持有事件链<br/>发布范围只读，引用数由叶锁保护"]
    INDEX -.->|本 Uc 全清标记由所属 HOST 消费| UC
    EVENTS -->|所属 HOST 消费| UC["各 Uc 自有 TB / TLB"]
    INDEX -->|关闭或回收| DETACH["runtime_cache_detach<br/>叶锁内摘登记、撤销 pending 引用或全清标记"]
    DETACH --> END["锁外回收退役存储<br/>随后释放 Uc 或结束线程"]
    EVENTS -->|最后引用消费、折叠或注销| FREE["锁内摘链，锁外释放"]
```

登记节点积压达到 `CACHE_PENDING_LIMIT` 时，发布者撤销该节点的待消费引用，将 `pending` 改为本 Uc 全清标记。此标记覆盖 HOST 取走前发布的变更。其它节点继续领取原事件，显式全清和跨度过大的范围使用共享事件的 `all` 字段。

HOST 取走事件链首尾后，引用保留到实际消费结束，新变更进入下一批。HOST 读到空后有其它线程发布时，发布者仍向执行中的该 Uc 请求退出。

PE32 的 AMD64 NT handler 在系统调用实际完成后，通过固定入口向 PE32 缓存所有者交付完整失效范围或全清请求。 [内存 handler](../handler/memory_hook.md#指令缓存同步)

```c
/* cache.c 文件私有；cache 叶锁保护登记链。 */
static runtime_cache_registration_t * cache_registrations;
```

### 实例缓存登记接口

`runtime_cache_attach` 和 `runtime_cache_detach` 经 `common_thread_tls()->record` 定位节点，调用方无项目锁且在 VEH 外。cache 叶锁保护登记链、待消费请求及事件引用，TB/TLB 操作在锁外执行。 [登记期限与所有权](#跨实例变更与所有权) · [线程记录](../thread.md#线程身份索引)

### 缓存事件的内部声明

```c
/* 调用方持 cache 独占叶锁；摘下已无读者的事件前缀，返回待释放链所有权，不在锁内释放。 */
static runtime_cache_event_t * cache_retire(void);
/* 调用方已释放 cache 锁；消费 events 链的所有权。 */
static void cache_events_free(runtime_cache_event_t * events);
/* HOST/GUEST，调用方无项目锁、非VEH；begin/end/all来自实际变更。
 * 跨度页数超过 CACHE_RANGE_PAGE_LIMIT 时按 all 发布；登记节点积压达到 CACHE_PENDING_LIMIT 时
 * 撤销该节点引用并记录局部全清。分配失败沿 common。 */
static void cache_publish(uint64_t begin, uint64_t end, bool all);
```

## 代码页消费者的集成声明

此查询由实际访存写入与失效路径消费，读取引擎已有代码页成员关系，不建立独立代码页登记或字节镜像；线程与锁沿本章实际调用边界。

```c
/* page 为引擎实际页键，查询既有 PageDesc 成员。 */
bool uc_win_page_has_code(struct uc_struct *uc, uint64_t page);
```

## 页面与执行边界

Windows 提交、R/W、guard 与 region 逻辑 X 由 memory_access_query 按连续区间交付，在原 UC 的页级 TLB 填充及实际访存路径消费。CPUIOTLBEntry 的 win_size、win_fetch 和 win_page 只交付本次填充结果；代码页成员及 watchpoint 仍按页消费。慢路径写入在每个实际覆盖页入口取一次代码成员，命中时按实际重叠字节执行精确失效。失效范围由已有 `PageDesc` 与 UC 失效流程消费，撤销相交 TB 及直链。下次访问按实际页面状态重新填充 TLB。

范围迭代以本次实际处理的区间末端推进，到达请求末端即结束，含最高地址页时以完整宽度处理边界。范围超过 `CACHE_RANGE_PAGE_LIMIT` 或其末端回绕时发布全清，失效成本取决于已翻译 TB、TLB 项及登记 Uc。UC 内部的范围失效请求沿同一契约。

接管实例的下一条指令起于另一页时结束本块。跨页的单条指令仍属本块，两页沿[实际取指语义](access.md#页面语义)消费，guard 由 GUEST 实际访问触发。

### 倒数循环的双块匹配

候选形态、译码所得操作数和分支目标由各自的 TB 持有，随翻译发布。头块进入执行时，从已填入的 CPU 跳转缓存按目标 PC、CS 基址、翻译标志和 TB 有效性借用另一块，只在本次入口使用匹配结果。缓存未命中、模式不符或回边不符时继续执行原指令，按原路径查找和取指。

写入、改权、取消映射及显式清缓存沿现有页成员关系撤销相交 TB、跳转缓存项和直链。任一块撤销后，下次运行只有按原路径取得相应翻译，才可再次匹配。跨实例发布沿所属 Uc 已有的执行退出及缓存消费边界处理。合并的寄存器写入和停止条件见[寄存器倒数循环](../execute.md#寄存器倒数循环)。

### 仿真停止与重新翻译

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

| 执行位置 / 动作 | 顺序与禁止事项 |
|---|---|
| 下一块查找或翻译前 | 先消费 until、已用尽的 count；本块指令上限受剩余 count 限制 |
| 直链入口 | 由 `win_tb_entry` 一次消费停止、剩余预算和异步退出；有 BLOCK 回调时，其返回是新的退出请求消费点 |
| 已停止 | 不探测下一指令页面，不触发其 guard 或访存异常 |
| CODE / BLOCK / 提交前 MEM 中修改 | 写入、改权、显式清缓存走同一变更路径 |
| hook 返回 | 消费实际失效；必要时退出旧 JIT 重取指，不再次查询页面或比较字节 |
| 内部失效重试 | 沿既有计数器处理尚未完成指令 |

相同保护且代码未变不触发反复重译。实际停止、原生转移及故障先于内部重试消费；内部重试不返回脚本，不重建公开执行层、不重置 count／timeout，也不暂停和恢复样本线程。普通 Uc 保留既有 inline 优化。

**当前指令退出边界**：x86 接管的 CODE 和 BLOCK 回调由生成点借用当前 TB，MEM 回调从实际 JIT 返回地址定位。每个回调返回都消费缓存变更及已请求的停止，再以回调前的 `tb_flush_count` 确认 TB 存储仍有效；局部失效由当前 TB 的 `CF_INVALID` 表达。CODE、BLOCK 和提交前 MEM 撤销当前指令后立即结束旧事件分派并退出重取指，后续回调取得实际重译后的指令。内部重试按 BLOCK 尚未计数、CODE／提交前 MEM 已计数的时点只退回一次计数。

READ_AFTER 和原子提交后回调已经消费真实访存。此时失效只请求在本条指令完成结果、标志和实际续行位置后退出，不能从访存 helper 回退或重放读取，也不退回指令计数。顺序续行和控制转移沿各自已有指令出口消费请求；hook 显式写入 PC 时保留该目标。整块 flush 后不再借用旧 TB 或其查找地址。

接管实例的成功访存不再使用普通 UC 紧接 load/store 的指令内退出点；实际访存失败和读写前取消仍在访存 helper 内立即退出。译码器为含访存或指令 helper 调用的顺序指令生成提交后出口，间接跳转及 RET 在安装实际目标前消费同一请求。同条指令后续访存借用已有的退出请求，完成既已开始的指令，不新增跨指令阶段字段。

指令前 hook 写入 PC、装载代码段或恢复改变取指位置与译码条件的 CPU 快照时，复用 `quit_request` 退出当前块。快照恢复依据 Unicorn 的线性 PC、CS 基址和翻译标志确定是否需要重新取指。该请求与块失效同时发生时，未执行的指令只退回一次计数。后续从已安装的 PC 和段缓存继续，`skip_sync_pc_on_exit` 仅覆盖这一次退出，内部继续前结束其有效期。复用既有计数器、退出标记和 timer，不新增全局计数、控制模型或 hook 收尾协议。TB 缓冲区耗尽时仍通过原 UC 执行请求的既有退出分支返回 runtime 内部循环，再继续执行，不把它当作公开调用完成。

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

执行准备保留真实访存与停机语义：Unicorn 集成补丁保证写 hook 请求停止后不继续 store、实际访问失败立即退出；执行入口与访存使用同一份后端接口。
