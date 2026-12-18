# region.c：范围写入、发布与回收

对应目标实现：[src/backend/runtime/memory/region.c](../../../../src/backend/runtime/memory/region.c)。本文件唯一持有当前根、版本、表与回收链；读侧接口由 [region_read.c](region_read.md)实现。

## 类型与接口

### 范围记录与发布声明

```c
typedef struct region_info {
    gaddr_t base; /* region 写者发布的块首地址；查找/快照按值复制，副本不延长原表借用。 */
    uint64_t size;                 // region 发布的当前块范围，不随 HOST 指针宽度收窄
    bool current_x, allocation_x;   // region 发布当前/登记 X；供取指和查询视图读取
    bool host_x;                    // 样本改过的普通模块映像页：保留宿主 X、不去 X；memory_track_code 写，
                                    // Protect HOOK 读并以原请求直接调用；其余块为 false
} region_info_t;

/* runtime_int.h 内部声明：拓扑写者的叶锁，只保护当前表发布与待回收链，不跨执行域切换。
 * 分配、guest 访问、系统查询及 Unicorn 操作在锁外。 */
extern SRWLOCK region_lock;
/* 全局版本：每次拓扑发布后、或实际 decommit 后以 release 原子加一；emu 以 acquire 读取并与本实例已同步的值比较，
 * 不等即在继续执行前同步 TLB 与翻译缓存，不需查表即可判断有无变化。 */
extern _Atomic(uint64_t) region_version;
/* 以下既有协作入口由 runtime.h 对上层提供，runtime 内部直接调用。
 * 初始化线程 HOST、VEH 登记前调用一次；建立进程期初表，无调用方锁，分配失败沿 common 边界。 */
void region_init(void);
// 当前线程在 Windows 实际操作成功后调用。调用方不持项目锁，且不在 VEH 回调中执行。
// 只更新既有块的 current_x，保留登记 X；不在 region 内的带 X 缺口由 memory_track_code 登记。
/* HOST/GUEST 当前线程、无调用方锁、非 VEH；仅消费实际成功的系统范围，内部叶锁发布，分配失败沿 common。 */
void region_protect(gaddr_t p, uint64_t n, bool x);
// 新范围登记：[p, p+n) 成为 guest，current_x = allocation_x = x，host_x 为 false；覆盖既有交集。
// 调用方：分配 / 映射 HOOK 成功后、uc_mem_map。
/* HOST/GUEST 当前线程、无调用方锁、非 VEH；范围/X 按值输入，内部叶锁发布；元数据分配失败沿 common，不取得 Windows 资源。 */
void region_add(gaddr_t p, uint64_t n, bool x);
/* HOST/GUEST 本线程普通调用，无调用方项目锁、非 VEH；本次 Windows 分配已成功。
 * p/n/type/x 为真实结果与请求，按分配类型更新 X 与缺口；叶锁只保护元数据。
 * 不切线程上下文，实际元数据分配失败沿 common，不取得 Windows reservation。 */
void region_allocate(gaddr_t p, uint64_t n, DWORD type, bool x);
// 真实 release/解除映射后撤销当前范围，使相应执行缓存失效。
/* HOST/GUEST，无调用方锁、非VEH；Windows release/解除映射成功后撤销范围并失效执行缓存，
 * 不再次释放Windows内存；关闭文件/section句柄本身不撤销仍存映射的region。
 * 同址重新登记按新范围建立状态，不复用旧执行映射。 */
void region_remove(gaddr_t p, uint64_t n);
// 真实 decommit 后只推进全局 region_version；不拆片、不发布表，保留归属及当前/登记 X。
/* HOST/GUEST 当前线程、无调用方锁、非 VEH；仅原子推进版本，无输出和资源转移。 */
void region_decommit(void);
/* 只登记带 X 的缺口；既有块保留。host_x 由 memory 消费 Windows 页面来源后给出。 */
/* HOST/GUEST 无调用方锁、非 VEH；p/n/host_x 按值输入，内部叶锁发布新缺口，分配失败沿 common。 */
void region_track(gaddr_t p, uint64_t n, bool host_x);
/* 当前线程可在 HOST 或 GUEST 中调用，但不能在 VEH 回调中调用，调用方也不持项目锁。
 * 本函数为 uc_mem_regions 复制当前全部块，将块数写入 count，返回私有堆数组。
 * 借用同一不可变表，在锁外按该表的 count 分配并复制；私有堆分配可阻塞。
 * 数组所有权交给调用方，由 common_free 释放；
 * 返回数组不再借用当前 region 表。 */
region_info_t * __ptr64 region_snapshot(uint64_t * __ptr64 count);
```

### 范围表与读者内部声明

```c
/* runtime_int.h：两种 ABI 共享固定 64 位根地址、计数及回收链地址。 */
typedef struct region_table {
    uint64_t count; /* 构造写入有效块数；lookup与snapshot按此范围读取。 */
    struct region_table * __ptr64 retired_next; /* 被替换后由写者链接待回收链；读者归零时锁内摘链、锁外释放，否则留给后续写者。 */
    region_info_t blocks[]; /* region 写者构造并发布的有序不可变块；读者借用期内读取，旧表无人借用后释放。 */
} region_table_t;
/* region.c唯一定义；顺序一致的读者登记必须先于加载根，保证仍可读old的读者先计数。
 * 新根发布后，待回收表只在读者归零时释放；VEH读者不等待写者。 */
extern _Atomic(region_table_t * __ptr64) region_current_table;
extern _Atomic(uint64_t) region_readers;
```

## 声明、实现与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

## 接口与块结构

region 是 runtime 内部的范围管理机制。handler 需要的既有范围查询与完成能力通过 runtime.h 提供；表根、读者计数、共享叶锁及内部布局归 runtime_int.h，由 region.c 和 region_read.c 共同使用。HOST/GUEST 中的调用者按统一内部接口读取同一份状态；runtime 其它实现文件只消费查询或完成结果，不直接操作表根与读者计数。

映射范围的 Windows 页面消费与撤 X 归 [memory_add_mapped](../handler/memory_hook.md#映射)，region 只接收其实际发布结果。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../../src/backend/runtime/runtime.h)（`struct region_info`）。

表项存在即表示该范围属于 guest；页面是否已提交、是否可读写、是否带 guard，仍由 Windows 决定。`current_x` 表示当前 guest 执行权限，`allocation_x` 表示登记时的执行权限，两者分别用于 Protect 与 AllocationProtect 查询视图。样本的原生 decommit 保留这些归属和 X；访问时由 Windows 的实际未提交状态决定故障。release 或解除映射才移除表项；脚本 `mem_unmap` 虽用 MEM_DECOMMIT 撤销真实页面提交，仍按脚本接口契约移除目标 region，reservation 则保留到所属 Uc 关闭。实际系统状态由 memory 在锁外按本次系统 ABI 查询并作为统一页面视图消费，region 不另设系统查询接口。


`region_version` 是 region 唯一的执行缓存版本。各 Uc 保存自身已同步到的版本值，不保存逐块版本。拓扑更新发布新根后，通过 `atomic_fetch_add_explicit(..., 1, memory_order_release)` 推进版本。decommit 使用同样的原子加一，不复制或拆分当前表，因此两类写入不会覆盖彼此的递增。

所属 Uc 在 HOST 中继续执行前读取该版本，并同步需要失效的缓存。仅有代码字节变化时不推进 `region_version`，而由[代码一致性](cache.md#代码一致性)中定义的写入或指令缓存刷新事件触发失效；普通 TB 入口不比较代码字节。事件发布、实际失败和缓存消费的完成边界也在该章节连续定义。执行交接见 [runtime](../execute.md#执行入口与宿主续行)。

### 执行缓存

region 只发布拓扑与权限版本，不持有翻译缓存。改权、释放、取消提交和解除映射按系统实际完成范围驱动 TB/TLB 失效；代码字节变化由写入或指令缓存刷新事件驱动。本进程 `FlushInstructionCache` / `NtFlushInstructionCache` 的原调用成功后同时完成 UC 翻译失效，具体完成、失败和跨实例边界见[代码一致性](cache.md#代码一致性)。普通 API 返回不推进 `region_version`，也不作为重新核对全部代码的触发点。

## region 状态与发布

```mermaid
flowchart TD
    INPUT[实际范围和拓扑动作] --> BORROW[登记读者并借用同一不可变 old 表]
    BORROW --> BUILD[锁外按 old.count 分配并构造 fresh]
    BUILD --> LOCK[取得 region 叶锁]
    LOCK --> PUBLISH{CAS 将 old 根替换为 fresh}
    PUBLISH -->|实际冲突| RETRY[释放叶锁与 old 借用；锁外释放 fresh]
    RETRY --> BORROW
    PUBLISH -->|成功| VERSION[推进 region_version，old 进入待回收链]
    VERSION --> RELEASE[结束本次 old 借用，摘下已无读者的旧表链]
    RELEASE --> FREE[释放叶锁，锁外回收]
    READER[取指或 NX 读者] --> READ[原子登记、加载当前根、按值复制、结束借用]
    SNAPSHOT[普通 snapshot] --> COPY[借用同一表，锁外分配并 memcpy，结束借用]
    DECOMMIT[真实 decommit] --> BUMP[仅原子推进 region_version]
```

| 发布 / 读取阶段 | 执行动作与范围 | 同步及禁止事项 |
|---|---|---|
| 容量分配 | 借用 old 后按其块数计算算法上界并在锁外分配：ADD/PROTECT 至多增加两个端点，REMOVE 至多一个，TRACK 至多填 N+1 个缺口 | 分配与表构造始终消费同一个 old |
| 表构造 | 所有保留段、交集和缺口经同一追加动作；相邻段 current_x、allocation_x、host_x 全相同才合并 | 缺口或任一 X 不同保留边界；snapshot 返回合并后的表 |
| 锁内发布 | region_lock 保护根的 CAS 发布和待回收链；实际 CAS 冲突表示另一写者已经发布，结束本轮借用、锁外释放 fresh 后重新构造 | 不覆盖另一写者的真实更新；不访问 guest、不运行 UC、不调用可回调 API |
| 锁外表读取 | 原子加一 → 加载当前根 → 读取并复制 → 原子减一；根和计数均为顺序一致原子操作 | region.c 唯一持有根和计数；不跨 UC 执行、guest 回调或 HOST/GUEST 切换持表指针；VEH 读者不分配、不等待 |
| 两种 ABI 查找 | region_read.c 共源生成 region_lookup，共用同一根和计数 | 命中或未命中均结束借用；VEH 不取项目锁、不等待、不分配 |
| 初始化 | region_init 在 VEH 登记前发布初表 | 不由 runtime 配置传入根或计数地址 |
| 写者构造 | 借用 old 的有效期覆盖锁外容量计算、分配与构造，CAS 成功或冲突后结束 | old 不会因其他写者发布而失效；不另存块数基线或增加容量守卫 |
| snapshot | 先借用一份不可变表，再在锁外按其 count 取得私有数组并 memcpy，复制后 release | 分配与复制消费同一张表，不在分配后改取新根；不取得额外共享锁 |

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../../src/backend/runtime/runtime_int.h)（`struct region_table`）。


### region 写参数与内部借用接口

拓扑写调用直接传入实际动作 edit、范围及 x/host_x。edit 只选择同一范围算法的分支，x/host_x 只决定本次交集或缺口的输出，不构造额外请求对象，也不进入长期表。

```c
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 将请求范围覆盖为新登记块，包括已有交集与缺口。 */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;
/* 读侧借用接口归 region_read.c，遵守同一原子根和读者计数。 */
```

### 拓扑写入的内部声明

以下函数在当前 HOST/GUEST 普通调用中按权威布局执行；参数只在本次调用借用，叶锁仅保护元数据，分配释放均在锁外。

```c
/* runtime/memory/region.c 的文件私有声明。 */
/* 锁外分配本次构造表，capacity 只决定容量；返回所有权归写调用，发布或快照消费，失败沿 common。 */
static region_table_t * __ptr64 table_alloc(uint64_t capacity);
/* 仅写本次未发布 fresh 表，按值追加并合并相邻等价块；无分配、系统调用或旧表修改。 */
static void table_append(region_table_t * __ptr64 table, region_info_t block);
/* 写者在锁外消费借用的 old 和本次 edit/x/host_x 构造 fresh；发布成功后 old 进入回收链。 */
static void table_apply(region_table_t * __ptr64 fresh, const region_table_t * __ptr64 old, gaddr_t p, gaddr_t end,
                        region_edit_t edit, bool x, bool host_x);
/* 块数和 edit 按值输入，计算本次算法容量上界；不读 guest、不分配、不建立事务。 */
static uint64_t table_capacity(uint64_t count, region_edit_t edit);
/* HOST/GUEST 拓扑写入口；借用 old，锁外取得存储并构造，叶锁内 CAS 发布和摘回收链。
 * 实际 CAS 冲突后结束借用、锁外释放 fresh 并重新构造，不丢失另一写者的更新。
 * 资源失败沿 common，发布或冲突后的存储回收均在锁外。 */
static void region_update(gaddr_t p, uint64_t size, region_edit_t edit, bool x, bool host_x);
```

### 元数据同步与线程调度

region 的叶锁只保护自身元数据发布，待回收链持有尚有读者借用的旧不可变表；后续写调用观察到读者归零后，在锁外释放。公开 Uc 停止不挂起其它线程，也不为暂停获取 region 锁或私有堆锁。真实线程调度和 Windows 对象同步仍由 Windows 与样本负责。

映射完成由 handler 的 memory_add_mapped 消费实际保护并撤 X；runtime 的 memory_track_code 消费实际可执行缺口并按 MEM_IMAGE 决定 host_x。region 文件只处理范围元数据，不查询 Windows；同一 runtime 内的内存管理实现通过 region_track 保留已有块，仅发布新缺口，不为这次内部协作增加转发接口。
