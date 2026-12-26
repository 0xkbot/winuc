# 内存、受管范围与执行缓存

memory 统一定义真实分配和 reservation 归属、NX 与影子执行权限、UC 内存接口、实际访存及原子操作，以及变更后的 TB/TLB 同步。Windows 操作、region 元数据和缓存事件分别保留其实际所有者；它们是同一内存执行链的协作职责，不按读写、发布或查询步骤拆成独立文档层。

内存分配、映射和权限交付归 `memory.h`。region、缓存、访存、原子操作和 Unicorn 内存入口分别由所属头文件交付。region 的发布与读取在 region.c 中共同维护，表根、读者计数、回收链和锁不向模块外暴露。

## 用途

样本指令的取指、读、写及原子访问使用 Windows 的实际页面语义和 region 的样本执行权限。UC 内存入口及受监控内存 API 在实际分配、映射与改权完成后登记范围。WoW64 的 AMD64 内存 handler 调用本位数原生 NT 入口，随后按实际范围交付 region 和缓存更新。Windows 持有页面提交、读写保护、guard 及文件映射内容。 [内存 handler](../handler/memory_hook.md) [同位数交接](../context.md)

| 目标实现 | 本模块内的职责 |
|---|---|
| `src/backend/runtime/memory/memory.c` | 分配归属、权限完成、映像构造准备与关闭释放 |
| `src/backend/runtime/memory/region.c` | 同一范围表的发布、借用、快照与回收 |
| `src/backend/runtime/memory/uc_memory.c` | 公开 UC 内存接口、连续区间查询和 TEB/共享页改道 |
| `src/backend/runtime/memory/access.c` | GUEST 实际读写、故障及上下文交接 |
| `src/backend/runtime/memory/atomic.c` | 真实原子比较交换及 RMW hook 时序 |
| `src/backend/runtime/memory/cache.c` | 代码变更发布、跨实例通知与所属 HOST 缓存同步 |

### 子文档索引

| 子文档 | 源文件 | 内容 |
|---|---|---|
| 本页 | `memory.c` | 真实内存公共接口、脚本分配归属、映像构造准备、模块级控制流与失败边界 |
| [region](region.md) | `region.c` | 受管范围类型、region 发布与版本、归属登记、拓扑写入与读侧借用 |
| [uc_memory](uc_memory.md) | `uc_memory.c` | 访存总览、UC 内存入口、区间访问视图、TEB/共享页改道与真实地址访存模型 |
| [access](access.md) | `access.c` | 取指交接、页面语义与实际访问 |
| [atomic](atomic.md) | `atomic.c` 及 Unicorn 集成补丁 | 真实比较交换、原子 RMW 时序与集成层声明 |
| [cache](cache.md) | `cache.c` 及 Unicorn 集成补丁 | 代码变更发布、跨实例缓存同步、代码页消费者与页面执行边界 |

## 类型与接口

### 真实内存公共声明

真实页面查询按地址交付 Windows 信息。读写调用通过借用的 HOST 缓冲区复制具有相应访问权限的真实地址字节。

```c
void memory_query_information(gaddr_t address, MEMORY_BASIC_INFORMATION64 *result);
void memory_read(gaddr_t address, void *bytes, uint64_t size);
void memory_write(gaddr_t address, const void *bytes, uint64_t size);
```

```c
typedef struct memory_mapping memory_mapping_t;
/* 本线程、无项目锁、非 VEH；系统查询/撤 X 实际失败沿 common 致命边界。 */
memory_mapping_t * memory_mapping_prepare(gaddr_t base, uint64_t size);
/* 本次构造 HOST 或 GUEST 装载通知帧，无项目锁、非 VEH；消费 mapping 整链。 */
void memory_mapping_publish(memory_mapping_t * mapping);
/* 本次构造 HOST，无项目锁、非 VEH；消费 mapping 整链，保护恢复失败沿 common。 */
void memory_mapping_discard(memory_mapping_t * mapping);

/* Windows 已成功建立本进程视图；按系统区段撤 X、登记并发布一次实际视图范围失效。 */
void memory_commit_mapping(gaddr_t base, uint64_t size);
/* Windows 已成功保留或提交给定范围；完成撤 X、region 和缓存发布，返回是否撤 X。 */
bool memory_commit_allocation(gaddr_t base, uint64_t size, DWORD type, DWORD protection);

/* 本线程、非 VEH、无后端锁。固定地址为 0 或 Windows 分配失败时返回 UC_ERR_MAP。 */
uc_err memory_script_map(uc_engine * owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* 首选地址分配，供 loader 原始二进制和 Python 鸭子分配方法使用；本线程、非 VEH、无后端锁。
 * *base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址。
 * 成功后输出实际基址；size 为请求字节数，不枚举备用地址。
 * PE32 的完整首选范围由当前可寻址的 HOST 入口请求；Windows 默认选址使用承载 ABI。
 * 按 perms 提交并完成 NX/region 登记。
 * 最终 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
uc_err memory_script_allocate(uc_engine * owner, gaddr_t * base,
                              uint64_t size, uint32_t perms);
/* 本线程 HOST、无项目锁、非 VEH；逐段 MEM_DECOMMIT，成功返回 UC_ERR_OK，失败 UC_ERR_ARG，不转移 reservation。 */
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
/* Uc 销毁前 HOST 调用；实际释放失败沿 common。 */
void memory_script_close(uc_engine * owner);
/* GUEST 的 MEM_RELEASE 已成功；本线程、调用方不持项目锁，且不在 VEH 回调中执行。
 * base/size 为系统实际释放范围；归属及失效处理见脚本分配归属图。
 * 不再执行 Windows 释放；实际元数据资源失败沿 common 致命边界处理。 */
void memory_release(gaddr_t base, uint64_t size);
/* Windows 改权成功后共用：按完整范围提交 NX／region，并在实际范围发布缓存失效；返回是否撤 X。 */
/* HOST/GUEST 无项目锁、非 VEH；范围/保护按值输入，不取得 Windows 对象；内部 NX 实际失败沿 common，成功发布失效并返回是否撤 X。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
/* Windows 已成功改权；在发布前取得旧分类，完成后改写样本的旧保护视图并记录实际干预。 */
void memory_commit_protection_result(const char *name, gaddr_t base, uint64_t size,
    DWORD protection, DWORD *previous);
```

```c
/* 将 UC 权限映射为 Windows 保护。 */
DWORD memory_uc_protection(uint32_t perms);
```

### 脚本归属与映像构造类型

```c
/* 节点及 next 由 memory 的 `reservation_lock` 叶锁保护；Windows 保留状态不复制到节点，节点摘除后锁外释放。
 * GUEST 地址与范围保留数值宽度，owner 和链使用普通原生指针，按其真实成员确定对齐。 */
typedef struct script_reservation {
    gaddr_t base;       /* 实际保留基址。 */
    uint64_t size;                  /* 实际保留范围，不复制页提交或保护状态。 */
    uc_engine * owner;
    struct script_reservation * next;
} script_reservation_t;
struct memory_mapping {
    gaddr_t base;
    uint64_t size; /* 系统区段长度。 */
    DWORD protection; /* prepare 读取原保护；publish 提取 X，discard 恢复保护。 */
    memory_mapping_t * next;
};
```

### 内存元数据内部声明

reservation_lock 只保护归属元数据；Windows 调用、堆分配释放及 region 更新均在锁外执行。

```c
/* runtime/memory/memory.c 的文件私有声明。 */
/* 文件私有叶锁：保护脚本 reservation 链的查询、发布与移除。
 * 只保护元数据，系统调用、私有堆分配释放及 region 更新均在锁外；不嵌套其它项目锁。 */
static SRWLOCK reservation_lock;
/* base/size 为实际分配结果，owner 为归属键。 */
static void script_reservation_add(uc_engine * owner, gaddr_t base, uint64_t size);
/* HOST/GUEST 归属查询；address/end 为本次范围，命中时 next 给出本 owner 已保留段的推进边界，输出不延长记录寿命。 */
static bool script_reservation_segment(uc_engine * owner, gaddr_t address,
                                       gaddr_t end, gaddr_t * next);
/* HOST/GUEST、无项目锁；查询 page 至 end 的实际映射区段，返回推进末尾并输出保护，不取得映射引用。 */
static uint64_t mapped_segment(gaddr_t page, gaddr_t end, DWORD * protection);
```

### 变更完成的共源实现

`memory_commit.h` 在 `memory.c` 和 PE32 的 AMD64 内存 handler 中按实际 ABI 编译。它消费 Windows 已成功建立的范围，按实际保护确定执行分类、完成撤 X 与 region 登记，并在完整操作完成后发布一次缓存事件。两边使用本次 ABI 的系统基本查询及改权入口，region 与缓存继续归原所有者。

已成功的视图在调用帧内按实际系统区段登记，映像视图采用 `SizeOfImage`。loader 构造跨装载步骤，需要在发布前保留可恢复的保护链，因此继续使用 `memory_mapping_prepare`、`memory_mapping_publish` 和 `memory_mapping_discard`。两条路径共用撤 X 的保护转换。`PAGE_EXECUTE` 使用 `PAGE_READONLY` 供 HOST 取字节，原执行分类保存在 region，查询仍呈现 `PAGE_EXECUTE`。真实 guard、未提交和不可访问状态继续按实际页面语义处理。

```c
/* memory.h：请求保护、撤 X 和可见值转换。 */
static inline region_execute_t memory_region_execute(DWORD protection);
static inline DWORD memory_nx_protection(DWORD protection);
static inline DWORD memory_guest_protection(DWORD protection, region_execute_t executable);

/* memory.c 和 wow64/handler/memory_hook.c：当前 ABI 实际改权，失败经本处诊断终止。 */
static void memory_remove_x(gaddr_t base, uint64_t size, DWORD protection);

/* AMD64 原生 handler 编译同一份完成实现的文件私有入口。 */
static bool memory_commit_native_allocation(gaddr_t base, uint64_t size, DWORD type, DWORD protection);
static bool memory_commit_native_protection(gaddr_t base, uint64_t size, DWORD protection);
static void memory_commit_native_protection_result(const char *name, gaddr_t base, uint64_t size,
    DWORD protection, DWORD *previous);
static void memory_commit_native_mapping(gaddr_t base, uint64_t size);
```

## 脚本分配与映像构造

### 脚本分配归属

Windows 不记录 reservation 所属的 Uc，memory 因此保存实际 base、size 和 owner；页面提交、保护及内容仍以 Windows 为准。reservation 按系统 allocation granularity 保留，只提交请求页；同一 owner 可提交其中邻页。固定地址映射要求非零地址，Windows 将空地址用于自动选址。地址冲突由真实分配结果决定，跨 reservation 请求逐段消费实际结果，已经完成的提交段保留。

```mermaid
flowchart TD
    MAP["memory_script_map：固定地址"] -->|地址为 0| MAP_ERROR["返回 UC_ERR_MAP"]
    MAP -->|非零地址| WIN["取得 reservation"]
    ALLOCATE["memory_script_allocate：首选或由 Windows 选址"] --> WIN
    WIN -->|本次新取得或同 owner 已持有| COMMIT["提交请求页"]
    WIN -->|系统实际分配失败| MAP_ERROR
    COMMIT -->|新 reservation 提交成功| ADD["锁外分配 script_reservation_t<br/>reservation_lock 内记录 base / size / owner"]
    ADD --> NX["处理 NX、登记 region<br/>完成点发布范围失效"]
    COMMIT -->|已有 reservation 提交成功| NX
    COMMIT -->|提交失败| FAIL["释放本次新取得的 reservation<br/>返回 UC_ERR_MAP，保留先前已完成段"]
    NX --> LIVE["memory 持有归属记录<br/>owner 借用 Uc 身份，须在 Uc 销毁前清理"]
    LIVE -->|mem_unmap| DECOMMIT["MEM_DECOMMIT、移除目标 region<br/>发布范围失效，保留 reservation 与归属"]
    DECOMMIT -->|同 owner 重新提交| COMMIT
    LIVE -->|Uc 关闭| CLOSE["memory_script_close<br/>锁内摘除 owner 记录<br/>锁外释放剩余 reservation 与节点"]
    LIVE -->|样本 MEM_RELEASE 已成功| RELEASE["memory_release<br/>摘除归属、移除 region、发布失效<br/>锁外释放节点，后续 close 不再释放该范围"]
    LIVE -->|样本 MEM_DECOMMIT| KEEP["保留 reservation 归属和 region<br/>完成点发布范围失效"]
```

分配结果是后续访问和解除映射的地址来源，loader 的 raw 文件 IO 失败同样由 `memory_script_close` 清理。PE32 的 AMD64 `NtFreeVirtualMemory` 实际释放成功后，经固定原型将系统返回的完整区间交给原 PE32 `memory_release`。该调用一次完成脚本归属摘除、region 移除及缓存失效。释放实际失败沿后端内部失败边界处理。 [接管内存接口](uc_memory.md#接管内存接口) [VirtualAlloc](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc) [VirtualFree](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)

### 映像撤 X 与发布

准备记录保存本次映像撤 X 前的实际保护。loader 构造过程持有准备记录，成功后发布，失败时 discard 使用 `PAGE_TARGETS_NO_UPDATE` 恢复 X 并保留 CFG。内容字节保持不变。GUEST 装载通知对已匹配的 DLL 在同一通知帧内准备并立即发布，卸载后撤销 region 和缓存。

```mermaid
flowchart LR
    PREP["memory_mapping_prepare<br/>在项目锁外按系统区段保存原保护并撤 X"] --> HOLD["loader 构造帧持有整链"]
    HOLD -->|构造成功| PUB["memory_mapping_publish<br/>从原保护取得 X、发布 region<br/>消费并释放整链"]
    PREP -->|GUEST 装载匹配的 DLL| PUB
    HOLD -->|失败 / 展开| DEPS["loader 先释放已取得依赖"]
    DEPS --> DISCARD["memory_mapping_discard<br/>恢复本次原保护，消费并释放整链"]
    DISCARD --> IMAGE["loader 归还自身映像引用<br/>Windows 维护外部引用"]
```

## 变更失效发布

系统调用实际成功后，完成函数在系统实际完成的范围上调用一次 `runtime_cache_invalidate`。region 的拓扑写入口只更新范围元数据，TB/TLB 通过该事件获知系统内存变更。`runtime_cache_sync` 在所属 Uc 的 HOST 执行边界按范围失效相交 TB，消费这一批事件后全清该 Uc 的 TLB。跨度超过 `CACHE_RANGE_PAGE_LIMIT` 的事件还会全清 TB，见[代码一致性](cache.md#代码一致性)。

| 实际变更 | 完成点 | 发布范围 |
|---|---|---|
| Protect / 脚本 `uc_mem_protect` | `memory_commit_protection` | 系统实际完成范围 |
| 分配 / 提交、映射 / 脚本 map | `memory_commit_allocation`、`memory_commit_mapping` 与 loader 发布映像的完成点 | 系统实际完成范围 |
| release / 解除映射 | `memory_release`、解除映射 HOOK 完成点 | 系统实际完成范围，移除 region 登记 |
| 脚本 `mem_unmap` | `uc_memory_unmap` → `memory_script_unmap` | 每段成功 decommit 的范围同步移除 region 登记，reservation 继续归属原 Uc |
| 样本原生 decommit | 释放 HOOK 完成点 | 发布系统实际完成范围，保留 region 登记。Win32 零长度请求成功后查询并发布完整分配范围，见[释放范围](../handler/memory_hook.md#释放) |
| 显式写入与指令缓存刷新 | 写入与刷新完成点 | 写入或尝试范围，见[代码一致性](cache.md#代码一致性) |

样本仿真 store 与原子写沿 UC 精确 SMC 失效路径，不发布全局失效事件，见[代码一致性](cache.md#代码一致性)。完成点只在系统操作成功后发布，不因失败或未完成部分发布。

## 函数控制流交接图

```mermaid
flowchart TD
    SCRIPT["脚本分配与构造<br/>取得 / 交付 / 释放见上方资源图"] --> CHANGE
    HANDLER["原 Windows 内存 API 实际完成"] --> CHANGE["memory 的权限 / 归属完成点"]
    CHANGE --> META["NX 及 region 更新<br/>region 只维护范围元数据"]
    META --> INVALIDATE["runtime_cache_invalidate<br/>仅发布系统实际完成范围"]
    INVALIDATE --> SYNC["所属 Uc 的 HOST 执行边界<br/>runtime_cache_sync 按事件失效 TB、全清 TLB"]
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
| 确定拒绝的仿真访问 | 原 UC hook 未消费后，用 GUEST 原指令现场交付 Windows |
| guard 的实际访问 | 系统处理页面状态和原生异常，正常完成后交付实际结果 |
| GUEST 原生代码、原子操作产生的异常 | Windows/Wine 原分派；不捕获、不改码、不改 PC、不另设终止分支 |
| UC 内存接口的访问、映射、改权失败 | 按原型返回对应 `UC_ERR_*`（如 `UC_ERR_MAP`、`UC_ERR_ARG`、`UC_ERR_*_PROT`）；已完成段或已复制前缀保留，不回滚 |
| 写入后原生指令缓存刷新失败 | `uc_memory_access` 返回 `UC_ERR_WRITE_UNMAPPED`，不回滚已写字节或已发生的 TB 失效 |
| 翻译缓存（TB/TLB）操作 | 沿 Unicorn 原有缓存流程；不读取代码字节作一致性比对，普通 API 返回不触发全量核对 |
