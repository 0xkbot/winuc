# 内存、受管范围与执行缓存

memory 统一定义真实分配和 reservation 归属、NX 与影子执行权限、UC 内存接口、实际访存及原子操作，以及变更后的 TB/TLB 同步。Windows 操作、region 元数据和缓存事件分别保留其实际所有者；它们是同一内存执行链的协作职责，不按读写、发布或查询步骤拆成独立文档层。

公开内存、region 和缓存变更接口归 `memory.h`；缓存登记布局及 HOST 消费、GUEST 辅助调用归 `memory_int.h`。region 的发布与读取在 region.c 中共同维护，表根、读者计数、回收链和锁不向模块外暴露。

## 用途

本模块位于执行主线中仿真访存与内存 API 的交接位置：样本指令的取指、读、写与原子访问在此按真实地址模型消费 Windows 页面语义和 region 影子 X；脚本经 UC 内存接口及样本经承载 ABI 受监控内存 API 取得的分配、映射与改权，在此登记归属并发布执行范围；WoW64 的 AMD64 API 沿原生流程执行，不经 handler 发布这些范围。Windows 持有页面提交、读写保护、guard 及文件/section 内容；实际 Windows API 的同原型干预归 [内存 handler](../handler/memory_hook.md)，现场安装和辅助指令归 [context](../context.md)。

| 目标实现 | 本模块内的职责 |
|---|---|
| `src/backend/runtime/memory/memory.c` | 分配归属、权限完成、映像构造准备与关闭释放 |
| `src/backend/runtime/memory/region.c` | 同一范围表的发布、借用、快照与回收 |
| `src/backend/runtime/memory/uc_memory.c` | 公开 UC 内存接口、页面视图和 TEB/共享页改道 |
| `src/backend/runtime/memory/access.c` | 取指归属、访问分类与实际故障 |
| `src/backend/runtime/memory/atomic.c` | 真实原子比较交换及 RMW hook 时序 |
| `src/backend/runtime/memory/cache.c` | 代码变更发布、跨实例通知与所属 HOST 缓存同步 |

### 子文档索引

| 子文档 | 源文件 | 内容 |
|---|---|---|
| 本页 | `memory.c` | 真实内存公共接口、脚本分配归属、映像构造准备、模块级控制流与失败边界 |
| [region](region.md) | `region.c` | 受管范围类型、region 发布与版本、归属登记、拓扑写入与读侧借用 |
| [uc_memory](uc_memory.md) | `uc_memory.c` | 访存总览、UC 内存入口、页面视图、TEB/共享页改道与真实地址访存模型 |
| [access](access.md) | `access.c` | 取指归属判定、页面语义与访问结果 |
| [atomic](atomic.md) | `atomic.c` 及 Unicorn 集成补丁 | 真实比较交换、原子 RMW 时序与集成层声明 |
| [cache](cache.md) | `cache.c` 及 Unicorn 集成补丁 | 代码变更发布、跨实例缓存同步、代码页消费者与页面执行边界 |

## 类型与接口

### 真实内存公共声明

```c
/* memory.h；本线程、无后端锁、非 VEH。系统查询与撤 X 在锁外完成，
 * 实际失败沿原有致命边界处理；不转移资源所有权。 */
bool memory_track_code(gaddr_t p, uint64_t n);

typedef struct memory_mapping memory_mapping_t;
/* 本线程、无项目锁、非 VEH；系统查询/撤 X 实际失败沿 common 致命边界。 */
memory_mapping_t * memory_mapping_prepare(gaddr_t base, uint64_t size);
/* 本次构造线程 HOST、无项目锁/非 VEH；借原保护发布 region 并消费整链所有权，之后调用方不再访问 mapping。 */
void memory_mapping_publish(memory_mapping_t * mapping); /* 消费所有权 */
/* 本次构造线程 HOST、无项目锁/非 VEH；恢复本次原保护并消费整链，实际恢复失败沿 common，不恢复内容字节。 */
void memory_mapping_discard(memory_mapping_t * mapping); /* 消费所有权 */

/* 本线程、非 VEH、无后端锁。每段完成后更新 region。 */
/* owner 仅作归属身份，地址/大小/权限按值输入；实际 Windows 分配失败返回 UC_ERR_MAP，成功范围由 owner 关闭时释放。 */
uc_err memory_script_map(uc_engine * owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* 首选地址分配，供 loader 原始二进制和 Python 鸭子分配方法使用；本线程、非 VEH、无后端锁。
 * *base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址。
 * 成功后输出实际基址；size 为请求字节数，不枚举备用地址。
 * 按 perms 提交并完成 NX/region 登记；取得的 allocation 归 owner，memory_script_close 释放。
 * 最终 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
uc_err memory_script_allocate(uc_engine * owner, gaddr_t * base,
                              uint64_t size, uint32_t perms);
/* 本线程 HOST、无项目锁、非 VEH；逐段 MEM_DECOMMIT，成功返回 UC_ERR_OK，失败 UC_ERR_ARG，不转移 reservation。 */
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
/* Uc 销毁前 HOST 调用，owner 仅作归属键；取得并释放自有记录及 reservation，实际释放失败沿 common。 */
void memory_script_close(uc_engine * owner);
/* GUEST 的 MEM_RELEASE 已成功；本线程、调用方不持项目锁，且不在 VEH 回调中执行。
 * base/size 借用系统实际释放范围，在当前 GUEST 帧直接摘除脚本归属记录、
 * 移除 region 并发布缓存失效后返回，不拆出独立的“仅撤销归属”公共入口。
 * 不再执行 Windows 释放；实际元数据资源失败沿 common 致命边界处理。 */
void memory_release(gaddr_t base, uint64_t size);
/* Windows 改权成功后共用：按完整范围提交 NX／region，并在实际范围发布缓存失效；返回是否撤 X。 */
/* HOST/GUEST 无项目锁、非 VEH；范围/保护按值输入，不取得 Windows 对象；内部 NX 实际失败沿 common，成功发布失效并返回是否撤 X。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
```

```c
/* 按值映射 UC 权限为 Windows 保护；无锁、分配、阻塞或所有权转移。 */
DWORD memory_uc_protection(uint32_t perms);
```

### 脚本归属与映像构造类型

```c
/* 节点及 next 由 memory 的 `reservation_lock` 叶锁保护；Windows 保留状态不复制到节点，节点摘除后锁外释放。
 * GUEST 地址与范围保留数值宽度，owner 和链使用普通原生指针，按其真实成员确定对齐。 */
typedef struct script_reservation {
    gaddr_t base;       /* 实际保留基址；map 写，close/release 消费。 */
    uint64_t size;                  /* 实际保留范围，不复制页提交或保护状态。 */
    uc_engine * owner;     /* map/allocate记录取得分配的Uc；close按它定位并释放，记录须在Uc销毁前清理。 */
    struct script_reservation * next; /* memory 在 `reservation_lock` 内维护的链；close/release 摘除，节点由 memory 锁外释放。 */
} script_reservation_t;
/* loader构造帧持有整链：成功publish后释放；失败discard恢复本次原保护再释放。 */
struct memory_mapping {
    gaddr_t base; /* prepare 记录本次改权区段首址；publish/discard 消费。 */
    uint64_t size; /* 真实系统区段长度，记录只属于本次映像构造。 */
    DWORD protection; /* prepare 读取原保护；publish 提取 X，discard 恢复保护。 */
    memory_mapping_t * next; /* memory 串联构造记录；loader 持链，publish/discard 消费并释放整链。 */
};
```

### 内存元数据内部声明

这些文件私有函数只服务真实 reservation 所有权与构造准备。锁保护的具体字段、借用窗口及锁外系统调用和资源释放按受管范围章节定义，函数分解不增加事务或复制 Windows 页面状态。

```c
/* runtime/memory/memory.c 的文件私有声明。 */
/* 文件私有叶锁：保护脚本 reservation 链的查询、发布与移除。
 * 只保护元数据，系统调用、私有堆分配释放及 region 更新均在锁外；不嵌套其它项目锁。 */
static SRWLOCK reservation_lock;
/* HOST/GUEST 普通调用；owner 为借用身份，base/size 为实际结果；锁外分配节点、`reservation_lock` 内发布，由 close/release 回收。 */
static void script_reservation_add(uc_engine * owner, gaddr_t base, uint64_t size);
/* HOST/GUEST 归属查询；address/end 为本次范围，命中时 next 给出本 owner 已保留段的推进边界，输出不延长记录寿命。 */
static bool script_reservation_segment(uc_engine * owner, gaddr_t address,
                                       gaddr_t end, gaddr_t * next);
/* HOST/GUEST、无项目锁；查询 page 至 end 的实际映射区段，返回推进末尾并输出保护，不取得映射引用。 */
static uint64_t mapped_segment(gaddr_t page, gaddr_t end, DWORD * protection);
```

### 局部常量的匿名枚举

```c
enum { BASE_MASK = 0xFF };
```

## 脚本分配与映像构造

### 脚本分配归属

Windows 不持有“该保留范围由哪个 Uc 取得”的归属；Uc 关闭必须只释放自身取得的范围，因此 memory 模块唯一保存这项归属记录。记录包含实际 `base`、`size`、所属 `uc_engine *owner` 及链表链接，只回答资源归属。owner 直接借用取得该 reservation 的 Uc 身份，map、原始二进制分配及 close 使用同一指针，不经过额外实例对象、不增加 Uc 引用或复制 CPU 状态。Windows 仍持有提交、保护和内容，region 持有样本登记；后端不另存有效页 bitmap 或实例侧副本。`reservation_lock` 仅保护记录的查询、发布与移除，系统调用、私有堆分配释放及 region 更新均在锁外执行。

```mermaid
stateDiagram-v2
    [*] --> 保留: Uc.mem_map 取得真实 reservation，登记 uc_engine *owner
    保留 --> 已提交: 提交请求页，撤 X 并登记 region
    已提交 --> 保留: mem_unmap 撤提交并移除目标 region
    保留 --> 已提交: 同一 Uc 同址或邻页重新提交
    保留 --> [*]: Uc 关闭，按实际 base 整块释放
    已提交 --> [*]: Uc 关闭或样本真实 MEM_RELEASE 成功
```

memory_script_allocate 为 loader 原始二进制及 Python mem_map_ptr/mmio_map 鸭子方法提供同一套 reservation、NX 与 region 归属，不另建分配列表。base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址，不枚举备用地址。成功后按实际基址记录 owner 并将带 X 的页发布为 guest；两次系统请求均不能取得范围时返回 UC_ERR_MAP。loader 写入文件字节后仍由该唯一记录持有资源；构造中的后续 IO 失败或实例关闭均调用 memory_script_close 释放。`uc_mem_map` 的地址和权限契约见[接管内存接口](uc_memory.md#接管内存接口)。

脚本两种分配入口均按系统 allocation granularity 保留范围，只提交本次请求页；归属记录覆盖实际 reservation，后续同一 Uc 可提交其中邻页，不再创建重叠 reservation。

同一保留范围只属于一个实例，后端不建立跨 owner 的子分配协议；地址冲突由真实 Windows 分配结果处理。`mem_unmap` 后，该保留范围尚未释放，外部分配不能占用，同一 owner 可以重新提交。跨保留范围的脚本请求逐段完成，逐段消费实际结果，不增加事务或回滚。新取得且提交失败的 reservation 在失败出口释放；已经完成的提交段保留。

样本真实调用 `VirtualFree`／`VirtualFreeEx`／`NtFreeVirtualMemory` 并成功完成 `MEM_RELEASE` 时，后端同时撤销对应的脚本归属和 region，之后 owner 关闭不会重复释放。同类 `MEM_DECOMMIT` 不改变 reservation 归属。

实例关闭时，memory 直接释放记录中属于该实例的剩余保留范围，不以事前查询或静默跳过代替资源清理；实际释放失败沿后端内部失败边界处理。依据：[VirtualAlloc 的保留粒度与页提交](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)、[VirtualFree 的撤提交与整块释放](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

### 映像构造准备

loader 构造映像使用以下一次性准备接口；不用于普通 API 的事务或回滚。memory 拥有记录布局，loader 仅在本次构造持有其所有权。准备按 Windows 实际区段记录范围及原保护、撤 X，但不修改 region。publish 从原保护取得 X，发布全部记录并消费存储；discard 先恢复本次撤 X 前的保护（恢复 X 带 NO_UPDATE 保留 CFG），再释放记录，不恢复字节。loader 在释放依赖后 discard，最后 FreeLibrary 自己取得的映像引用；外部引用的生命周期继续由 Windows 决定。

## 变更失效发布

失效事件的唯一发布点是实际完成系统内存变更的完成点：系统调用实际成功后，完成函数在系统实际完成的范围上调用一次 `runtime_cache_invalidate`；未完成部分不作为成功变更发布。region 的拓扑写入口只更新范围元数据，不发布失效；cache 事件是 TB/TLB 失效的唯一通知通道，不另设范围版本或轮询。范围跨度超过 `CACHE_RANGE_PAGE_LIMIT` 时由 cache 按全清事件发布，失效成本不随地址跨度或地址空间大小增长；`runtime_cache_sync` 在所属 Uc 的 HOST 执行边界对事件范围失效相交 TB 与对应 TLB，见[代码一致性](cache.md#代码一致性)。

| 实际变更 | 完成点 | 发布范围 |
|---|---|---|
| Protect / 脚本 `uc_mem_protect` | `memory_commit_protection`（含 `memory_track_code` 的缺口登记） | 系统实际完成范围 |
| 分配 / 提交、映射 / 脚本 map | 分配与映射 HOOK 完成点（`region_allocate`、`memory_add_mapped` 之后）与 `runtime_mem_map` | 系统实际完成范围 |
| release / 解除映射 / 脚本 unmap | `memory_release`、解除映射 HOOK 完成点与 `runtime_mem_unmap` | 系统实际完成范围 |
| decommit | 释放 HOOK 完成点与 `runtime_mem_unmap` | 系统实际完成范围；Win32 零长度请求成功后查询并发布完整分配范围，见[释放范围](../handler/memory_hook.md#释放)；不改变 region 表 |
| 显式写入与指令缓存刷新 | 写入与刷新完成点 | 写入或尝试范围，见[代码一致性](cache.md#代码一致性) |

样本仿真 store 与原子写沿 UC 精确 SMC 失效路径，不发布全局失效事件，见[代码一致性](cache.md#代码一致性)。完成点只在系统操作成功后发布，不因失败或未完成部分发布。

## 函数控制流交接图

```mermaid
flowchart TD
    MAP["memory_script_map / memory_script_allocate"] --> WINDOWS["请求真实Windows分配或提交"]
    WINDOWS -->|实际成功| RECORD["记录同一Uc的reservation归属"]
    RECORD --> NX["按请求权限处理NX并发布region"]
    NX --> RETURN["返回实际分配结果"]
    PREP["memory_mapping_prepare"] --> HOLD["保存本次实际区段与原保护，撤X但不发布region"]
    HOLD --> PUBLISH["memory_mapping_publish：发布并消费记录"]
    HOLD --> DISCARD["memory_mapping_discard：恢复本次原保护并消费记录"]
    CLOSE["memory_script_close / 实际release完成"] --> REMOVE["按实际归属和范围回收自有资源、移除region<br/>完成点发布 runtime_cache_invalidate"]
    CHANGE["实际完成的内存变更：Protect / 分配 / 映射 / release / 解除映射 / decommit"] --> INVALIDATE["完成点：runtime_cache_invalidate(系统实际完成范围)<br/>→ 所属 HOST runtime_cache_sync 失效相交 TB 与对应 TLB"]
```

Windows 分配通过 `memory_script_*` 与真实 Windows 请求交互；handler 侧的同原型入口及结果消费见[内存函数控制流交接图](../handler/memory_hook.md#内存函数控制流交接图)。

## 失败边界

| 实际失败 | 处理与边界 |
|---|---|
| Windows 分配、改权、释放、映射或查询失败 | 原参数、失败与原返回值由 Windows 决定并交样本；handler 不提交 region、NX 或脚本归属，见[内存 API 处理](../handler/memory_hook.md#内存-api-处理) |
| 样本内存 API（VirtualQuery(Ex)、NtQueryVirtualMemory 等）自身失败或异常 | 保留原结果；异常由 Windows 与样本处理，不转为 guest AV 或后端 fatal |
| 我方撤 X、恢复保护或维持 NX 实际失败 | 沿内部致命边界（[common 致命终止](../../L1-common/trace.md#致命终止)）终止，不伪装为样本失败 |
| 内部元数据分配（region 表、脚本归属节点、缓存事件、构造记录）失败 | 沿 common 致命边界；不保留半发布表，已完成的 Windows 变更不回滚 |
| region 发布 CAS 冲突 | 结束本轮借用、锁外释放 fresh 后重新构造，不丢失另一写者更新 |
| 页状态查询、内部查询或内部读取失败 | 后端缺陷，沿地址来源和有效期修复；不作为页面语义结果、不缓存为 guard/NOACCESS 结论、不并入范围为空或默认值（真实 guard/NOACCESS 页面语义本身仍按 Windows 处理） |
| UC 自身判定的取指或访存故障 | 先沿原 UC hook；未消费时按样本现场投递 Windows，见[页面语义](access.md#页面语义) |
| Windows 页面保护、guard、未提交或保留页的实际访问 | GUEST 实际访问先交 Windows；系统修复后继续，最终未处理且进入标准未处理回调才通知 UC，不属于后端资源失败 |
| GUEST 原生代码、原子操作产生的异常 | Windows/Wine 原分派；不捕获、不改码、不改 PC、不另设终止分支 |
| UC 内存接口的访问、映射、改权失败 | 按原型返回对应 `UC_ERR_*`（如 `UC_ERR_MAP`、`UC_ERR_ARG`、`UC_ERR_*_PROT`）；已完成段或已复制前缀保留，不回滚 |
| 写入后原生指令缓存刷新失败 | `runtime_mem_access` 返回 `UC_ERR_WRITE_UNMAPPED`，不回滚已写字节或已发生的 TB 失效 |
| 翻译缓存（TB/TLB）操作 | 沿 Unicorn 原有缓存流程；不读取代码字节作一致性比对，普通 API 返回不触发全量核对 |
