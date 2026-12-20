# region：受管范围与发布

本页是[内存](memory.md)中 `region.c`、`region_read.c` 的完整契约。

region 是 runtime 内部的范围管理机制，由 `src/backend/runtime/memory/region.c` 与 `region_read.c` 共同实现，唯一持有当前根、表、读者计数、回收链与叶锁。`region_info_t` 与协作入口声明在 `runtime.h`；表根、读者计数、共享叶锁和 `region_table_t` 等内部布局声明在 `runtime_int.h`。HOST/GUEST 中的调用者按统一内部接口读取同一份状态；runtime 其它实现文件只消费查询或完成结果，不直接操作表根与读者计数。handler 需要的既有范围查询与完成能力通过 `runtime.h` 提供。本文件只提供范围及权限完成能力，不承接 handler 的局部处理状态。

Windows reservation 是保留的真实地址范围；region 保存 Windows 页面属性无法表达的样本执行归属和被我方 NX 隐去的执行权限。页面提交与内容仍归 Windows；实际系统 API 的同原型干预及其结果消费见 [内存 handler](../handler/memory_hook.md)，缓存失效由 [cache.c](cache.md#代码一致性)消费实际变化，UC 读写和映射入口见 [uc_memory.c](uc_memory.md#uc-内存入口与页面视图)。

## 受管范围类型

`region_info_t` 由 `runtime.h` 定义；`region_table_t` 与共享根、读者计数由 `runtime_int.h` 声明、`region.c` 唯一定义。两者只在本文档定义一次，其余章节引用本节。

```c
/* runtime.h */
typedef struct region_info {
    gaddr_t base; /* region 写者发布的块首地址；查找/快照按值复制，副本不延长原表借用。 */
    uint64_t size;                 // region 发布的当前块范围，不随 HOST 指针宽度收窄
    bool current_x, allocation_x;   // region 发布当前/登记 X；供取指和查询视图读取
    bool host_x;                    // 样本改过的普通模块映像页：保留宿主 X、不去 X；memory_track_code 写，
                                    // Protect HOOK 读并以原请求直接调用；其余块为 false
} region_info_t;

/* runtime_int.h：根及链指针使用承载布局，必要 AMD64 读取者以 UC_HOST_PTR 保持 PE32 字段宽度；地址与计数数值按各自声明。 */
typedef struct region_table {
    uint64_t count; /* 构造写入有效块数；lookup与snapshot按此范围读取。 */
    struct region_table * UC_HOST_PTR retired_next; /* 被替换后由写者链接待回收链；读者归零时锁内摘链、锁外释放，否则留给后续写者。 */
    region_info_t blocks[]; /* region 写者构造并发布的有序不可变块；读者借用期内读取，旧表无人借用后释放。 */
} region_table_t;
/* region.c唯一定义；顺序一致的读者登记必须先于加载根，保证仍可读old的读者先计数。
 * 新根发布后，待回收表只在读者归零时释放；VEH读者不等待写者。 */
extern _Atomic(region_table_t * UC_HOST_PTR) region_current_table;
extern _Atomic(uint64_t) region_readers;

/* 拓扑写调用直接传入实际动作 edit、范围及 x/host_x。edit 只选择同一范围算法的分支，
 * x/host_x 只决定本次交集或缺口的输出，不构造额外请求对象，也不进入长期表。 */
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 将请求范围覆盖为新登记块，包括已有交集与缺口。 */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;
```

## region 状态与发布

表项存在即表示该范围属于 guest；页面是否已提交、是否可读写、是否带 guard，仍由 Windows 决定。`current_x` 表示当前 guest 执行权限，`allocation_x` 表示登记时的执行权限，两者分别用于 Protect 与 AllocationProtect 查询视图。样本的原生 decommit 保留这些归属和 X；访问时由 Windows 的实际未提交状态决定故障。release 或解除映射才移除表项；脚本 `mem_unmap` 虽用 MEM_DECOMMIT 撤销真实页面提交，仍按脚本接口契约移除目标 region，reservation 则保留到所属 Uc 关闭。实际系统状态由 memory 在锁外按本次系统 ABI 查询并作为统一页面视图消费，region 不另设系统查询接口。

region 只维护范围元数据，不保存执行缓存版本，也不发布缓存失效。实际完成系统内存变更的完成点按[变更失效发布](memory.md#变更失效发布)对系统实际完成范围发布 `runtime_cache_invalidate`；各 Uc 在自身 HOST 执行边界经 [runtime_cache_sync](cache.md#缓存同步控制流) 失效相交 TB 与对应 TLB。代码字节变化由[代码一致性](cache.md#代码一致性)中定义的写入或指令缓存刷新事件驱动，普通 TB 入口不比较代码字节。decommit 不改变 region 表，同样由完成点发布范围失效。执行交接见 [runtime](../execute.md#执行入口与宿主续行)。

```c
/* runtime_int.h 内部声明：拓扑写者的叶锁，只保护当前表发布与待回收链，不跨执行域切换。
 * 分配、guest 访问、系统查询及 Unicorn 操作在锁外。 */
extern SRWLOCK region_lock;
```

```mermaid
flowchart TD
    INPUT[实际范围和拓扑动作] --> BORROW[登记读者并借用同一不可变 old 表]
    BORROW --> BUILD[锁外按 old.count 分配并构造 fresh]
    BUILD --> LOCK[取得 region 叶锁]
    LOCK --> PUBLISH{CAS 将 old 根替换为 fresh}
    PUBLISH -->|实际冲突| RETRY[释放叶锁与 old 借用；锁外释放 fresh]
    RETRY --> BORROW
    PUBLISH -->|成功| RETIRE[old 进入待回收链]
    RETIRE --> RELEASE[结束本次 old 借用，摘下已无读者的旧表链]
    RELEASE --> FREE[释放叶锁，锁外回收]
    READER[取指或 NX 读者] --> READ[原子登记、加载当前根、按值复制、结束借用]
    SNAPSHOT[普通 snapshot] --> COPY[借用同一表，锁外分配并 memcpy，结束借用]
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

### 执行缓存

region 只维护范围元数据，不持有翻译缓存，也不发布失效。改权、释放、取消提交、解除映射与 decommit 的失效由实际完成点按[变更失效发布](memory.md#变更失效发布)发布范围事件；代码字节变化由写入或指令缓存刷新事件驱动。本进程 `FlushInstructionCache` / `NtFlushInstructionCache` 的原调用成功后同时完成 UC 翻译失效。事件发布、实际失败和跨实例消费边界见[代码一致性](cache.md#代码一致性)。普通 API 返回不作为重新核对全部代码的触发点。

## 归属与登记

guest 指按下表装载、映射与改权明确登记的样本地址范围；其余内存统称为**普通模块**，采用原生执行。guest 没有当前 X 权限就不能执行。X 相关变化由对应同原型 HOOK 与 UC 接口发布；样本显式写 API 的请求和结果保留行为日志，但不据此推导执行归属。取指时只消费 region，不再查询其它归属来源。

这里的“普通模块”是执行归属类别，不表示该地址一定属于一个 PE 模块。X 表示执行权限；region 保存样本可见的 X，真实页的执行权限则可能已被后端撤掉，用来触发 NX 接管。

| 登记来源 | 时点 | 去 X |
|---|---|---|
| 样本映像 | [UC_CTL_WIN_INIT](../../L3-loader/image.md#装载) 在依赖前准备 NX，依赖与 TLS 登记成功后发布 region | 依赖初始化前撤 X，发布前不接管目标取指 |
| 受监控 API 分配或映射的样本内存 | 分配 HOOK 成功后调用 [region_allocate](#写参数与登记接口)；映射 HOOK 成功后经 [memory_add_mapped](../handler/memory_hook.md#映射)（SEC_IMAGE 与普通视图） | 是，按 [CFG 有效调用目标](../handler/memory_hook.md#cfg-有效调用目标) |
| 不在 region 内的本进程页被样本改为带 X | Protect HOOK 原调用成功后（[memory_track_code](#拓扑写入与登记推进)） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |
| 脚本分配的内存 | `uc_mem_map`，或 `mem_map_ptr` / `mmio_map` 鸭子方法成功后，按实际基址登记（[接管内存接口](uc_memory.md#接管内存接口)） | 是，按请求的执行权限及 [CFG 有效调用目标](../handler/memory_hook.md#cfg-有效调用目标) |
| 不在 region 内的页被脚本经 `uc_mem_protect` 标为带 X | Protect 成功后（[memory_track_code](#拓扑写入与登记推进)） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |

普通模块映像页在实际 Protect(X) 纳入 region 后保留宿主 X：仿真控制流进入这些页时由仿真器执行，原生代码调用时仍原生执行。后端不备份这些页的权限或内容。受监控 WriteProcessMemory / NtWriteVirtualMemory 的样本请求与真实结果保留行为日志，原参数交 Windows；写入本身不发布 region，完成量不由后端替换、读取或复制。既有 region 的代码修改由实际写入和权限变更发布缓存失效；其余映像或宿主 X 页保持普通执行归属，可通过 UC 改权或实际 Protect(X) 明确纳入。跨进程写入仍交 Windows，原调用返回后按 [memory 跨进程写入归档](../handler/memory_hook.md#跨进程写入归档) 保存满足条件的请求数据；Windows 内部写入仍由 Windows 处理。

下文所说的去 X、建立或维持 NX，都只用于我方执行接管干预。样本自身的 guard、不可访问保护及其异常仍沿 Windows 原请求和原处理路径执行，不因地址已受管而改写或修补。handler 按实际 API 结果更新 region；只有我方干预本身无法建立或收束时，才进入内部致命路径。

## 写参数与登记接口

拓扑写调用直接传入实际动作 `region_edit_t`（[类型定义](#受管范围类型)）、范围及 x/host_x，不构造额外请求对象，也不进入长期表。以下协作入口由 `runtime.h` 对上层提供，runtime 内部直接调用；HOST/GUEST 当前线程普通调用，无调用方项目锁，非 VEH，内部叶锁只保护元数据发布，系统调用、分配与释放均在锁外。

```c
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
// 真实 release/解除映射后撤销当前范围；缓存失效由完成点按变更失效发布另行发布。
/* HOST/GUEST，无调用方锁、非VEH；Windows release/解除映射成功后撤销范围，不发布缓存失效，
 * 不再次释放Windows内存；关闭文件/section句柄本身不撤销仍存映射的region。
 * 同址重新登记按新范围建立状态，不复用旧执行映射。 */
void region_remove(gaddr_t p, uint64_t n);
/* 只登记带 X 的缺口；既有块保留。host_x 由 memory 消费 Windows 页面来源后给出。 */
/* HOST/GUEST 无调用方锁、非 VEH；p/n/host_x 按值输入，内部叶锁发布新缺口，分配失败沿 common。 */
void region_track(gaddr_t p, uint64_t n, bool host_x);
```

decommit 不改变 region 表，保留归属及当前/登记 X，也不设 region 入口；完成点按[变更失效发布](memory.md#变更失效发布)发布范围失效。

分配、改权、释放、映射与指令缓存刷新的原参数、保护实参、去 X 与结果消费时序归 [内存 handler](../handler/memory_hook.md#内存-api-处理)：分配 HOOK 成功后调用本节的 `region_allocate`，由它按分配类型完成新增保留范围登记或仅提交路径的既有块更新与缺口登记；改权与释放分别按 `region_protect`/`memory_track_code` 与 `region_remove` 更新。region 只接收其实际结果，不查询 Windows，也不发布缓存失效；完成点按 [变更失效发布](memory.md#变更失效发布)发布实际范围失效。

## 拓扑写入与登记推进

以下函数在当前 HOST/GUEST 普通调用中按权威布局执行；参数只在本次调用借用，叶锁仅保护元数据，分配释放均在锁外。

```c
/* runtime/memory/region.c 的文件私有声明。 */
/* 锁外分配本次构造表，capacity 只决定容量；返回所有权归写调用，发布或快照消费，失败沿 common。 */
static region_table_t * table_alloc(uint64_t capacity);
/* 仅写本次未发布 fresh 表，按值追加并合并相邻等价块；无分配、系统调用或旧表修改。 */
static void table_append(region_table_t * table, region_info_t block);
/* 写者在锁外消费借用的 old 和本次 edit/x/host_x 构造 fresh；发布成功后 old 进入回收链。 */
static void table_apply(region_table_t * fresh, const region_table_t * old, gaddr_t p, gaddr_t end,
                        region_edit_t edit, bool x, bool host_x);
/* 块数和 edit 按值输入，计算本次算法容量上界；不读 guest、不分配、不建立事务。 */
static uint64_t table_capacity(uint64_t count, region_edit_t edit);
/* HOST/GUEST 拓扑写入口；借用 old，锁外取得存储并构造，叶锁内 CAS 发布和摘回收链。
 * 实际 CAS 冲突后结束借用、锁外释放 fresh 并重新构造，不丢失另一写者的更新。
 * 资源失败沿 common，发布或冲突后的存储回收均在锁外。 */
static void region_update(gaddr_t p, uint64_t size, region_edit_t edit, bool x, bool host_x);
```

region 的叶锁只保护自身元数据发布，待回收链持有尚有读者借用的旧不可变表；后续写调用观察到读者归零后，在锁外释放。公开 Uc 停止不挂起其它线程，也不为暂停获取 region 锁或私有堆锁。真实线程调度和 Windows 对象同步仍由 Windows 与样本负责。

映射完成由 handler 的 [memory_add_mapped](../handler/memory_hook.md#映射) 消费实际保护并撤 X；runtime 的 `memory_track_code` 消费实际可执行缺口并按 `MEM_IMAGE` 决定 `host_x`。region 文件只处理范围元数据，不查询 Windows；同一 runtime 内的内存管理实现通过 `region_track` 保留已有块，仅发布新缺口，不为这次内部协作增加转发接口。

`memory_track_code` 在 Protect 成功后执行；请求范围允许混有已登记块与未登记页。Protect 原请求完整成功后，`memory_commit_protection` 先对实际结果范围调用一次 `region_protect`，更新已有块的 `current_x`。该动作保留 `allocation_x` 和 `host_x`，不登记缺口；随后才逐段处理需要撤 X 或新增登记的部分，不重复提交已有块。即使 X 没有改变，本次读写权限的实际变化仍须由完成点发布范围失效，使后续 TLB 使用新的页面视图。返回值只表示本次是否真实执行撤 X；仅登记保留宿主 X 的映像页、跳过已登记块或没有可执行缺口时返回 false，Protect 完成点合并该实际结果决定撤 X 诊断。页面分类、保护策略与 region 发布不由该返回值改变。

```mermaid
flowchart TD
    input[请求范围按系统页覆盖] --> query[锁外查询当前页原生区段<br/>本轮末尾取区段末尾与请求末尾的较小值]
    query --> lookup{当前页已登记？}
    lookup -->|是| keep[保留 current_x、allocation_x、host_x<br/>推进至块末尾或本轮末尾]
    lookup -->|否| gap[逐页定位连续缺口末尾<br/>不越过下一个已登记页或本轮末尾]
    gap --> executable{该原生区段已提交且带 X？}
    executable -->|是| image{MEM_IMAGE？}
    image -->|是| host[登记 current_x / allocation_x / host_x 为 true<br/>保留宿主 X]
    image -->|否| nx[锁外撤 X<br/>登记 current_x / allocation_x 为 true、host_x 为 false]
    executable -->|否| skip[不登记该缺口]
    host --> advance[推进至缺口末尾]
    nx --> advance
    skip --> advance
    keep --> more{到达本轮末尾？}
    advance --> more
    more -->|否| lookup
    more -->|是，仍有请求页| query
    more -->|请求完成| done[返回调用方]
```

[VirtualQuery 的区段规则](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)按连续页的系统状态、同次初始分配及访问保护分组，不采用后端 region 边界。因此，原生区段首地址的登记结果不能代表整个区段。系统查询与撤 X 均在项目锁外执行，实际失败沿既有致命路径处理。`region_lookup` 仍按值返回；调用方不会跨查询、撤 X 或拓扑发布持有表借用。

## 读侧查询与借用接口

对应目标实现：`src/backend/runtime/memory/region_read.c`。本文件服务取指、NX与查询消费者；PE32 内嵌 AMD64 只编译无分配的 region_lookup 和表借用/归还，snapshot 与写入仍由承载 ABI 提供；结果按值交付，借用结束后不保留表指针；只借用已发布不可变表，不持有第二份当前根。

```c
// 按值返回；先登记原子读者借用、再加载当前表，复制完结束借用；无锁、不等待、不分配，可在 VEH 调用。
bool region_lookup(gaddr_t p, region_info_t * out);
/* 当前线程可在 HOST 或 GUEST 中调用，但不能在 VEH 回调中调用，调用方也不持项目锁。
 * 本函数为 uc_mem_regions 复制当前全部块，将块数写入 count，返回私有堆数组。
 * 借用同一不可变表，在锁外按该表的 count 分配并复制；私有堆分配可阻塞。
 * 数组所有权交给调用方，由 common_free 释放；
 * 返回数组不再借用当前 region 表。 */
region_info_t * region_snapshot(uint64_t * count);
```

```c
/* 登记读者并加载当前不可变表，返回本次借用；在同一调用帧与 release 配对。
 * 不跨 UC 执行、guest 回调或 HOST/GUEST 切换；VEH 查询不分配、不等待。
 * 普通 snapshot 在持有该表借用时于锁外分配数组并 memcpy，保证容量与内容来自同一张表。 */
static inline region_table_t * region_table_borrow(void);
/* 结束当前读者的一次借用，仅递减计数；不直接回收旧表、不等待写者，无失败返回。 */
static inline void region_table_release(void);
```

## 两种 ABI 的表访问

region 的根、表、计数、回收链、叶锁和版本归属按本节开头的说明唯一维护；内部对象指针按承载 ABI，地址数值保留实际宽度，表使用同一布局。读写由当前所属端在满足实际地址寻址要求的模式中普通完成；表的构建归属只说明其存储和维护责任，不复制表或锁，也不转交 HOST 执行。

GUEST handler 可在真实调用帧中直接完成 region 发布及旧表回收；系统页面查询和撤 X 在锁外，叶锁内仅处理自有元数据。`region_lookup` 与 `region_table_borrow/release` 保留同一当前表的借用规则。跨模式读者按同一承载布局读取，指针字段以 UC_HOST_PTR 保持 PE32 宽度；写者使用该唯一权威布局，均不因此切换线程上下文。
