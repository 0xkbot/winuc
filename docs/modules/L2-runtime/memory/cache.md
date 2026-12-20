# cache：代码变更与缓存同步

本页是[内存](memory.md)中 `cache.c` 及其 Unicorn 集成补丁 的完整契约。

对应目标实现：`src/backend/runtime/memory/cache.c`。实际变化由当前上下文发布；事件在所属Uc的HOST边界消费，登记与自有事件回收不切域。

## 缓存变更发布接口

```c
/* runtime.h：HOST/GUEST，调用方不持项目锁，且不在 VEH 回调中执行；按统一内部接口普通发布实际变更，不操作其它实例的缓存、不切域。 */
/* address/size 为实际完成或已尝试写入的范围；发布者只借用值，可短暂等待 cache 叶锁，分配失败沿 common。
 * 跨度页数超过 CACHE_RANGE_PAGE_LIMIT 时按全清事件发布，失效成本不随地址跨度增长。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
/* 发布明确全清：用于整进程指令缓存刷新请求与共享 section 的执行别名；
 * 最后消费者通过或注销后锁外回收事件，不等待其它Uc完成。 */
void runtime_cache_flush(void);
```

内存变更（Protect、分配、映射、release、解除映射、decommit）的失效统一由实际完成点调用 `runtime_cache_invalidate` 发布，规则见 [变更失效发布](memory.md#变更失效发布)；不另设区域版本。`runtime_cache_sync` 在所属 Uc 的 HOST 执行边界对事件范围失效相交 TB 与对应 TLB。

失效工作的成本只与已翻译 TB、TLB 项和登记 Uc 数相关，不随地址空间大小或未翻译页数量增长：范围事件的跨度受 `CACHE_RANGE_PAGE_LIMIT` 约束，超过时升级为全清事件；全清事件清除全部 TB 与 TLB。每个登记节点的待消费事件链受 `CACHE_PENDING_LIMIT` 约束，见[跨实例变更与所有权](#跨实例变更与所有权)。

## 缓存事件与登记内部声明

```c
/* runtime_int.h 内部常量：范围事件跨度超过该页数时按全清事件发布；登记节点未消费事件达到该节点数时折叠为 all。 */
enum { CACHE_RANGE_PAGE_LIMIT = 0x400, CACHE_PENDING_LIMIT = 64 };
/* runtime 内部事件；指针、范围及读者数固定为 64 位，整对象按 8 字节对齐。
 * 发布后范围不再修改，readers 在 cache 叶锁下消费。 */
typedef struct runtime_cache_event {
    _Alignas(8) struct runtime_cache_event * __ptr64 next; /* 发布者在叶锁内串链；消费/回收遍历，节点引用归零后锁外释放。 */
    uint64_t begin, end; /* 实际变更生产的半开区间；发布后只读，所属 Uc 同步消费。 */
    uint64_t readers; /* 发布时登记的实例数；sync/detach在cache锁内递减，归零后锁外释放。后建Uc没有旧TB，不引用旧事件。 */
    bool all; /* 全清事件置 true：覆盖共享 section 的执行别名，或范围超过页数上限升级；普通范围不合并不相交修改，只失效相交 TB。 */
} runtime_cache_event_t;
/* 缓存登记节点，记录在全局线程记录 runtime_thread_record_t.cache 字段中；HOST/GUEST 发布者共享访问，
 * 全部字段由同一 cache 叶锁保护。Uc 取自所属记录的 runtime_thread_uc（按记录布局反查），不另存副本。 */
typedef struct runtime_cache_registration {
    struct runtime_cache_registration * __ptr64 next; /* attach/detach 维护进程登记链，仅借用各线程记录。 */
    runtime_cache_event_t * __ptr64 pending; /* 发布者写首个待消费事件，所属 HOST 推进；detach 撤销引用。 */
} runtime_cache_registration_t;

/* 以下为 runtime_int.h 内部执行协作；所属 Uc 的 HOST 执行边界消费。
 * 无请求不变更缓存，不读取 guest。 */
/* uc 必须属于本承载线程，借用不转移所有权；仅锁内取事件，锁外失效相交 TB 与对应 TLB，不增加公开停止结果。 */
void runtime_cache_sync(uc_engine * __ptr64 uc);
```

```c
/* runtime_int.h 内部协作：uc 是本线程唯一 Uc，借用至关闭或线程回收；登记不转移所有权。 */
/* HOST 创建路径调用，可短暂取得 cache 叶锁；节点为全局线程记录的 cache 字段，不另分配登记对象。 */
void runtime_cache_attach(uc_engine * __ptr64 uc);
/* 摘除本线程节点并撤销 pending 引用，锁外释放已无人引用的事件。 */
/* 本线程 HOST/GUEST 关闭或线程回收路径调用，无调用方锁、非 VEH。
 * 只修改唯一登记节点和事件引用，不操作 TB/TLB、不执行 Uc、不切上下文；
 * 撤销引用后才允许释放 Uc；停止与公开执行返回不注销。 */
void runtime_cache_detach(void);
```

## 缓存同步控制流

```mermaid
flowchart TD
    CHANGE["HOST/GUEST：实际写入或内存变更"] --> PUB["cache_publish：锁外分配事件，锁内发布范围与引用"]
    PUB --> RETURN["释放叶锁，当前调用返回"]
    EDGE["所属Uc的HOST执行边界"] --> SYNC["runtime_cache_sync：锁内取事件并推进游标"]
    SYNC --> APPLY["锁外处理TB/TLB失效并回收已消费事件"]
    CLOSE["本线程当前端关闭或线程回收"] --> DETACH["runtime_cache_detach：摘登记、撤销引用，锁外释放事件"]
```

本文件只处理实际变化事件及既有Uc缓存操作。仿真store的SMC接线、hook返回及执行跳转由 [UC集成补丁](../execute.md#unicorn-集成补丁)实现；发布者不直接操作另一个正在运行的Uc，也不为发布或注销而切上下文。

## 代码一致性

本节定义接管实例的变更驱动失效；普通 Uc 保留原有缓存行为。

Unicorn 原有的 SMC 检测依赖引擎私有 RAM 块与 `MemoryRegion`，接管实例没有这些结构，不能复用该路径。接管实例改为在真实写入地址上复用 Unicorn 精确 SMC 失效流程，并以原 `PageDesc` 页成员关系判定页面是否仍有翻译块；页键直接取完整 guest 地址，Windows 构建的 RAM 偏移、翻译块页键及后端内部指针统一为 64 位，不经宿主 `uintptr_t` 收窄，见[动态代码与指令缓存](../../../windows/memory.md#动态代码与指令缓存)。

| 时点 | 动作 |
|---|---|
| 生成翻译块 | 沿原 `PageDesc` 链登记块覆盖的页，并清除本实例该页 TLB 写入口 |
| 填 TLB | `PageDesc.first_tb` 非空时写入口带 `TLB_NOTDIRTY` |
| `notdirty_write` | 接管实例不查 `memory_mapping`，以实际写入地址和长度调用原精确 SMC 失效流程；该页已无翻译块时写入口恢复直通 |

普通 store 与原子写均使用原 UC 的精确 SMC 失效和当前 TB 退出路径。无 TB 的数据页不因普通写入建立代码记录，也不发布全局失效事件。TB、页成员和失效链仍归 UC；不保存用于执行前比较的源字节副本，不另存代码页镜像或给所有 store 发布全局代码代次。普通 `uc_open` 实例仍走原路径。

| 实际变更 | 缓存动作与完成边界 |
|---|---|
| 本实例仿真 store / 原子写 | 写入路径按实际地址与长度失效相交 TB，并解除直链；再次执行才重译 |
| `uc_mem_write` / `uc_vmem_write` | 写入区段在返回前失效相交 TB；复制可能部分完成时也失效本次尝试区段，不谎报精确完成量、不回滚字节；原生指令缓存刷新失败不撤销已经发生的 TB 失效 |
| Protect、decommit、release、解除映射及同址重新映射 | 在系统实际完成的范围发布失效，同时刷新必要 TLB；未完成部分不作为成功变更发布 |
| 本进程 `FlushInstructionCache` / `NtFlushInstructionCache` 成功 | 系统原调用照常完成，再发布翻译失效；整进程请求（`lpBaseAddress == NULL`）或请求范围涉及 section 映射（`MEM_IMAGE` / `MEM_MAPPED`，存在同一 section 的执行别名）时发布全清事件，其余私有内存按请求范围发布范围事件；handler 侧的发布时序见[指令缓存同步](../handler/memory_hook.md#指令缓存同步) |
| 原 UC 显式范围失效或全部清除 | 保留原接口与语义；范围失效直接消费接管实例的真实 guest 页键，不先读取已改权或解除映射的代码 |

原生代码修改沿 Windows 的[动态代码与指令缓存](../../../windows/memory.md#动态代码与指令缓存)契约完成同步。后端把系统指令缓存刷新适配到 UC 翻译失效；普通 API 返回和正常 callback 本身不是写入证据，不触发全量代码核对。没有写入通知、保护/映射变化或指令缓存刷新事件的原生裸写，不额外承诺在下一 TB 自动发现；不为它保留轮询，也不新增样本拒绝或错误分支。

### 跨实例变更与所有权

系统页面与内存字节由 Windows 持有，TB/TLB 仍各归所属 Uc。实际脚本写入、内存变更及本进程指令缓存刷新向接管实例发布失效请求；接收者在自己的 HOST 执行边界消费，再操作自身 UC 缓存。写者不直接操作另一个正在运行的 Uc，不挂起样本线程。发布者可在 HOST 或 GUEST 的实际调用帧直接发布；GUEST 不为发布或立即消费事件切回 HOST，所属 Uc 在真实回到原 HOST 执行边界后再消费。公开 UC 写入等原本已在 HOST 的动作仍按原完成契约同步。

| 通知时点 | 实际动作 | 同步与生命周期 |
|---|---|---|
| 本线程唯一 Uc 创建、CPU attach 完成 | runtime_cache_attach 登记本线程记录的 cache 字段 | 登记覆盖该 Uc 生命周期，每线程一个节点 |
| 发布实际变更 | 遍历已登记 Uc，向其它线程正在执行的 Uc 发原 UC 异步退出请求 | 发布、摘取、移除由同一叶锁保护；执行状态沿用 UC，不复制活动标记或线程号 |
| HOST 消费边界 | hook 返回、原生交接和执行边界摘取请求，释放锁后才失效 TB/TLB | 只结束内层后继续原公开调用；不设置用户停止、不重置 count/timeout、不清除其它退出来源 |
| 公开停止与返回 | 未消费请求保留到下次执行 | 保留原登记节点，不因本次执行调用结束而更换通知目标 |
| 线程回收 / 实例释放 | 在本线程当前 HOST/GUEST 调用帧移除登记，撤销尚未消费引用 | 只操作元数据并在锁外释放自有事件，不执行将被回收的 Uc；允许真实线程退出放弃执行 C 帧 |

每个登记节点的待消费事件链以 `CACHE_PENDING_LIMIT` 个节点为限。发布使某节点未消费事件达到上限时，发布者以 `all` 事件取代本次范围事件，并在同一叶锁内把该节点的待消费起点设为该 `all` 事件、撤销该节点对先前待消费事件的引用；折叠只改变该节点自身，不改变其它节点的消费进度。消费该 `all` 事件清除全部 TB 与 TLB，覆盖被折叠的范围事件。

`struct runtime_cache_event`、`struct runtime_cache_registration` 的类型定义见[缓存事件与登记内部声明](#缓存事件与登记内部声明)；唯一事件链和登记存储由 `src/backend/runtime/memory/cache.c` 持有。

```c
/* 登记链头；节点是各线程全局线程记录的 cache 字段（runtime_thread_record_t.cache）。
 * Uc 创建时登记，停止保留，关闭/线程回收摘链后可复用。 */
static runtime_cache_registration_t * __ptr64 cache_registrations;
/* cache叶锁保护的登记链，只借用各线程全局线程记录的 cache 字段；线程退出前必须摘链。 */

### 实例缓存登记接口

本线程唯一 Uc 创建、CPU attach 完成后由 HOST 创建路径登记全局线程记录的 cache 字段，关闭 Uc 释放 CPU 前摘除；线程回收在本线程当前 HOST/GUEST 帧直接摘除同一节点。注销只处理登记、pending 引用和自有事件，不操作 TB/TLB、不切换上下文。登记有效期覆盖停止与继续，不另设通知线程登记接口。调用时无项目锁、非 VEH；内部叶锁仅保护登记、游标和通知元数据，摘下的事件在锁外释放，不在持锁期运行 Uc。

```mermaid
flowchart LR
    CREATE["HOST：本线程唯一 Uc 创建<br/>CPU attach 完成"] --> ATTACH["runtime_cache_attach(uc)<br/>cache 锁内登记记录 cache 字段"]
    ATTACH --> LIVE["停止 / 继续均保留登记<br/>发布与消费使用原事件协议"]
    LIVE --> CLOSE["Uc 关闭 / 线程回收"]
    CLOSE --> DETACH["本线程当前 HOST/GUEST：runtime_cache_detach()<br/>锁内摘链、撤销 pending 引用"]
    DETACH --> FREE["锁外释放已无人引用事件<br/>随后才释放 Uc 或结束线程"]
```

登记节点由所属 HOST 创建路径建立，由本线程当前 HOST/GUEST 关闭或回收路径摘除；HOST/GUEST 发布者在 cache 叶锁内遍历同一登记链并更新 pending，不复制节点。GUEST 经 `common_thread_tls()->record` 取得同一记录中的节点；TB/TLB 操作仍仅在所属 Uc 的 HOST 消费边界执行，见[线程记录](../thread.md#线程身份索引)。

### 缓存事件的内部声明

在cache叶锁内串链与摘链，锁外分配释放；不读取guest字节。

```c
/* 调用方持 cache 独占叶锁；摘下已无读者的事件前缀，返回待释放链所有权，不在锁内释放。 */
static runtime_cache_event_t * __ptr64 cache_retire(void);
/* 调用方已释放 cache 锁；消费摘下链并逐节点 common_free，返回后原链不可再用。 */
static void cache_events_free(runtime_cache_event_t * __ptr64 events);
/* HOST/GUEST，调用方无项目锁、非VEH；begin/end/all来自实际变更。
 * 跨度页数超过 CACHE_RANGE_PAGE_LIMIT 或某登记节点未消费事件达到 CACHE_PENDING_LIMIT 时按 all 发布；
 * 锁外分配事件，叶锁内串链、设置各登记节点pending并请求其它执行中Uc退出内层；折叠只推进该节点起点并撤销其旧引用；
 * 不直接操作其它Uc缓存。分配实际失败沿common处理，不撤销已完成的Windows变更。 */
static void cache_publish(uint64_t begin, uint64_t end, bool all);
```

## 代码页消费者的集成声明

此查询由实际访存写入与失效路径消费，读取引擎已有代码页成员关系，不建立独立代码页登记或字节镜像；线程与锁沿本章实际调用边界。

```c
/* uc 仅本次借用，page 为引擎实际页键；查询既有 PageDesc 成员，不分配、等待或建立页面记录。 */
bool uc_win_page_has_code(struct uc_struct *uc, uint64_t page);
```

## 页面与执行边界

Windows 提交、R/W、guard 与 region 逻辑 X 在原 UC 的 TLB 填充及实际访存故障路径消费。变更完成点使相关 TLB/TB 失效；不能只清 TLB 而继续复用已撤销资格的 TB。清除 TB 和解除直链使用已有 `PageDesc` 与 UC 失效流程，不在失效时重新读代码或查询权限。

接管实例的页键与失效范围保持完整 64 位宽度。范围迭代以本次实际处理的区间末端推进并在请求末端结束；最高地址页不能因页边界加法回绕到零后继续扫描整个地址空间。范围事件的跨度受 `CACHE_RANGE_PAGE_LIMIT` 约束，超过时按全清事件发布；失效成本不随地址跨度或地址空间大小增长。UC 内部缓存请求产生的范围也遵循同一失效契约，不作为样本参数拒绝。

接管实例的下一条指令起于另一页时结束本块；跨页的单条指令仍属本块，其两页保留实际取指语义。HOST 不为代码比较提前触碰页面，不消费 guest 的一次性 guard；guard、栈增长和不可访问故障继续走正常 GUEST 访问及 Windows 异常路径。

| 执行位置 / 动作 | 顺序与禁止事项 |
|---|---|
| 下一块查找或翻译前 | 先消费 until、已用尽的 count；本块指令上限受剩余 count 限制 |
| 直链入口 | 同样先消费停止与剩余预算 |
| 已停止 | 不探测下一指令页面，不触发其 guard 或访存异常 |
| CODE / BLOCK / 提交前 MEM 中修改 | 写入、改权、显式清缓存走同一变更路径 |
| hook 返回 | 消费实际失效；必要时退出旧 JIT 重取指，不再次查询页面或比较字节 |
| 原生指针修改代码 | 脚本调用 Windows 指令缓存刷新或 UC 原有缓存清除接口；不以旧指令长度或字节副本证明仍可执行 |
| 内部失效重试 | 沿既有计数器处理尚未完成指令 |

相同保护且代码未变不触发反复重译。实际停止、原生转移及故障先于内部重试消费；内部重试不返回脚本，不重建公开执行层、不重置 count／timeout，也不暂停和恢复样本线程。普通 Uc 保留既有 inline 优化。

**当前指令退出边界**：在 callback 调用栈中，通过 UC 既有的 TB 定位信息与 `tb_flush_count` 判断当前 TB 是否仍然有效；整体 flush 后不再从已撤销的索引查询当前 TB，直接退出旧执行并重取指。内部重试不重复消耗尚未完成指令的 count，BLOCK 前尚未计数与 CODE／提交前 MEM 已计数的时点分别处理；已完成结果写回的指令和已提交的原子操作不回退。

显式 PC 写入的 `skip_sync_pc_on_exit` 仅覆盖这一次退出，内部继续前结束其有效期，后续故障恢复实际现场。复用既有计数器、退出标记和 timer，不新增全局计数、控制模型或 hook 收尾协议。TB 缓冲区耗尽时仍通过原 UC 执行请求的既有退出分支返回 runtime 内部循环，再继续执行，不把它当作公开调用完成。

```c
/* hook 调用点直接读取原 uc_struct.tb_flush_count，不另包计数器读取接口。 */
/* flush_count 为 callback 前代次；counted 为本条未完成指令已经过 count hook。 */
/* 所属 HOST hook 返回边界；uc/jit_return 为当前执行输入，无项目锁，不取得对象；必要时退出旧 JIT 重取指。 */
void uc_win_hook_return(uc_engine * __ptr64 uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);
```

执行准备保留真实访存与停机语义：Unicorn 集成补丁保证写 hook 请求停止后不继续 store、实际访问失败立即退出；执行入口与访存使用同一份后端接口。
