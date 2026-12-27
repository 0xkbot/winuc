# region：受管范围与发布

region 登记样本执行归属和被 NX 隐去的执行权限，页面提交、真实读写保护、guard 与内容由 Windows 维护。`region.h` 交付按值查询与范围登记接口，`region.c` 管理表版本。PE32 另有 AMD64 高表，见[双表元数据接口](#双表元数据接口)。

## 受管范围类型

各表所有者编译 `region_table.h` 的同一有序索引与编辑算法，分别持有表的发布和回收状态。

```c
/* region.h */
typedef enum region_execute {
    REGION_EXECUTE_NONE,
    REGION_EXECUTE_READABLE,
    REGION_EXECUTE_ONLY,
} region_execute_t;
/* 一段受管地址范围及样本可见的执行属性。 */
typedef struct region_info {
    gaddr_t base; /* 块首 GUEST 地址。 */
    uint64_t size; /* 块长度，单位为字节。 */
    region_execute_t current_x, allocation_x; /* 当前执行分类及分配时的执行分类。 */
    bool host_x; /* 后续改权保留该映像范围的真实执行权限。 */
} region_info_t;

typedef struct region_index {
    uint64_t count; /* 有效块数。 */
    region_info_t blocks[]; /* 有序不可变块。 */
} region_index_t;
typedef struct region_table {
    struct region_table * retired_next;
    region_index_t index;
} region_table_t;
/* region_table.h：高表及 PE32+ 的所有者私有。先登记读者再加载根。 */
static _Atomic(const region_index_t *) region_current_index;
static _Atomic(uint64_t) region_readers;

/* region_table.h：拓扑写调用直接传入实际动作 edit、范围及 x/host_x。edit 只选择同一范围算法的分支，
 * x/host_x 只决定本次交集或缺口的输出，不构造额外请求对象，也不进入长期表。 */
typedef enum region_edit {
    REGION_EDIT_ADD,        /* 将请求范围覆盖为新登记块，包括已有交集与缺口。 */
    REGION_EDIT_PROTECT,    /* 既有交集块的 current_x */
    REGION_EDIT_COMMIT_X,   /* 仅提交且带 X，在本表同一版本中更新交集并登记缺口。 */
    REGION_EDIT_TRACK,      /* 缺口登记为带 X 块；既有交集保留原状态 */
    REGION_EDIT_REMOVE,     /* 删除交集 */
} region_edit_t;
```

## region 状态与发布

表项表示该范围属于 GUEST。`current_x` 和 `allocation_x` 分别服务 `Protect` 与 `AllocationProtect` 的样本可见值。`PAGE_EXECUTE` 对应 `REGION_EXECUTE_ONLY`，撤 X 后 HOST 以实际 `PAGE_READONLY` 取字节，样本查询仍呈现仅执行保护。页面是否提交与脚本 reservation 由原所有者管理。 [变更与登记期限](memory.md#变更失效发布)

```c
/* region.c 文件私有 内部声明：拓扑写者的叶锁，只保护当前表发布与待回收链，不跨执行域切换。
 * 分配、guest 访问、系统查询及 Unicorn 操作在锁外。 */
static SRWLOCK region_lock = SRWLOCK_INIT;
static region_table_t * retired;
```

```mermaid
flowchart TD
    INIT["region_init 在 VEH 登记前发布初表"] --> ROOT["每张表唯一当前根<br/>顺序一致原子操作"]
    BORROW["先登记读者，再加载对应表根"] --> ROOT
    ROOT -->|读侧借用| READ["查询按值复制，snapshot 在锁外分配并复制"]
    READ --> RELEASE["归还借用，递减读者计数"]
    READ -->|snapshot 副本| CALLER["交调用方 common_free"]
    ROOT -->|写侧借用| BUILD["region_update 按同一 old 版本计算容量<br/>锁外构造 fresh"]
    BUILD --> CAS{"叶锁内 CAS 发布 fresh"}
    CAS -->|冲突| RETRY["释放锁与 old 借用<br/>锁外释放 fresh"]
    RETRY --> BORROW
    CAS -->|成功| RETIRE["old 接入待回收链，结束本次借用"]
    RETIRE -->|写者观察本表读者归零| FREE["叶锁内摘链，锁外释放"]
```

VEH lookup 无锁、不等待、不分配。表借用止于本次调用，在 UC 执行、GUEST 回调或上下文切换前归还。表有 N 个块时，ADD / PROTECT 至多增加两个块，REMOVE 至多增加一个，TRACK 和 COMMIT_X 按最多 2N+1 个结果块分配。追加时仅合并本表内相邻且 `current_x`、`allocation_x`、`host_x` 全相同的段。

### 执行缓存

范围元数据不发布缓存失效；实际完成点和消费边界统一见[变更失效发布](memory.md#变更失效发布)与[代码一致性](cache.md#代码一致性)。

### 访问区间查询

命中时从当前地址向后连续消费 managed/current_x 相同的相邻块；allocation_x 和 host_x 不同仍可连续消费，因为本接口不解释它们。未命中时返回到下一个登记块或 size 上限的缺口，不能将未命中扩大为整个剩余系统区间。查询在同一表借用中完成，按值输出后结束借用。

```c
/* region.h；当前线程 HOST、无项目锁、非 VEH；size 为输入上限。
 * 返回从 address 开始 managed/current_x 一致的长度，不取得资源。
 * 未登记缺口交付 managed=false、current_x=REGION_EXECUTE_NONE。
 * PE32 的承载 ABI 本次查询位于低表。高地址视图在其 AMD64 HOST 调用内定位高表。 */
uint64_t region_access_segment(gaddr_t address, uint64_t size,
    bool *managed, region_execute_t *current_x);
/* region_table.h：在本表借用期内按上述规则取得连续长度。 */
static uint64_t table_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
/* 返回本表首个末端大于 address 的块下标，可等于 count。 */
static uint64_t region_lower_bound(const region_index_t *index, gaddr_t address);
```

## 归属与登记

取指按表中登记判定归属。未登记范围沿原生执行，包括 PE 模块之外的地址。受管范围的 X 由 `current_x` 交付，真实页面与 NX 交接见[取指归属判定](access.md#取指归属判定)。

| 登记来源 | 时点 | 去 X |
|---|---|---|
| 样本映像 | [UC_CTL_WIN_INIT](../../L3-loader/image.md#装载) 在依赖前准备 NX，依赖与 TLS 登记成功后发布 region | 依赖初始化前撤 X，发布前不接管目标取指 |
| 受监控 API 分配或映射的样本内存 | 系统成功后交 [变更完成](memory.md#变更完成的共源实现) | 是，按 [CFG 有效调用目标](../handler/memory_hook.md#cfg-有效调用目标) |
| 未登记的本进程页被样本或脚本改为带 X | 原 Protect 或 `uc_mem_protect` 的系统调用成功后，见[改权完成处理](#拓扑写入与登记推进) | 映像页（`MEM_IMAGE`）保留宿主 X，其余页撤 X |
| 脚本分配的内存 | `uc_mem_map`，或 `mem_map_ptr` / `mmio_map` 鸭子方法成功后，按实际基址登记（[接管内存接口](uc_memory.md#接管内存接口)） | 是，按请求的执行权限及 [CFG 有效调用目标](../handler/memory_hook.md#cfg-有效调用目标) |

保留宿主 X 的映像页从仿真控制流进入时执行仿真，从原生调用进入时执行原生代码。普通写入不改 region 归属。`WriteProcessMemory` / `NtWriteVirtualMemory` 的原调用、日志及成功后归档归 [memory handler](../handler/memory_hook.md#跨进程写入归档)，代码失效归 [cache](cache.md#代码一致性)。样本 guard 与不可访问保护继续沿 Windows 页面语义。 [失败边界](memory.md#失败边界)

## 写参数与登记接口

`region.h` 的登记入口由当前 HOST/GUEST 普通调用，调用方无项目锁且在 VEH 外。编辑动作和范围属性只在本次调用中使用。 [元数据发布](#region-状态与发布)

```c
/* 以下既有协作入口由 region.h 对上层提供，runtime 内部直接调用。
 * 初始化线程 HOST、VEH 登记前调用一次；建立进程期初表，无调用方锁，分配失败沿 common 边界。 */
void region_init(void);
// 更新既有块的 current_x，保留登记 X；改权完成处理另用 region_track 登记带 X 的缺口。
/* HOST/GUEST 当前线程、无调用方锁、非 VEH；仅消费实际成功的系统范围，内部叶锁发布，分配失败沿 common。 */
void region_protect(gaddr_t address, uint64_t size, region_execute_t executable);
// 新范围登记：[p, p+n) 成为 guest，current_x = allocation_x = x，host_x 为 false；覆盖既有交集。
// 调用方：分配 / 映射 HOOK 成功后、uc_mem_map。
/* 元数据分配失败沿 common。 */
void region_add(gaddr_t address, uint64_t size, region_execute_t executable);
/* HOST/GUEST 本线程普通调用，无调用方项目锁、非 VEH；本次 Windows 分配已成功。
 * p/n/type/x 为真实结果与请求，按分配类型更新 X 与缺口；叶锁只保护元数据。
 * 元数据分配失败沿 common。 */
void region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
// 真实 release/解除映射后撤销当前范围；缓存失效由完成点按变更失效发布另行发布。
/* HOST/GUEST，无调用方锁、非VEH；Windows release/解除映射成功后撤销范围，不发布缓存失效，
 * 不再次释放Windows内存；关闭文件/section句柄本身不撤销仍存映射的region。
 * 同址重新登记按新范围建立状态，不复用旧执行映射。 */
void region_remove(gaddr_t address, uint64_t size);
/* 只登记带 X 的缺口；既有块保留。host_x 由 memory 消费 Windows 页面来源后给出。 */
/* HOST/GUEST 无调用方锁、非 VEH；p/n/host_x 按值输入，内部叶锁发布新缺口，分配失败沿 common。 */
void region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x);
```

`region_allocate` 和 [`wow64_call_amd64_region_allocate`](#双表元数据接口) 对实际生效范围使用相同的登记规则。含 `MEM_RESERVE` 时按新保留范围覆盖登记。仅提交（含 `MEM_COMMIT` 且不含 `MEM_RESERVE`）时，不带 X 只清除既有交集的 `current_x`。带 X 时，每张涉及的表用一次编辑同时完成两项变更，既有交集只将 `current_x` 设为 `true`，保留 `allocation_x` 和 `host_x`，缺口按 `(true, true, false)` 登记。每表只发布一次，读者不会看到仅更新交集、尚未填补缺口的中间版本。

各入口接收 Windows 实际完成的范围，原生参数与结果归 [内存 handler](../handler/memory_hook.md#内存-api-处理)。 [变更与登记期限](memory.md#变更失效发布)

## 拓扑写入与登记推进

表内构造和发布使用[本表类型](#受管范围类型)，同步与回收边界见[发布图](#region-状态与发布)。

```c
/* memory/region_table.h */
/* capacity 为块容量；分配失败沿 common。 */
static region_table_t * table_alloc(uint64_t capacity);
/* 仅写未发布 fresh 表，按值追加并合并相邻等价块。 */
static void table_append(region_index_t * index, region_info_t block);
/* 写者在锁外消费借用的 old 和本次 edit/x/host_x 构造 fresh；发布成功后 old 进入回收链。 */
static void table_apply(region_index_t * fresh, const region_index_t * old, gaddr_t address, gaddr_t end,
                        region_edit_t edit, region_execute_t executable, bool host_x);
/* 计算指定块数和 edit 的算法容量上界。 */
static uint64_t table_capacity(uint64_t count, region_edit_t edit);
/* HOST/GUEST 拓扑写入口；借用 old，锁外取得存储并构造，叶锁内 CAS 发布和摘回收链。
 * 实际 CAS 冲突后结束借用、锁外释放 fresh 并重新构造，不丢失另一写者的更新。
 * 资源失败沿 common，发布或冲突后的存储回收均在锁外。 */
static void region_update(gaddr_t address, uint64_t size, region_edit_t edit, region_execute_t executable, bool host_x);
static void table_allocate_range(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
static void table_initial_publish(region_table_t *table);
static bool table_publish(const region_index_t *old, region_table_t *fresh);
```

Protect 成功后，由 `memory_commit_protection` 对实际范围更新 `current_x`，保留 `allocation_x` 和 `host_x`。请求含 X 时按下图处理实际生效范围、系统区段及 region 区间的交集。函数返回本次是否撤 X。 [内存变更完成](memory.md#变更完成的共源实现)

```mermaid
flowchart TD
    input[实际改权范围已按系统页覆盖] --> query[锁外查询当前页原生区段]
    query --> span[region_lookup_span 取得登记块或缺口及本段末端]
    span --> executable{该段已提交且带 X？}
    executable -->|是| managed{已登记？}
    managed -->|是| existing[按 host_x 保留或撤掉宿主 X]
    managed -->|否| image{MEM_IMAGE？}
    image -->|是| host[保留宿主 X 并登记缺口]
    image -->|否| nx[锁外撤 X 后登记缺口]
    executable -->|否| advance[推进至本段末端]
    host --> advance
    nx --> advance
    existing --> advance
    advance --> more{仍有请求页？}
    more -->|是| query
    more -->|否| done[发布范围失效并返回调用方]
```

[VirtualQuery 的区段规则](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)按连续页的系统状态、同次初始分配及访问保护分组。region 边界可能落在系统区段内部。系统查询与撤 X 均在项目锁外执行，实际失败沿既有致命路径处理。region 查询按值交付，借用止于本次查询返回。

## 读侧查询与借用接口

读侧查询供取指、NX 与公开区域查询使用；借用及快照数组的责任见[发布图](#region-状态与发布)。

```c
// 按值返回；先登记原子读者借用、再加载当前表，复制完结束借用；无锁、不等待、不分配，可在 VEH 调用。
bool region_lookup(gaddr_t address, region_info_t * out);
/* address < limit。stop 为本段排他末端，受 limit 和本表上界限制。
 * 命中时复制实际块至 out。缺口延伸至下一块或上限。
 * 普通 HOST/GUEST 帧按值消费，返回前结束借用。 */
bool region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t *out, gaddr_t *stop);
/* 当前线程可在 HOST 或 GUEST 中调用，但不能在 VEH 回调中调用，调用方也不持项目锁。
 * include_high 决定是否包含 4 GiB 以上的范围。按地址升序复制可见块，
 * count 只计本次已复制的条目。
 * 数组所有权交给调用方，由 common_free 释放；
 * 返回数组不再借用当前 region 表。 */
region_info_t * region_snapshot(bool include_high, uint64_t * count);
```

[公开内存枚举](uc_memory.md#公开内存枚举)按当前 GUEST 模式决定 `include_high`。`false` 取各块与 `[0, 0x1_0000_0000)` 的非空交集，跨界块仅缩短副本的 `size`。`true` 取全部块。两者保留权限字段，空结果以 `count=0` 交付。PE32+ 枚举使用完整表。显式地址查询与写入按地址选表。

```c
/* 登记读者并加载当前不可变表，返回本次借用；在同一调用帧与 release 配对。
 * 不跨 UC 执行、guest 回调或 HOST/GUEST 切换；VEH 查询不分配、不等待。
 * 普通 snapshot 在持有该表借用时于锁外分配数组并按值复制可见块。 */
static inline const region_index_t * region_table_borrow(void);
/* 结束一次借用，仅递减计数；回收由后续写者完成。 */
static inline void region_table_release(void);
```

## 本构建的表访问

region 的内部对象按承载 ABI 使用原生布局；地址数值保留实际宽度。HOST / GUEST 读写者访问同一存储，GUEST handler 可在真实调用帧中直接发布并回收旧表，无需为数据所有权切换上下文。

## WoW64 扩展的分表与回收

独立 AMD64 目标 [`test_wow64_region`](../../../guide.md#windows-与-wine-功能回归) 同时编译 `memory/region.c` 和 `wow64/memory/region.c`，前者持有低表，后者持有高表。两表均使用该目标链接的 `ucwin_backend` 提供的 `common_alloc` 和 `common_free`。输入的地址和长度都是数值，无需在进程中实际映射相应地址。该目标只覆盖双表元数据，不包含跨位数接入或混合执行。

### 双表元数据接口

PE32 产品使用 4 GiB 分表。低表由原 `region.c` 持有，高表由 AMD64 `wow64/memory/region.c` 持有。当前调用点在表边界分发范围，同位数的表直接调用，另一张表的非空范围经固定 ABI 交付。表内算法与各表的发布及回收独立。跨 ABI 传递完整地址和属性值，调用方取得枚举副本后即可结束表借用。PE32+ 使用本构建的原表。

AMD64 的 VEH 和内存 handler 在当前原生 GUEST 帧借用低表所有者发布的同一数值索引。两种 ABI 共用 `region_low_borrow` 和 `region_low_release`，读者登记后按 32 位地址取得 `region_index_t`，以同一二分算法查询并按值交付。低表所有者保留原生退休链。低表区间的末端限制在 4 GiB。

PE32 初始化先用 `region_init()` 建立低表，再在 AMD64 初始化调用内用 `wow64_amd64_region_init()` 建立高表。`wow64/memory/region.h` 声明实际 ABI 可用的入口，独立 AMD64 测试目标直接调用同组 `wow64_amd64_region_*` 实现。进入写入接口时调用方不持有项目锁。高表版本由 `wow64/memory/region.c` 私有，条目使用 `region_info_t`，查询按值交付。

```c
/* 进程初始化的 AMD64 HOST 入口。 */
void wow64_amd64_region_init(void);
/* wow64/memory/region.h。只消费按 AMD64 布局持有的本机锁。 */
extern void (NTAPI *wow64_amd64_rtl_acquire_lock)(SRWLOCK *);
extern void (NTAPI *wow64_amd64_rtl_release_lock)(SRWLOCK *);

void wow64_call_amd64_region_add(gaddr_t address, uint64_t size, region_execute_t executable);
void wow64_amd64_region_add(gaddr_t address, uint64_t size, region_execute_t executable);
void wow64_call_amd64_region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
void wow64_amd64_region_allocate(gaddr_t address, uint64_t size, DWORD type, region_execute_t executable);
void wow64_call_amd64_region_protect(gaddr_t address, uint64_t size, region_execute_t executable);
void wow64_amd64_region_protect(gaddr_t address, uint64_t size, region_execute_t executable);
void wow64_call_amd64_region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x);
void wow64_amd64_region_track(gaddr_t address, uint64_t size, region_execute_t executable, bool host_x);
void wow64_call_amd64_region_remove(gaddr_t address, uint64_t size);
void wow64_amd64_region_remove(gaddr_t address, uint64_t size);
bool wow64_call_amd64_region_lookup(gaddr_t address, region_info_t * out);
bool wow64_amd64_region_lookup(gaddr_t address, region_info_t * out);
bool wow64_call_amd64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t *out, gaddr_t *stop);
/* AMD64 入口按起址选表；PE32 固定 ABI 调用交付高地址。 */
bool wow64_amd64_region_lookup_span(gaddr_t address, gaddr_t limit, region_info_t *out, gaddr_t *stop);
/* AMD64 HOST 查询高表；独立 AMD64 测试在两张表中按起址分流。 */
uint64_t wow64_amd64_region_access_segment(gaddr_t address, uint64_t size,
    bool * managed, region_execute_t * current_x);
region_info_t * wow64_call_amd64_region_snapshot(bool include_high, uint64_t * count);
region_info_t * wow64_amd64_region_snapshot(bool include_high, uint64_t * count);
```

```c
/* region_table.h：PE32 持有并发布，AMD64 仅在查询期借用。 */
typedef struct region_low_publication {
    _Atomic(uint32_t) address;
    _Atomic(uint64_t) readers;
} region_low_publication_t;
extern region_low_publication_t region_low_publication;
static inline const region_index_t *region_low_borrow(void);
static inline void region_low_release(void);
/* region_table.h。返回从 p 开始的 n 字节中低于 4 GiB 的长度。 */
static inline uint64_t region_low_size(gaddr_t address, uint64_t size);
/* 调用方在本次借用内提供块数组；命中时复制块。缺口止于下块或 limit。 */
static bool region_index_lookup_span(const region_index_t *index,
    gaddr_t address, gaddr_t limit, region_info_t *out, gaddr_t *stop);
static bool table_lookup_span(gaddr_t address, gaddr_t limit, region_info_t *out, gaddr_t *stop);
/* wow64/memory/region.c，AMD64。低表借用在本次调用内结束。 */
static bool wow64_low_lookup_span(gaddr_t address, gaddr_t limit, region_info_t *out, gaddr_t *stop);
```

写入沿用[既有登记动作](#写参数与登记接口)，分表时先交付低段，再交付高段。`region_low_size` 按低表上界与起址之差定位分界。PE32 从 x86 入口直接更新低表，随后只把高段交给 AMD64。AMD64 从本位数入口发起时，通过原 PE32 所有者更新低段，随后直接更新高表。

单地址和区间查询按起址选表。PE32 在 x86 帧直接查询低表，通过固定 ABI 向 AMD64 查询高表。命中时 `region_lookup_span` 返回实际块属性和末端。访问视图在完成系统页查询的 ABI 内读取同一地址所属表，取得 `managed/current_x` 一致的连续长度。两种区间查询的命中段和缺口都止于本表地址域上界。独立 AMD64 测试目标在其同位数的两张表上分流。

`wow64_call_amd64_region_snapshot(false, count)` 直接取得 `region_table_snapshot(false, 0, count)` 的低表快照。枚举两表时，先无锁借用高表，将该版本的块数作为 `tail_count` 传给 `region_table_snapshot(false, tail_count, count)`。低表一次分配整个数组，复制可见块并结束低表借用。随后从同一高表版本按值填入数组尾部，将高表条目计入 `*count`，归还高表借用。

两表只读借用可重叠，各表独立取值，不保证跨表的同一时点视图。输出按地址升序先低后高，跨表相邻块不合并。返回的 `region_info_t` 数组独立于后续变更，由调用方用 `common_free` 释放。

每张表按[发布与回收流程](#region-状态与发布)独立维护根、读者计数、写入叶锁和回收链，锁外构造、本表锁内发布和摘链、锁外释放，不嵌套持锁。

### WoW64 产品的表归属

PE32 产品的地址分界与公开枚举范围如下。

| 受管地址 | 唯一所有者 | 公开枚举可见模式 |
|---|---|---|
| 低于 4 GiB，含 `0xFFFF_FFFF` | PE32 的 `memory/region.c`，沿用上文的表布局 | x86、AMD64 |
| 自 `0x1_0000_0000` 起 | `wow64/memory/region.c`，使用[高地址表私有布局](#双表元数据接口) | AMD64 |

固定原型调用和返回沿当时所属端的原调用链。分表交付范围元数据，分配归属与失效发布由原完成点处理。 [变更失效发布](memory.md#变更失效发布)

```mermaid
flowchart LR
    RANGE["实际生效范围"] -->|低地址部分| LOW["PE32 表"]
    RANGE -->|高地址部分| HIGH["AMD64 表"]
    LOW -->|登记读者后取值| COPY["按地址顺序复制可见块"]
    HIGH -->|仅 AMD64 枚举时取值| COPY
    COPY --> CALLER["uc_memory_regions 消费后 common_free"]
    LOW -->|被替换的版本| L["低表写者在低表读者归零后回收"]
    HIGH -->|被替换的版本| H["高表写者在高表读者归零后回收"]
```

AMD64 读取低表时按 PE32 布局解释，计入低表读者。高表按值交付，PE32 持有的是枚举副本。GUEST 模式切换时两表原地保留。高表版本经已绑定的 x64 ntdll `NtAllocateVirtualMemory` 取得，按原分配基址调用 `NtFreeVirtualMemory` 释放。 [WoW64 资源入口](../runtime.md#wow64-源码与资源入口) · [初始化顺序](../../L3-loader/init.md#初始化顺序)
