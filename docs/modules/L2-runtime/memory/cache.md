# cache：代码变更与缓存同步

`cache.c` 将实际内存变更交付各登记 Uc，所属 HOST 消费事件并使翻译失效。各 Uc 在自身执行边界消费失效。 [内存变更完成点](memory.md#变更失效发布)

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

`runtime_cache_sync` 在 HOST 的内层入场、hook 返回等同步点执行。GUEST 发布后沿真实调用链返回 HOST 才消费，公开 UC 写入在返回前同步本 Uc。发布者向其它执行中的 Uc 请求内层退出，由各自 HOST 操作翻译缓存。 [UC 集成补丁](../../L0-patches/unicorn/tcg.md#执行入口与退出)

## 代码一致性

本节定义接管实例的变更驱动失效；普通 Uc 保留原有缓存行为。

各 Uc 在实际写入地址上执行精确 SMC 失效。代码页成员、页键和写入时的引擎行为归 [TCG 翻译缓存](../../L0-patches/unicorn/tcg.md#翻译缓存与代码页)。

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
    CREATE["HOST 完成 CPU 初始化和 hook 安装<br/>发布 Uc 槽"] --> ATTACH["runtime_cache_attach<br/>叶锁内登记线程记录的 cache 字段"]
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
