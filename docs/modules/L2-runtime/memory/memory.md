# 内存、受管范围与执行缓存

## 用途

WinUc 的访存消费 Windows 的实际页面状态与 region 的样本执行权限。`memory.h` 交付脚本分配、映像准备和实际内存变更的完成接口。原生入口由各实际 ABI 的 handler 调用，按系统实际完成范围交付 NX、region 和缓存失效。 [内存 handler](../handler/memory_hook.md) · [函数控制流交接图](#函数控制流交接图)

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
NTSTATUS memory_query_information(gaddr_t address, MEMORY_BASIC_INFORMATION64 *result);
/* memory.h 共源，把成功查询取得的本机 SDK 字段交付为完整宽度。 */
static inline MEMORY_BASIC_INFORMATION64 memory_information_widen(const MEMORY_BASIC_INFORMATION *info);
/* 已知的内部页面查询失败在此记录并终止。 */
void memory_require_query(NTSTATUS status);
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

/* Windows 已成功建立本进程视图；逐段登记和撤 X，最后发布一次视图范围失效。 */
void memory_commit_mapping(gaddr_t base, uint64_t size);
/* Win32 已交付视图地址；遍历实际分配的每个区段并发布，映像以 SizeOfImage 为界。 */
void memory_commit_mapped_view(gaddr_t address);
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
```

### 变更完成的共源实现

`memory.c` 和 PE32 的 AMD64 内存 handler 按实际 ABI 编译 `memory_commit.h`，各自提供系统查询和改权入口，共用执行分类、撤 X、登记和失效发布的完成逻辑。缓存与 region 仍由各自的所有者维护。 [变更失效发布](#变更失效发布)

实际映射完成后在当前调用帧内按系统区段登记，映像视图采用 `SizeOfImage`。Win32 入口交付返回地址，普通视图从实测 `AllocationBase` 逐段推进到分配边界。NT 入口交付系统回写的范围。两路把本次页查询取得的保护与范围交给同一个单段操作，先发布 region，再撤 X，最后对整个视图发布一次缓存失效。跨装载步骤的构造沿[映像撤 X 与发布](#映像撤-x-与发布)。`PAGE_EXECUTE` 撤 X 后使用 `PAGE_READONLY` 供 HOST 取字节，region 保留执行分类供查询还原。guard、未提交和不可访问状态按[页面语义](access.md#页面语义)处理。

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

后续访问和解除映射使用实际分配地址。loader 的 raw 文件 IO 失败沿 `memory_script_close` 清理。PE32 的 AMD64 `NtFreeVirtualMemory` 释放成功后，经固定原型把完整实际区间交给 PE32 的 `memory_release`。 [接管内存接口](uc_memory.md#接管内存接口) · [VirtualAlloc](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc) · [VirtualFree](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)

### 映像撤 X 与发布

准备记录保存撤 X 前的实际保护。discard 恢复 X 时使用 `PAGE_TARGETS_NO_UPDATE` 保留 CFG，准备和恢复都只操作保护。已匹配 DLL 的装载通知在同一 GUEST 帧完成准备和发布，卸载后撤销 region 并发布失效。

对仍可执行的驻留 DLL，名单新增使用 `memory_commit_mapping`。它按实际保护逐段先登记 region，再撤掉真实 X，使原生线程在变更期间触发的我方 NX 可由 VEH 认领。整个映像处理完成后发布缓存失效。 [驻留映像发布](../../L0-patches/unicorn/module-monitoring.md#驻留映像发布)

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

完成点以 Windows 实际交付的范围为输入。映射和提交可逐段完成，失败段沿对应接口返回。变更的发布与消费见下图。 [缓存同步控制流](cache.md#缓存同步控制流)

### 函数控制流交接图

```mermaid
flowchart TD
    SYSTEM["原 Windows 内存操作成功<br/>UC、loader 或 handler 交付实际范围"] --> CHANGE["完成点处理 NX 或归属变化<br/>region 接收范围元数据"]
    CHANGE --> RANGE["runtime_cache_invalidate<br/>发布范围事件"]
    WRITE["公开 UC 内存写入<br/>使用本次实际尝试区段"] --> RANGE
    FLUSH["受监控的本进程指令缓存刷新成功"] -->|私有内存范围| RANGE
    FLUSH -->|整进程或 section 映射| ALL["runtime_cache_flush<br/>发布全清事件"]
    RANGE --> SYNC["所属 Uc 的 HOST 调用 runtime_cache_sync<br/>按一批事件失效 TB、全清 TLB"]
    ALL --> SYNC
```

| 实际变更 | 完成点与发布范围 |
|---|---|
| 改权、分配或视图映射 | `memory_commit_protection`、`memory_commit_allocation`、`memory_commit_mapping` 或 `memory_commit_mapped_view`，完成整个实际区间后发布一次 |
| loader 或 DLL 装载通知交付映像 | `memory_mapping_publish`，按准备记录逐段登记和发布 |
| release、解除映射或 Uc 关闭 | `memory_release`、解除映射 handler 或 `memory_script_close`，移除对应 region，按已释放范围发布 |
| 脚本 `mem_unmap` | `memory_script_unmap`，逐段取消提交，移除成功段的 region 并发布，reservation 保留 |
| 样本原生 decommit | 释放 handler 按实际完成范围发布，保留 region。Win32 零长度请求成功后发布完整分配范围。 [释放范围](../handler/memory_hook.md#释放) |

仿真 store 和原子写由 Unicorn 精确 SMC 路径消费。显式写入与指令缓存刷新的返回边界，以及大范围折叠为全清的规则见 [代码一致性](cache.md#代码一致性)。

## 失败边界

| 实际失败 | 处理与边界 |
|---|---|
| Windows 分配、改权、释放、映射或查询失败 | 原参数、失败与原返回值由 Windows 决定并交样本；handler 不提交 region、NX 或脚本归属，见[内存 API 处理](../handler/memory_hook.md#内存-api-处理) |
| 样本内存 API（VirtualQuery(Ex)、NtQueryVirtualMemory 等）自身失败或异常 | 保留原结果；异常由 Windows 与样本处理，不转为 guest AV 或后端 fatal |
| 我方撤 X、恢复保护或维持 NX 实际失败 | 沿内部致命边界（[common 致命终止](../../L1-common/trace.md#致命终止)）终止，不伪装为样本失败 |
| 内部元数据分配（region 表、脚本归属节点、缓存事件、构造记录）失败 | 沿 common 致命边界；不保留半发布表，已完成的 Windows 变更不回滚 |
| region 发布 CAS 冲突 | 按[表发布与回收](region.md#region-状态与发布)重新构造 |
| 仿真取指、访存拒绝或实际 guard | 按[页面语义](access.md#页面语义)区分原 UC hook、样本故障投递和 Windows 的原生现场。内部查询或读取失败沿后端地址来源与有效期修复 |
| GUEST 原生代码、原子操作产生的异常 | 使用系统当场取得的现场，沿 Windows/Wine 原分派 |
| UC 内存接口的访问、映射、改权失败 | 按原型返回对应 `UC_ERR_*`。系统拒绝查询调用方地址时，读写返回对应未映射错误，解除映射返回 `UC_ERR_ARG`。已完成段或已复制前缀保留 |
| 写入后原生指令缓存刷新失败 | `uc_memory_access` 返回 `UC_ERR_WRITE_UNMAPPED`，不回滚已写字节或已发生的 TB 失效 |
| 翻译缓存操作 | 按实际变更和所属 HOST 的消费点应用原 Unicorn 缓存流程。 [缓存同步](cache.md#缓存同步控制流) |
