# cache.c：代码变更发布与所属HOST缓存同步

对应目标实现：[src/backend/runtime/memory/cache.c](../../../../src/backend/runtime/memory/cache.c)。实际变化由当前上下文发布；事件在所属Uc的HOST边界消费，登记与自有事件回收不切域。

## 类型与接口

### 缓存变更发布接口

```c
/* runtime.h：HOST/GUEST，调用方不持项目锁，且不在 VEH 回调中执行；按统一内部接口普通发布实际变更，不操作其它实例的缓存、不切域。 */
/* address/size 为实际完成或已尝试写入的范围；发布者只借用值，可短暂等待 cache 叶锁，分配失败沿 common。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
/* 发布明确全清以覆盖共享section的执行别名；最后消费者通过或注销后锁外回收事件，不等待其它Uc完成。 */
void runtime_cache_flush(void);
```

### 缓存事件与登记内部声明

```c
/* runtime 内部事件；指针、范围及读者数固定为 64 位，整对象按 8 字节对齐。
 * 发布后范围不再修改，readers 在 cache 叶锁下消费。 */
typedef struct runtime_cache_event {
    _Alignas(8) struct runtime_cache_event * __ptr64 next; /* 发布者在叶锁内串链；消费/回收遍历，节点引用归零后锁外释放。 */
    uint64_t begin, end; /* 实际变更生产的半开区间；发布后只读，所属 Uc 同步消费。 */
    uint64_t readers; /* 发布时登记的实例数；sync/detach在cache锁内递减，归零后锁外释放。后建Uc没有旧TB，不引用旧事件。 */
    bool all; /* 仅明确全清事件置true，用于覆盖共享section的执行别名；普通范围不合并不相交修改，只失效相交TB。 */
} runtime_cache_event_t;
/* HOST TLS 唯一持有的登记节点；HOST/GUEST 发布者共享访问，全部字段由同一 cache 叶锁保护。 */
typedef struct runtime_cache_registration {
    _Alignas(8) uc_engine * __ptr64 uc; /* attach 借用本线程唯一 Uc，发布者请求退出、sync 消费；detach 后不再借用。 */
    struct runtime_cache_registration * __ptr64 next; /* attach/detach 维护进程登记链，仅借用 TLS 节点。 */
    runtime_cache_event_t * __ptr64 pending; /* 发布者写首个待消费事件，所属 HOST 推进；detach 撤销引用。 */
} runtime_cache_registration_t;

/* 以下为 runtime_int.h 内部执行协作；所属 Uc 的 HOST 执行边界消费。
 * 无请求不变更缓存，不读取 guest。 */
/* uc 必须属于本承载线程，借用不转移所有权；仅锁内取事件，锁外操作 TB/TLB，不增加公开停止结果。 */
void runtime_cache_sync(uc_engine * __ptr64 uc);
```


```c
/* runtime_int.h 内部协作：uc 是本线程唯一 Uc，借用至关闭或线程回收；登记不转移所有权。 */
/* HOST 创建路径调用，可短暂取得 cache 叶锁；节点由本线程 TLS 持有，不另分配登记对象。 */
void runtime_cache_attach(uc_engine * __ptr64 uc);
/* 摘除本线程节点并撤销 pending 引用，锁外释放已无人引用的事件。 */
/* 本线程 HOST/GUEST 关闭或线程回收路径调用，无调用方锁、非 VEH。
 * 只修改唯一登记节点和事件引用，不操作 TB/TLB、不执行 Uc、不切上下文；
 * 撤销引用后才允许释放 Uc；停止与公开执行返回不注销。 */
void runtime_cache_detach(void);
```

## 声明、实现与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

## 函数控制流交接图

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

**本实例的仿真写入**：Unicorn 原有的 SMC 检测依赖引擎私有 RAM。建立 TLB 项时，它按 RAM 块脏页位图（`cpu_physical_memory_is_clean`）给写入口加上 `TLB_NOTDIRTY`。随后，慢路径 `notdirty_write` 经 `uc->memory_mapping` 查到所在 `MemoryRegion`，只有该区域带 `UC_PROT_EXEC` 才失效翻译块（2.1.4 `qemu/accel/tcg/cputlb.c`）。接管实例没有 RAM 块与 `MemoryRegion`，因此不能使用这条路径。

接管实例复用 Unicorn 的 `PageDesc.first_tb` 判定页面是否仍有翻译块。翻译块的页键直接取完整 guest 地址。Windows 构建的 RAM 偏移、翻译块页键及后端内部指针使用统一的 64 位表示，不经宿主 `uintptr_t` 收窄；页描述表覆盖 `TARGET_PHYS_ADDR_SPACE_BITS`，x86-64 目标为 52 位，不因 PE32 HOST 收窄。普通 Uc 的 RAM 偏移仍定位引擎分配的 RAM，接管实例的页键则定位真实 guest 地址，两者共用原有稀疏页树与失效流程。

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
| 本进程 `FlushInstructionCache` / `NtFlushInstructionCache` 成功 | 系统原调用照常完成，再发布翻译失效；为覆盖同底层内存的不同执行别名，这个低频事件可清除各接管实例的全部 TB |
| 原 UC 显式范围失效或全部清除 | 保留原接口与语义；范围失效直接消费接管实例的真实 guest 页键，不先读取已改权或解除映射的代码 |

原生代码修改沿 Windows 的[动态代码与指令缓存](../../../windows.md#动态代码与指令缓存)契约完成同步。后端把系统指令缓存刷新适配到 UC 翻译失效；普通 API 返回和正常 callback 本身不是写入证据，不触发全量代码核对。没有写入通知、保护/映射变化或指令缓存刷新事件的原生裸写，不额外承诺在下一 TB 自动发现；不为它保留轮询，也不新增样本拒绝或错误分支。

### 跨实例变更与所有权

系统页面与内存字节由 Windows 持有，TB/TLB 仍各归所属 Uc。实际脚本写入、内存变更及本进程指令缓存刷新向接管实例发布失效请求；接收者在自己的 HOST 执行边界消费，再操作自身 UC 缓存。写者不直接操作另一个正在运行的 Uc，不挂起样本线程。发布者可在 HOST 或 GUEST 的实际调用帧直接发布；GUEST 不为发布或立即消费事件切回 HOST，所属 Uc 在真实回到原 HOST 执行边界后再消费。公开 UC 写入等原本已在 HOST 的动作仍按原完成契约同步。

| 通知时点 | 实际动作 | 同步与生命周期 |
|---|---|---|
| 本线程唯一 Uc 创建、CPU attach 完成 | runtime_cache_attach 登记本线程 TLS 节点及 Uc 借用指针 | 登记覆盖该 Uc 生命周期，每线程一个节点 |
| 发布实际变更 | 遍历已登记 Uc，向其它线程正在执行的 Uc 发原 UC 异步退出请求 | 发布、摘取、移除由同一叶锁保护；执行状态沿用 UC，不复制活动标记或线程号 |
| HOST 消费边界 | hook 返回、原生交接和执行边界摘取请求，释放锁后才失效 TB/TLB | 只结束内层后继续原公开调用；不设置用户停止、不重置 count/timeout、不清除其它退出来源 |
| 公开停止与返回 | 未消费请求保留到下次执行 | 保留原登记节点，不因本次执行调用结束而更换通知目标 |
| 线程回收 / 实例释放 | 在本线程当前 HOST/GUEST 调用帧移除登记，撤销尚未消费引用 | 只操作元数据并在锁外释放自有事件，不执行将被回收的 Uc；允许真实线程退出放弃执行 C 帧 |


**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h)（`struct runtime_cache_event`、`struct runtime_cache_registration`）；唯一事件链和登记存储由 [cache.c](../../../../src/backend/runtime/memory/cache.c) 持有。

```c
/* 本模块HOST TLS唯一节点；Uc创建时登记，停止保留，关闭/线程回收摘链后可复用。 */
static __declspec(thread) runtime_cache_registration_t cache_thread_registration;
/* cache叶锁保护的登记链，只借用各线程TLS节点；线程退出前必须摘链。 */
static runtime_cache_registration_t * __ptr64 cache_registrations;
```


### 实例缓存登记接口

本线程唯一 Uc 创建、CPU attach 完成后由 HOST 创建路径登记 HOST 后端 TLS 节点，关闭 Uc 释放 CPU 前摘除；线程回收在本线程当前 HOST/GUEST 帧直接摘除同一节点。注销只处理登记、pending 引用和自有事件，不操作 TB/TLB，不因节点的 HOST TLS 归属而切换上下文。登记有效期覆盖停止与继续，不另设通知线程登记接口。调用时无项目锁、非 VEH；内部叶锁仅保护登记、游标和通知元数据，摘下的事件在锁外释放，不在持锁期运行 Uc。

```mermaid
flowchart LR
    CREATE["HOST：本线程唯一 Uc 创建<br/>CPU attach 完成"] --> ATTACH["runtime_cache_attach(uc)<br/>cache 锁内登记 TLS 节点"]
    ATTACH --> LIVE["停止 / 继续均保留登记<br/>发布与消费使用原事件协议"]
    LIVE --> CLOSE["Uc 关闭 / 线程回收"]
    CLOSE --> DETACH["本线程当前 HOST/GUEST：runtime_cache_detach()<br/>锁内摘链、撤销 pending 引用"]
    DETACH --> FREE["锁外释放已无人引用事件<br/>随后才释放 Uc 或结束线程"]
```

登记节点由所属 HOST 创建路径建立，由本线程当前 HOST/GUEST 关闭或回收路径摘除；HOST/GUEST 发布者在 cache 叶锁内遍历同一登记链并更新 pending，不复制节点。GUEST 通过已有后端 TLS 定位借用 HOST 中的唯一节点；TB/TLB 操作仍仅在所属 Uc 的 HOST 消费边界执行，见[后端 TLS 定位](../thread.md#后端-tls-定位)。


### 缓存事件的内部声明

在cache叶锁内串链与摘链，锁外分配释放；不读取guest字节。

```c
/* 调用方持 cache 独占叶锁；摘下已无读者的事件前缀，返回待释放链所有权，不在锁内释放。 */
static runtime_cache_event_t * __ptr64 cache_retire(void);
/* 调用方已释放 cache 锁；消费摘下链并逐节点 common_free，返回后原链不可再用。 */
static void cache_events_free(runtime_cache_event_t * __ptr64 events);
/* HOST/GUEST，调用方无项目锁、非VEH；begin/end/all来自实际变更。
 * 锁外分配事件，叶锁内串链、设置各登记节点pending并请求其它执行中Uc退出内层；
 * 不直接操作其它Uc缓存。分配实际失败沿common处理，不撤销已完成的Windows变更。 */
static void cache_publish(uint64_t begin, uint64_t end, bool all);
```
