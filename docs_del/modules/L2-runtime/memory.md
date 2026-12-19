# 内存、受管范围与执行缓存

memory 统一定义真实分配和 reservation 归属、NX 与影子执行权限、UC 内存接口、实际访存及原子操作，以及变更后的 TB/TLB 同步。Windows 操作、region 元数据和缓存事件分别保留其实际所有者；它们是同一内存执行链的协作职责，不按读写、发布或查询步骤拆成独立文档层。

| 目标实现 | 本模块内的职责 |
|---|---|
| memory/memory.c | 分配归属、权限完成、映像构造准备与关闭释放 |
| memory/region.c、region_read.c | 同一范围表的发布、借用、快照与回收 |
| memory/uc_memory.c | 公开 UC 内存接口、页面视图和 TEB/共享页改道 |
| memory/access.c | 取指归属、访问分类与实际故障 |
| memory/atomic.c | 真实原子比较交换及 RMW hook 时序 |
| memory/cache.c | 代码变更发布、跨实例通知与所属 HOST 缓存同步 |

完整声明与执行约束按下文章节连续维护；实际系统 API 干预归 [内存 handler](handler/memory_hook.md)，现场安装和辅助指令归 [context](context.md)。

[分配归属](#脚本分配归属) · [范围发布](#受管范围与发布) · [UC 内存](#uc-内存入口与页面视图) · [访问故障](#指令访问与故障) · [原子操作](#原子读改写) · [缓存同步](#代码变更与缓存同步)

## 类型与接口

### 真实内存公共声明

```c
/* runtime.h；本线程、无后端锁、非 VEH。系统查询与撤 X 在锁外完成，
 * 实际失败沿原有致命边界处理；不转移资源所有权。 */
bool memory_track_code(gaddr_t p, uint64_t n);
```


```c
typedef struct memory_mapping memory_mapping_t;
/* 本线程、无项目锁、非 VEH；系统查询/撤 X 实际失败沿 common 致命边界。 */
memory_mapping_t * __ptr64 memory_mapping_prepare(gaddr_t base, uint64_t size);
/* 本次构造线程 HOST、无项目锁/非 VEH；借原保护发布 region 并消费整链所有权，之后调用方不再访问 mapping。 */
void memory_mapping_publish(memory_mapping_t * __ptr64 mapping); /* 消费所有权 */
/* 本次构造线程 HOST、无项目锁/非 VEH；恢复本次原保护并消费整链，实际恢复失败沿 common，不恢复内容字节。 */
void memory_mapping_discard(memory_mapping_t * __ptr64 mapping); /* 消费所有权 */
```


```c
/* 本线程、非 VEH、无后端锁。每段完成后更新 region。 */
/* owner 仅作归属身份，地址/大小/权限按值输入；实际 Windows 分配失败返回 UC_ERR_MAP，成功范围由 owner 关闭时释放。 */
uc_err memory_script_map(uc_engine * __ptr64 owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* 首选地址分配，供 loader 原始二进制和 Python 鸭子分配方法使用；本线程、非 VEH、无后端锁。
 * *base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址。
 * 成功后输出实际基址；size 为请求字节数，不枚举备用地址。
 * 按 perms 提交并完成 NX/region 登记；取得的 allocation 归 owner，memory_script_close 释放。
 * 最终 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
uc_err memory_script_allocate(uc_engine * __ptr64 owner, gaddr_t * __ptr64 base,
                              uint64_t size, uint32_t perms);
/* 本线程 HOST、无项目锁、非 VEH；逐段 MEM_DECOMMIT，成功返回 UC_ERR_OK，失败 UC_ERR_ARG，不转移 reservation。 */
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
/* Uc 销毁前 HOST 调用，owner 仅作归属键；取得并释放自有记录及 reservation，实际释放失败沿 common。 */
void memory_script_close(uc_engine * __ptr64 owner);
/* GUEST 的 MEM_RELEASE 已成功；本线程、调用方不持项目锁，且不在 VEH 回调中执行。
 * base/size 借用系统实际释放范围，在当前 GUEST 帧直接摘除脚本归属记录、
 * 移除 region 并发布缓存失效后返回，不拆出独立的“仅撤销归属”公共入口。
 * 不再执行 Windows 释放；实际元数据资源失败沿 common 致命边界处理。 */
void memory_release(gaddr_t base, uint64_t size);
/* Windows 改权成功后共用：按完整范围提交 NX／region，返回是否撤 X。 */
/* HOST/GUEST 无项目锁、非 VEH；范围/保护按值输入，不取得 Windows 对象；内部 NX 实际失败沿 common，成功返回是否撤 X。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
```


```c
/* 按值映射 UC 权限为 Windows 保护；无锁、分配、阻塞或所有权转移。 */
DWORD memory_uc_protection(uint32_t perms);
```

## 声明、实现与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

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
    CLOSE["memory_script_close / 实际release完成"] --> REMOVE["按实际归属和范围回收自有资源、移除region并发布变化"]
```

Windows reservation 是保留的真实地址范围；region 保存 Windows 页面属性无法表达的样本执行归属和被我方 NX 隐去的执行权限。页面提交与内容仍归 Windows，缓存失效由 [cache.c](#代码一致性)消费实际变化。UC读写和映射入口见 [uc_memory.c](#uc-内存入口与页面视图)。

### 登记范围推进

`memory_track_code` 在 Protect 成功后执行；请求范围允许混有已登记块与未登记页。

Protect 原请求完整成功后，`memory_commit_protection` 先对实际结果范围调用一次 `region_protect`，更新已有块的 `current_x`。该动作保留 `allocation_x` 和 `host_x`，不登记缺口；随后才逐段处理需要撤 X 或新增登记的部分，不重复提交已有块。即使 X 没有改变，本次读写权限的实际变化仍须推进版本，使后续 TLB 使用新的页面视图。

分配 HOOK 在本帧普通调用 region_allocate，完成本次元数据发布，不切回 HOST。仅提交路径先对完整实际范围调用一次 region_protect，只更新既有块的 current_x；随后遍历跳过既有块，仅对缺口调用 region_add。含 MEM_RESERVE 的新保留范围仍直接 region_add，现有块的 allocation_x / host_x 不由仅提交路径覆盖。撤 X、CFG 与原调用失败边界见 [分配](handler/memory_hook.md#分配)。

返回值只表示本次是否真实执行撤 X。仅登记保留宿主 X 的映像页、跳过已登记块或没有可执行缺口时返回 false；Protect 完成点合并该实际结果决定撤 X 诊断。页面分类、保护策略与 region 发布不由该返回值改变。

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

### 映像构造准备

loader 构造映像使用以下一次性准备接口；不用于普通 API 的事务或回滚。memory 拥有记录布局，loader 仅在本次构造持有其所有权。准备按 Windows 实际区段记录范围及原保护、撤 X，但不修改 region。publish 从原保护取得 X，发布全部记录并消费存储；discard 先恢复本次撤 X 前的保护（恢复 X 带 NO_UPDATE 保留 CFG），再释放记录，不恢复字节。loader 在释放依赖后 discard，最后 FreeLibrary 自己取得的映像引用；外部引用的生命周期继续由 Windows 决定。

### 脚本分配归属

Windows 不持有“该保留范围由哪个 Uc 取得”的归属；Uc 关闭必须只释放自身取得的范围，因此 memory 模块唯一保存这项归属记录。记录包含实际 `base`、`size`、所属 `uc_engine *owner` 及链表链接，只回答资源归属。owner 直接借用取得该 reservation 的 Uc 身份，map、原始二进制分配及 close 使用同一指针，不经过额外实例对象、不增加 Uc 引用或复制 CPU 状态。Windows 仍持有提交、保护和内容，region 持有样本登记；后端不另存有效页 bitmap 或实例侧副本。`region_lock` 仅保护记录的查询、发布与移除，系统调用、私有堆分配释放及 region 更新均在锁外执行。

```mermaid
stateDiagram-v2
    [*] --> 保留: Uc.mem_map 取得真实 reservation，登记 uc_engine *owner
    保留 --> 已提交: 提交请求页，撤 X 并登记 region
    已提交 --> 保留: mem_unmap 撤提交并移除目标 region
    保留 --> 已提交: 同一 Uc 同址或邻页重新提交
    保留 --> [*]: Uc 关闭，按实际 base 整块释放
    已提交 --> [*]: Uc 关闭或样本真实 MEM_RELEASE 成功
```

memory_script_allocate 为 loader 原始二进制及 Python mem_map_ptr/mmio_map 鸭子方法提供同一套 reservation、NX 与 region 归属，不另建分配列表。base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址，不枚举备用地址。成功后按实际基址记录 owner 并将带 X 的页发布为 guest；两次系统请求均不能取得范围时返回 UC_ERR_MAP。loader 写入文件字节后仍由该唯一记录持有资源；构造中的后续 IO 失败或实例关闭均调用 memory_script_close 释放。`uc_mem_map` 的地址和权限契约见[接管内存接口](#接管内存接口)。

同一保留范围只属于一个实例，后端不建立跨 owner 的子分配协议；地址冲突由真实 Windows 分配结果处理。`mem_unmap` 后，该保留范围尚未释放，外部分配不能占用，同一 owner 可以重新提交。跨保留范围的脚本请求逐段完成，逐段消费实际结果，不增加事务或回滚。新取得且提交失败的 reservation 在失败出口释放；已经完成的提交段保留。

样本真实调用 `VirtualFree`／`VirtualFreeEx`／`NtFreeVirtualMemory` 并成功完成 `MEM_RELEASE` 时，后端同时撤销对应的脚本归属和 region，之后 owner 关闭不会重复释放。同类 `MEM_DECOMMIT` 不改变 reservation 归属。

实例关闭时，memory 直接释放记录中属于该实例的剩余保留范围，不以事前查询或静默跳过代替资源清理；实际释放失败沿后端内部失败边界处理。依据：[VirtualAlloc 的保留粒度与页提交](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)、[VirtualFree 的撤提交与整块释放](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

### 分配、改权与构造布局

Protect handler 的局部事实 protect_first_t 归 [handler/memory_hook.c](handler/memory_hook.md)；本文件只提供范围及权限完成能力。

**类型定义位置：** [src/backend/runtime/memory/memory.c](../../../src/backend/runtime/memory/memory.c)（`struct script_reservation`、`struct memory_mapping`）。

```c
/* 节点及 next 由 memory 归属叶锁保护；Windows 保留状态不复制到节点，节点摘除后锁外释放。
 * 地址、范围、owner 及链指针均为统一 64 位布局，对象按 8 字节对齐。 */
typedef struct script_reservation {
    _Alignas(8) gaddr_t base;       /* 实际保留基址；map 写，close/release 消费。 */
    uint64_t size;                  /* 实际保留范围，不复制页提交或保护状态。 */
    uc_engine * __ptr64 owner;     /* map/allocate记录取得分配的Uc；close按它定位并释放，记录须在Uc销毁前清理。 */
    struct script_reservation * __ptr64 next; /* memory 在归属叶锁内维护的链；close/release 摘除，节点由 memory 锁外释放。 */
} script_reservation_t;
/* loader构造帧持有整链：成功publish后释放；失败discard恢复本次原保护再释放。 */
struct memory_mapping {
    _Alignas(8) gaddr_t base; /* prepare 记录本次改权区段首址；publish/discard 消费。 */
    uint64_t size; /* 真实系统区段长度，记录只属于本次映像构造。 */
    DWORD protection; /* prepare 读取原保护；publish 提取 X，discard 恢复保护。 */
    memory_mapping_t * __ptr64 next; /* memory 串联构造记录；loader 持链，publish/discard 消费并释放整链。 */
};
```

### 内存元数据的内部声明

这些文件私有函数只服务真实 reservation 所有权与构造准备。锁保护的具体字段、借用窗口及锁外系统调用和资源释放按本章定义，函数分解不增加事务或复制 Windows 页面状态。

```c
/* runtime/memory/memory.c 的文件私有声明。 */
/* HOST/GUEST 普通调用；owner 为借用身份，base/size 为实际结果；锁外分配节点、归属叶锁内发布，由 close/release 回收。 */
static void script_reservation_add(uc_engine * __ptr64 owner, gaddr_t base, uint64_t size);
/* HOST/GUEST 归属查询；address/end 为本次范围，命中时 next 给出本 owner 已保留段的推进边界，输出不延长记录寿命。 */
static bool script_reservation_segment(uc_engine * __ptr64 owner, gaddr_t address,
                                       gaddr_t end, gaddr_t * __ptr64 next);
/* HOST/GUEST、无项目锁；查询 page 至 end 的实际映射区段，返回推进末尾并输出保护，不取得映射引用。 */
static uint64_t mapped_segment(gaddr_t page, gaddr_t end, DWORD * __ptr64 protection);

```

### 局部常量的匿名枚举

```c
enum { BASE_MASK = 0xFF };
```

## 内存模块的协作索引

本模块在 runtime 内共同维护真实分配、UC访问、受管执行范围及变化后的缓存消费；内部实现分工不新增状态层或服务协议。

| 实现 | 数据与执行关系 |
|---|---|
| [分配与权限](#真实内存公共声明) | Windows真实分配、reservation归属、NX和权限完成 |
| [uc_memory](#uc-内存入口与页面视图) | UC内存入口、页面视图、TEB/共享页改道 |
| [region](#受管范围与发布) / [region_read](#读侧查询与借用接口) | 发布影子X和地址范围，读侧借用同一不可变表 |
| [access](#指令访问与故障) / [atomic](#原子读改写) | 指令访问分类、实际原子操作及原UC hook消费 |
| [cache](#代码变更与缓存同步) | 系统效果完成后发布变更，所属HOST同步本Uc缓存 |

## 受管范围与发布

对应目标实现：[src/backend/runtime/memory/region.c](../../../src/backend/runtime/memory/region.c)。本文件唯一持有当前根、版本、表与回收链；读侧接口由 [region_read.c](#读侧查询与借用接口)实现。

### 范围类型与接口

#### 范围记录与发布声明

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

#### 范围表与读者内部声明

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

### 范围发布职责与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

### 接口与块结构

region 是 runtime 内部的范围管理机制。handler 需要的既有范围查询与完成能力通过 runtime.h 提供；表根、读者计数、共享叶锁及内部布局归 runtime_int.h，由 region.c 和 region_read.c 共同使用。HOST/GUEST 中的调用者按统一内部接口读取同一份状态；runtime 其它实现文件只消费查询或完成结果，不直接操作表根与读者计数。

映射范围的 Windows 页面消费与撤 X 归 [memory_add_mapped](handler/memory_hook.md#映射)，region 只接收其实际发布结果。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`struct region_info`）。

表项存在即表示该范围属于 guest；页面是否已提交、是否可读写、是否带 guard，仍由 Windows 决定。`current_x` 表示当前 guest 执行权限，`allocation_x` 表示登记时的执行权限，两者分别用于 Protect 与 AllocationProtect 查询视图。样本的原生 decommit 保留这些归属和 X；访问时由 Windows 的实际未提交状态决定故障。release 或解除映射才移除表项；脚本 `mem_unmap` 虽用 MEM_DECOMMIT 撤销真实页面提交，仍按脚本接口契约移除目标 region，reservation 则保留到所属 Uc 关闭。实际系统状态由 memory 在锁外按本次系统 ABI 查询并作为统一页面视图消费，region 不另设系统查询接口。


`region_version` 是 region 唯一的执行缓存版本。各 Uc 保存自身已同步到的版本值，不保存逐块版本。拓扑更新发布新根后，通过 `atomic_fetch_add_explicit(..., 1, memory_order_release)` 推进版本。decommit 使用同样的原子加一，不复制或拆分当前表，因此两类写入不会覆盖彼此的递增。

所属 Uc 在 HOST 中继续执行前读取该版本，并同步需要失效的缓存。仅有代码字节变化时不推进 `region_version`，而由[代码一致性](#代码一致性)中定义的写入或指令缓存刷新事件触发失效；普通 TB 入口不比较代码字节。事件发布、实际失败和缓存消费的完成边界也在该章节连续定义。执行交接见 [runtime](execute.md#执行入口与宿主续行)。

#### 执行缓存

region 只发布拓扑与权限版本，不持有翻译缓存。改权、释放、取消提交和解除映射按系统实际完成范围驱动 TB/TLB 失效；代码字节变化由写入或指令缓存刷新事件驱动。本进程 `FlushInstructionCache` / `NtFlushInstructionCache` 的原调用成功后同时完成 UC 翻译失效，具体完成、失败和跨实例边界见[代码一致性](#代码一致性)。普通 API 返回不推进 `region_version`，也不作为重新核对全部代码的触发点。

### region 状态与发布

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

**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h)（`struct region_table`）。


#### region 写参数与内部借用接口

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

#### 拓扑写入的内部声明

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

#### 元数据同步与线程调度

region 的叶锁只保护自身元数据发布，待回收链持有尚有读者借用的旧不可变表；后续写调用观察到读者归零后，在锁外释放。公开 Uc 停止不挂起其它线程，也不为暂停获取 region 锁或私有堆锁。真实线程调度和 Windows 对象同步仍由 Windows 与样本负责。

映射完成由 handler 的 memory_add_mapped 消费实际保护并撤 X；runtime 的 memory_track_code 消费实际可执行缺口并按 MEM_IMAGE 决定 host_x。region 文件只处理范围元数据，不查询 Windows；同一 runtime 内的内存管理实现通过 region_track 保留已有块，仅发布新缺口，不为这次内部协作增加转发接口。

### 范围读侧查询声明

对应目标实现：[src/backend/runtime/memory/region_read.c](../../../src/backend/runtime/memory/region_read.c)。本文件服务取指、NX与查询消费者；结果按值交付，借用结束后不保留表指针。


#### 范围查询公共声明

```c
// 按值返回；先登记原子读者借用、再加载当前表，复制完结束借用；无锁、不等待、不分配，可在 VEH 调用。
bool region_lookup(gaddr_t p, region_info_t * __ptr64 out);
```

### 范围读侧职责与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

### 读侧查询与借用接口

当前表、region_info_t及region_table_t完整定义集中在 [region.c](#接口与块结构)；本文件只借用已发布不可变表，不持有第二份当前根。

```c
/* 登记读者并加载当前不可变表，返回本次借用；在同一调用帧与 release 配对。
 * 不跨 UC 执行、guest 回调或 HOST/GUEST 切换；VEH 查询不分配、不等待。
 * 普通 snapshot 在持有该表借用时于锁外分配数组并 memcpy，保证容量与内容来自同一张表。 */
static inline region_table_t * __ptr64 region_table_borrow(void);
/* 结束当前读者的一次借用，仅递减计数；不直接回收旧表、不等待写者，无失败返回。 */
static inline void region_table_release(void);
```

#### 两种 ABI 的表访问

region 模块唯一持有根、表、计数、回收链、叶锁和版本；内部指针和地址统一为 64 位，表使用同一布局。读写均由当前执行环境中的普通调用完成，不因表在哪一种构建中定义而切换位数，不复制表或锁，也不转交 HOST 执行。

GUEST handler 可在真实调用帧中直接完成 region 发布及旧表回收；系统页面查询和撤 X 在锁外，叶锁内仅处理自有元数据。`region_lookup` 与 `region_table_borrow/release` 保留同一当前表的借用规则。跨位数读者使用同一固定宽度布局，写者使用唯一权威布局，均不因此切换线程上下文。

## UC 内存入口与页面视图

对应目标实现：[src/backend/runtime/memory/uc_memory.c](../../../src/backend/runtime/memory/uc_memory.c)。本文件将UC内存请求适配为真实地址操作；分配归属由 [分配归属](#脚本分配归属)处理。

### UC 内存类型与接口

#### UC 内存接入声明

```c
/* page 为本次真实页地址，返回 UC 权限位并填写 redirect；HOST 无项目锁/非 VEH。 */
int runtime_tlb_page(uint64_t page, bool *redirect);
/* 当前承载线程的页归属查询；只回答是否需 GUEST TEB 字段改道，不保存页面副本或跨调用借用。 */
bool runtime_teb_page(gaddr_t page);
/* 按 address/size 读取 GUEST 环境字段或实际页；只返回本次值，不取得对象，原生异常交系统。 */
uint64_t runtime_redirect_read(uint64_t address, unsigned size);
/* 按本次实际宽度将 value 写入 GUEST 环境字段或真实页；不复制长期状态，原生异常交系统。 */
void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value);
/* write选择读或写；按Windows当前连续区段以完整64位指针memcpy。
 * uc_mem_*使用prot=0，需要时临时取得R/W权限；只读/COW文件视图用PAGE_WRITECOPY，
 * 可共享写视图保持共享写。uc_vmem_*传单一READ/WRITE/EXEC，X取region.current_x，
 * R/W取Windows；guard/noaccess不可读，权限不足返回对应UC_ERR_*_PROT。
 * 每段完整复制后才推进；实际访问未完成返回UC_ERR_READ_UNMAPPED/WRITE_UNMAPPED，
 * 保留已完成前缀，读取失败不消费该段输出，不承诺精确部分完成量。
 * __finally恢复原保护，恢复X时使用PAGE_TARGETS_NO_UPDATE；我方恢复失败沿内部致命边界。
 * 写入及可能部分写入的尝试区段均失效相交TB；归还保护后刷新原生指令缓存。
 * 缓存刷新失败返回UC_ERR_WRITE_UNMAPPED，不回滚已写字节或已发生的TB失效。 */
uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot,
    void * __ptr64 bytes, uint64_t size, bool write);
/* 严格按address映射：新范围按系统粒度保留，仅提交请求页；同Uc已有reservation内直接提交。
 * 成功段的current_x/allocation_x取perms中的EXEC，真实X请求成功后撤X并登记region。
 * Windows分配失败返回UC_ERR_MAP，已完成段保留；我方撤X失败沿内部致命边界。
 * reservation归uc，由关闭路径释放；不同于Python鸭子方法的首选地址分配。 */
uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按perms请求真实Protect；成功后与原生handler共用NX/region完成流程，
 * 按既有块、host_x和缺口处理完整范围，更新current_x并登记结果带X的缺口。
 * Protect失败返回UC_ERR_ARG且不发布region；我方撤X失败沿内部失败边界。 */
uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按Windows当前区段与请求范围的交集逐段MEM_DECOMMIT，移除实际完成段的region。
 * reservation保留至uc关闭，同Uc可重新提交；失败返回UC_ERR_ARG，已完成段不回滚。 */
uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size);
/* 将region块与Windows属性区段取交集，输出分段样本视图；不改变系统状态。
 * R/W取该段实际可访问性，X取可访问性与current_x的交集，guard/noaccess与uc_vmem_*一致，
 * 不用首页属性代表整块。 */
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);
```

### UC 内存职责与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

### 接管内存接口

本节定义 WinUc 底层真实地址适配的目标接口契约。脚本通过 WinUc 的内存方法访问同一进程地址空间，公开方法见 [Python 接口](../../python.md#内存寄存器与-cpu-context)；接口设计遵守[项目定位](../../architecture.md#项目定位)，不由与普通 Uc 的差异推导额外能力要求。

[接管实例](../L3-loader/init.md#c-控制接口)通过原 Unicorn 接口管理内存，直接作用于真实进程内存，并按请求中的 `UC_PROT_EXEC` 确定 X 权限。脚本经原接口映射或标为可执行的内存即为样本代码，与样本经 HOOK 分配、改权的内存采用同一套登记与去 X 规则。调用方按接口约定传入地址、长度和权限，后端不重复执行 Unicorn 的参数预检；实际分配和改权结果由 Windows 决定。

WinUc 直接使用真实 Windows 地址。Windows/Wine 接管下，Python 的 `mem_map_ptr` 与 `mmio_map` 是同名鸭子方法：从 Windows 地址空间取得实际范围，传入地址仅为首选请求，返回最终地址；不沿用原 UC 的外部缓冲映射或 MMIO 回调模型，不修改 `uc_mem_map_ptr` / `uc_mmio_map` 的公开 C 原型。普通实例保持原 UC 语义。调用发生在调用方线程的 HOST 域，可位于用户 hook 内；调用时无项目锁，且不在 VEH 中。region 更新推进全局 `region_version`，各 Uc 在继续执行前按[执行缓存](#执行缓存)同步。


Python mem_map_ptr 使用请求perms，mmio_map 使用默认 UC_PROT_ALL。两者均成功返回最终地址整数，分配失败抛 UcError(UC_ERR_MAP)；ptr不参与复制或别名映射，不登记MMIO回调或借用用户数据。uc_vmem_translate 的输出始终等于输入地址。

这两项首选地址分配直接消费 Windows 的实际分配结果，不预查地址是否空闲，不枚举备用地址。实际基址是后续访问、映射登记及解除映射的唯一地址来源；申请值与实际值不同不构成失败。这两项变更不改变 `uc_mem_map` 的指定地址契约。

这两种鸭子方法取得的 reservation 直接归调用方 Uc，复用[脚本分配归属](#脚本分配归属)的唯一记录、NX、region 与关闭释放流程，不建立外部缓冲或 MMIO 对象的第二份所有权。调用方按返回地址执行 `mem_unmap`，关闭时释放剩余自有 reservation；ptr、回调及其用户数据不因本次调用而产生借用或回收责任。

#### 脚本读写与页面权限

读写、改权恢复和写入失效的完整接口约束见 runtime_mem_access 的声明。


实际复制及访存异常的 UC 错误转换由 runtime_mem_access 所属接口边界负责；内存复制统一使用完整 64 位指针和 memcpy，不因地址宽度切换 ABI 或 HOST/GUEST，不经 common 通用复制或故障对象中转。权限转换、恢复与失败后缓存处理仍由本接口负责。原生指令缓存和 UC TB 各有实际消费者，在写入完成边界分别处理；系统缓存刷新不能代替 TB 失效，依据见[动态代码与指令缓存](../../windows.md#动态代码与指令缓存)。

### 真实地址访存模型

接管实例没有引擎私有 RAM。Unicorn 的软件访存映射使用 guest 地址直接定位本进程真实页：页面的提交和读写权限取自 Windows 的基本页面查询结果，样本可见执行权限取自 region。HOST 可由承载 ABI 表达的地址直接使用 VirtualQuery；完整高地址仍按实际系统入口的参数宽度处理，不能截断为 x86 指针，也不能因内部地址是 64 位就把页查询包装成通用跨位数函数调用，见 [实际系统调用边界](../L1-common/core.md#初始化与状态)。TLB 填充按下表选择直接访问、字段改道或不缓存的实际访问路径。

本线程 TEB 的环境字段对应线程 TLS 配对的 GUEST 环境。改道只承担 HOST 仿真时访问 GUEST 视图的必要转换，不使实例取得线程环境所有权，也不另建切换机制。

| 页 | TLB 项 | 访问 |
|---|---|---|
| 已提交、无 `PAGE_GUARD`、非 `PAGE_NOACCESS` 的普通页 | 直接项，读写权限取 Windows 当前保护（`PAGE_WRITECOPY` 系列视为可写，写时复制由 Windows 完成），取指另按 [region 取指归属](#取指归属判定) | 生成代码直接读写真实地址 |
| KUSER_SHARED_DATA 页；本线程真实 TEB 中含环境字段的页（x64 TEB；WoW64 的 TEB32 与 TEB64） | 改道项，每次访问进入回调 | KUSER 读交 `time_shared_read`，写按下行探测；TEB 访问中与环境字段（含 TLS/FLS）重叠的字节读写本线程 TLS 中 GUEST 端的相应 TEB32／TEB64 字段，其余字节读写真实页 |
| 其余页：`PAGE_GUARD`、`PAGE_NOACCESS`、未提交、保留或页状态查询失败 | 不缓存 | 每次访问经 GUEST 探测，由 Windows 决定结果 |

TEB 环境字段偏移按公开符号布局：x64 StackBase `0x8`、StackLimit `0x10`、LastErrorValue `0x68`、LastStatusValue `0x1250`、DeallocationStack `0x1478`、GuaranteedStackBytes `0x1748`。

TEB32 另含 ExceptionList `0x0`，其余字段按相同顺序依次为 `0x4`、`0x8`、`0x34`、`0xBF4`、`0xE0C`、`0xF78`。这些是当前后端环境读写及访存改道共同使用的字段偏移，不将它们扩展为完整 TEB 布局；TLS 表定位、动态槽及扩展槽、FLS 定位按实际 ABI 的对应系统字段访问，仿真时使用 GUEST 端状态。GuaranteedStackBytes 的交接见[环境切换](context.md#环境切换)。

后端不保存、安装或改道 x64 TEB.ExceptionList，仿真与原生代码直接读写其真实字节。[x64 异常分派](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)使用函数表与展开数据，该字段没有后端交接消费者。上述环境字段只对当前承载线程自身改道；仿真读取其它线程的 TEB 时，访问真实页。

**GUEST 辅助访问**只在所属 GUEST 环境执行实际整数访存或原子操作；正常结果按普通调用返回，真实异常直接进入 Windows/Wine 分派。

```mermaid
flowchart TD
    U["Unicorn 访存语义判定"] --> HOOK["原 Python 无效访存 hook"]
    HOOK -->|脚本显式处理| CONT["按原 UC 语义继续或重试"]
    HOOK -->|未处理的仿真故障| INPUT["保存本次真实 UC 故障事实<br/>退出内层，准备系统记录与样本 CONTEXT"]
    INPUT --> WINDOWS["Windows/Wine 分派<br/>调用样本 VEH/SEH，完成修复、搜索与展开"]
    NATIVE["GUEST 实际辅助访问产生的原生异常"] --> WINDOWS
    WINDOWS -->|系统恢复执行| CONT
    WINDOWS -->|到达标准未处理异常入口| UNHANDLED["已登记的未处理回调<br/>同一 context_transfer 切回 HOST"]
    UNHANDLED --> PY["UC_ERR_EXCEPTION → Python 通知 / 介入<br/>不保证可靠恢复，不自动丢弃 pending"]
    WINDOWS -->|系统实际终止| END["原线程 / 进程终止"]
```

| 来源 / 动作 | 后端边界 |
|---|---|
| 仿真故障 | 保留向 Windows/Wine 投递的必要记录与样本现场；不直接以 UC 错误绕过系统分派 |
| 实际辅助访问异常 | 不由后端 VEH 抢先认领，不改 PC、码或参数，不截获后重新投递 |
| 样本处理器修复 / 系统处理 | Windows/Wine 自动恢复其选定现场；不另设修复状态、接管标记或后端重试循环 |
| Python hook 明确要求继续 | 保持原 UC 回调语义，重新读取其可能修改的 CPU、地址及 TLB 状态 |
| 栈增长、写时复制、guard、SO | 真实访问发生在 GUEST 环境，交系统完成；不自行增长栈、清 guard 或重建原生异常 |
| HOST/GUEST 交接 | 只使用已有 context_transfer；不为辅助访问建立专用异常与返回协议 |
| 标准未处理异常通知 | 经已登记回调和同一 context_transfer 切回 HOST，返回 UC_ERR_EXCEPTION；供 Python 通知/介入，不保证可靠恢复，不自动丢弃 pending，不主动展开、不抢回注册；完整边界见 [runtime](execute.md#真实调用返回与异常) |

#### 探测与虚拟内存适配入口

本线程 HOST、无项目锁、非 VEH；TLB/redirect 使用本线程 GUEST 视图。普通内部 memcpy 不调用本节指令访问入口。实际辅助访问正常返回才交付结果，原生异常交系统，不转换为辅助失败包。脚本 mem_* 的 UC 输出及资源契约归[接管内存接口](#接管内存接口)。

#### 页面视图与同步的私有声明

```c
/* page 为实际页地址，返回本次系统权限视图；HOST 无项目锁。 */
static int page_permissions(uint64_t page);
/* info 仅本次借用系统查询结果，executable 来自 region；返回 UC 权限位，无分配或状态发布。 */
static uint32_t view_perms(const MEMORY_BASIC_INFORMATION64 *info, bool executable);
/* HOST 调用方不持项目锁，且不在 VEH 回调中执行；按本次 address/size/prot 消费页面视图，权限不足返回相应 UC 错误，不改权。 */
static uc_err view_check(uint64_t address, uint64_t size, uint32_t prot);
/* 所属 Uc 的 HOST 边界，调用方不持项目锁，且不在 VEH 回调中执行；同步 region 版本和实际缓存请求，不读取代码作一致性比对。 */
static void memory_sync(uc_engine *uc);
```

## 指令访问与故障

对应目标实现：[src/backend/runtime/memory/access.c](../../../src/backend/runtime/memory/access.c)。正常访问、原生目标与仿真故障按实际结果分别交原调用方消费；UC 错误只服务原 hook，系统记录只在 hook 未处理后形成。辅助访问见 [context_probe.c](context.md#guest-辅助访问)。

### 指令访问类型与接口

#### 访问分类与故障声明

```c
typedef enum runtime_access_result {
    RUNTIME_ACCESS_RETRY,  /* 本次实际访问正常完成；重新取得系统已变化的页状态。 */
    RUNTIME_ACCESS_NATIVE, /* 普通模块取指，进入真实原生调用。 */
    RUNTIME_ACCESS_FAULT,  /* 原 UC 判定的仿真故障；先交原 hook，未处理才形成系统记录。 */
} runtime_access_result_t;
/* Unicorn 访存接线在本承载线程 HOST 调用，无项目锁、非 VEH。
 * access 使用既有 UC_MEM_READ / UC_MEM_WRITE / UC_MEM_FETCH，不再复制访问分类。
 * uc 只借用；error 仅在 RUNTIME_ACCESS_FAULT 下交付原 UC 错误分类，
 * 由原 invalid-memory hook 消费，不表示直接向 Python 返回错误。
 * RETRY 只表示本次实际访问已经正常完成、可重新取得页面状态；不建立后端修复循环。
 * 不捕获 GUEST 实际异常作为 FAULT；真实异常由 Windows 原流程处理。 */
runtime_access_result_t runtime_access_result(uc_engine * __ptr64 uc, uint64_t address,
    uc_mem_type access, uc_err * __ptr64 error);
/* invalid-memory hook 未消费后，调用方用同一Uc同步后的样本PC、真实故障地址及原UC访问类别
 * 填写EXCEPTION_RECORD64，再由本入口提交记录并请求退出内层。
 * 跨页时故障地址取失败片段，不能用请求首址覆盖；ExceptionAddress取样本故障PC，
 * 不能取HOST helper或探测指令PC。系统记录由内层退出后的Windows投递消费。
 * uc/record 仅本次借用；原 Uc 故障槽持有投递所需记录，下一次事实覆盖。
 * 普通仿真 AV 使用首次机会投递；不为记录分配额外对象，不捕获原生辅助访问异常。 */
void runtime_memory_fault(uc_engine * __ptr64 uc, const EXCEPTION_RECORD64 * __ptr64 record);
```

### 指令访问职责与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

### 访存总览

| 主题 | 权威数据与执行规则 |
|---|---|
| 地址 | guest 地址即本进程真实地址，不建立引擎私有 RAM、无需地址翻译；原生 API 使用同一地址，实际可访问性由 Windows 决定 |
| 登记与权限 | region 持有 guest 归属和 X；Windows 持有提交、R/W、guard 及普通模块行为；脚本内存按 X 登记，见[接管内存接口](#接管内存接口) |
| 受管取指 | region 命中且 current_x 为真则仿真；为假则投递取指 AV，`ExceptionInformation[0] = 8`，不执行该页 |
| 非受管取指 | 交 dispatch 进入原生域；不查模块、不新增登记，见[取指归属判定](#取指归属判定) |
| 仿真访存 | 普通页直通；KUSER_SHARED_DATA、本线程 TEB 环境字段改道；其余页经 GUEST 探测由 Windows 决定，见[真实地址访存模型](#真实地址访存模型) |
| 原生访存 | 直接访问真实页 |

**静态 TLS：**HOST/GUEST 的 TLS/FLS 已隔离。受管主 EXE 的仿真 TEB 读取经 [runtime 静态 TLS 寻址视图](thread.md#静态-tls-寻址视图)访问 GUEST 数据。

| 访问路径 | 数据来源 |
|---|---|
| HOST 内执行的 Unicorn、Python hook 与后端调用 | HOST TLS/FLS 环境；不因此限制 GUEST 内部普通数据操作 |
| GUEST 原生 API / loader | GUEST TLS/FLS 环境 |
| 仿真指令读取 GUEST 静态 TLS | Windows 实际模块索引和 GUEST 原表；与 GUEST 原生调用访问同一 GUEST 数据块 |
| 公开 mem_read / mem_write | 指定 VA 的真实进程内存，不经仿真 TEB 改道；读取真实 TEB 得到当前安装端的字段 |

两端隔离与 GUEST 内部的仿真/原生数据一致分别成立。

**共享页：**guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [time_shared_read](time.md#时间视图公共声明)，按时间视图及画像字段返回，其余字节为真实页内容，见 [共享页与 TSC](time.md#共享页与-tsc)；该页只读，仿真写入经探测得到 Windows 的 AV。

### 归属与登记

guest 指按下表装载、映射与改权明确登记的样本地址范围；其余内存统称为**普通模块**，采用原生执行。guest 没有当前 X 权限就不能执行。X 相关变化由对应同原型 HOOK 与 UC 接口发布；样本显式写 API 的请求和结果保留行为日志，但不据此推导执行归属。取指时只消费 region，不再查询其它归属来源。

这里的“普通模块”是执行归属类别，不表示该地址一定属于一个 PE 模块。X 表示执行权限；region 保存样本可见的 X，真实页的执行权限则可能已被后端撤掉，用来触发 NX 接管。

| 登记来源 | 时点 | 去 X |
|---|---|---|
| 样本映像 | [UC_CTL_WIN_INIT](../L3-loader/image.md#装载) 在依赖前准备 NX，依赖与 TLS 登记成功后发布 region | 依赖初始化前撤 X，发布前不接管目标取指 |
| 样本分配或映射的内存 | 分配 HOOK 成功后；映射 HOOK 成功后经 [memory_add_mapped](handler/memory_hook.md#映射)（SEC_IMAGE 与普通视图） | 是，按 [CFG 有效调用目标](handler/memory_hook.md#cfg-有效调用目标) |
| 不在 region 内的本进程页被样本改为带 X | Protect HOOK 原调用成功后（[memory_track_code](#真实内存公共声明)） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |
| 脚本分配的内存 | `uc_mem_map`，或 `mem_map_ptr` / `mmio_map` 鸭子方法成功后，按实际基址登记（[接管内存接口](#接管内存接口)） | 是，按请求的执行权限及 [CFG 有效调用目标](handler/memory_hook.md#cfg-有效调用目标) |
| 不在 region 内的页被脚本经 `uc_mem_protect` 标为带 X | Protect 成功后（memory_track_code） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |

普通模块映像页在实际 Protect(X) 纳入 region 后保留宿主 X：仿真控制流进入这些页时由仿真器执行，原生代码调用时仍原生执行。后端不备份这些页的权限或内容。WriteProcessMemory / NtWriteVirtualMemory 的样本请求与真实结果保留行为日志，原参数交 Windows；写入本身不发布 region，完成量不由后端替换、读取或复制。既有 region 的代码修改由实际写入和权限变更发布缓存失效；其余映像或宿主 X 页保持普通执行归属，可通过 UC 改权或实际 Protect(X) 明确纳入。跨进程写入仍交 Windows，原调用返回后按 [memory 跨进程写入归档](handler/memory_hook.md#跨进程写入归档) 保存满足条件的请求数据；Windows 内部写入仍由 Windows 处理。

下文所说的去 X、建立或维持 NX，都只用于我方执行接管干预。样本自身的 guard、不可访问保护及其异常仍沿 Windows 原请求和原处理路径执行，不因地址已受管而改写或修补。handler 按实际 API 结果更新 region；只有我方干预本身无法建立或收束时，才进入内部致命路径。

### 取指归属判定

```mermaid
flowchart TD
    fetch[仿真取指] --> hit{region 命中？}
    hit -->|是| executable{current_x 为真？}
    executable -->|是| exec[按页面语义读取当前页指令字节]
    executable -->|否| fault[报告 guest 取指 AV，ExceptionInformation 第 0 项为 8<br/>不登记、不执行该页，交既有环境切换后的系统入口投递]
    hit -->|否：普通模块| native[交 dispatch 按原目标进入原生域<br/>能否执行由 Windows 决定]
    exec --> cache[交原 UC 翻译与执行<br/>缓存失效由实际变更触发]
```

判定点在读取指令字节处（原 Unicorn 报告 `UC_ERR_FETCH_UNMAPPED` 的位置）。Unicorn 2.1.4 的 `translator_loop` 与 `disas_insn` 先以 `uc_addr_is_exit` 判断 `until` / exits，命中即停止，不读取指令字节；此前 `tb_gen_code` 取代码页只填 TLB（`accel/tcg/translator.c`、`target/i386/translate.c`、`accel/tcg/cputlb.c`）。因此终点先于归属判定生效。真实返回与展开入口按普通原生目标执行；仿真 store 不触发登记，每次实际访问仍遵循[页面语义](#页面语义)。

### 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](context.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

| 本次实际访问的故障 | 上报与处理 |
|---|---|
| guest 取指、读或写不可访问，或所需页状态查询失败 | 由 [GUEST 探测](#真实地址访存模型)取得实际访问结果；AV 字段及跨页故障地址见[访问违例](exception.md#访问违例) |
| 样本一次性 `PAGE_GUARD` 违例 | Windows 先消费 guard，再按 guest 故障现场交接；见[一次性 PAGE_GUARD](exception.md#一次性-page_guard) |
| 真实线程样本栈的 guard 边界 | GUEST 探测交 Windows 增长；失败按 guest 故障现场交接，见[栈增长与栈溢出](exception.md#栈增长与栈溢出) |

跨页、向量访问、部分完成与故障上报的具体语义见[异常交接的访问违例](exception.md#访问违例)。这些是 guest 指令的实际执行结果，不能因为访问由辅助指令完成，就转为后端资源失败的致命路径。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。


### 访问结果与故障声明

完整声明见[访问分类与故障声明](#访问分类与故障声明)。结果由本次 UC 访问路径消费；实际辅助访问异常继续交 Windows。

#### 访问分类的内部声明

```c
/* HOST访问分类调用；无资源转移，按既有UC语义选择错误类别。 */
static uc_err memory_error(uint64_t address, uc_mem_type access);
```

### UC hook 与系统记录的衔接

UC 的访问类别和错误分类保持既有类型。只有在原 invalid-memory hook 未处理后，集成调用点才依据本次实际故障生成系统 EXCEPTION_RECORD64；记录的完整系统布局由 SDK 定义，不另设项目异常记录或把 UC 错误塞入系统记录。


hook 要求重试时，重新消费其可能改写的 CPU、地址和页面状态；旧分类及系统记录不跨该次 hook 继续沿用。hook 停止执行时按原 UC 停止语义返回，不补做系统投递。不同结果由实际调用分支表达，不增加 fault 包、记录有效位或修复状态。

## 原子读改写

对应目标实现：[src/backend/runtime/memory/atomic.c](../../../src/backend/runtime/memory/atomic.c)。本文件实现直接CAS与GUEST实际CAS；指令级RMW和hook接线由UC补丁消费这些接口。

### 原子访问类型与接口

#### 原子值与比较交换声明

```c
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* CAS的compare/new输入或observed输出；16字节用lo/hi，小宽度只用lo。 */
} runtime_atomic_value_t;
/* runtime.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足，宽度由当前HOST可执行的原子指令承担；其余使用既有GUEST实际CAS。 */
/* compare/value 由调用方持有，observed 在正常返回写入真实旧值；不分配或等待。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * __ptr64 compare, const runtime_atomic_value_t * __ptr64 value, runtime_atomic_value_t * __ptr64 observed);
/* 同承载线程进入GUEST执行一次真实CAS；正常返回交付observed，匹配由observed与compare判断；异常交系统。 */
/* 本次 compare/value/observed 仅借用到实际往返结束；真实处理器决定提交与原生异常，不返回辅助故障对象。 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * __ptr64 compare, const runtime_atomic_value_t * __ptr64 value,
    runtime_atomic_value_t * __ptr64 observed);
```

### 原子访问职责与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

### 原子 RMW

原子读改写（RMW）必须把读取旧值、计算和提交新值作为一次原子操作。接管实例共享同一个 Windows 真实地址空间，其翻译采用并行内存语义：LOCK 指令与隐式加锁的 XCHG 使用真实原子操作，不能拆成互相独立的读取和写入。cmpxchg、xchg、算术、位操作及 min/max 都消费真实比较交换（CAS）的结果，不以普通读取代替原子取得的旧值。普通 `uc_open` 实例保持原翻译分支。

guest cmpxchg 直接以原比较值和替换值执行一次真实 CAS，以 observed 取得实际 old，并据比较结果确定 new；比较不匹配也是本条指令的真实完成，不进入提交重试。其余需从旧值计算 new 的操作使用 CAS 循环，old/new 取自最终提交。Unicorn 仿真故障沿原 invalid hook 及必要系统投递；原生实际异常交 Windows/Wine。

```mermaid
flowchart LR
    read[READ hook，stop 可取消] --> view[实际地址、权限与代码页交接]
    view --> cas{普通对齐 R/W 直接页？}
    cas -->|是| host[使用正确宽度的主机 CAS<br/>cmpxchg 执行一次，其余按提交需要循环]
    cas -->|否| guest[GUEST 实际访问执行真实 CAS]
    guest --> fault{Windows 实际结果}
    fault -->|异常| event[Windows/Wine 原分派；标准未处理入口通知 Python]
    fault -->|完成| result[一次原子提交的 old/new]
    host --> result
    result --> after[READ_AFTER 报告实际 old]
    after --> write[WRITE 报告实际 new]
    write --> use[本条结果寄存器与标志写回]
    use --> retire{实际退出请求？}
    retire -->|否| next[下一条指令]
    retire -->|是| exit[保留显式 PC 改写，否则 PC 指向下一条；退出当前执行]
```

| RMW hook / 退休阶段 | 时点与实际输出 | 停止及并发语义 |
|---|---|---|
| READ | 实际原子提交前，保持原 hook 原型 | stop 可取消本次提交 |
| READ_AFTER → WRITE | 提交后、guest 使用结果前，各报告一次实际 old/new；WRITE 的 value=new，不增加 old 参数 | CAS 内部重试不重复触发 hook |
| 16 字节事件 | 仍用 int64_t value，仅报告 old/new 低 64 位 | CPU 的 CAS 比较与结果保留完整 lo/hi，不新增长期快照 |
| 提交后的回调 | hook 修改 CPU、同地址内存或请求 stop 时，原子操作已提交 | 不回滚、不重复提交；回调再次读内存可见其它线程新写入，不保证等于事件 new；hook 重入执行受 [runtime 执行入口约束](execute.md#执行入口与宿主续行)限制 |
| READ_AFTER / WRITE 请求停止 | 先写回本条实际结果寄存器及惰性 flags，再于下一条前退出 | PC 默认指向下一条，从该处恢复不重复 RMW；hook 显式改 PC 且设置 quit_request 时保留改写 |
| 指令退休（retire） | 已提交操作连同结果寄存器和 flags 全部写回 | 读取既有 cpu_loop_exit_requested，响应 stop、timeout 及实际退出请求；有无 CODE hook 均相同，不通过 GETPC 回到已提交指令 |
| 普通 Uc / managed 非 RMW | 保持原 hook 时序 | 不采用本表的 RMW 专属时点 |

原子指令的hook与退休接线见 [UC集成补丁](execute.md#原子-rmw)。

对于普通、已提交、可读写且对齐的真实页，后端按主机实际可直接执行的宽度使用主机原子 CAS：直接与慢路径均使用完整 64 位地址，不能因 PE32 或地址高位另设访问路径。1/2/4/8/16 字节操作按实际处理器指令能力执行；当前 HOST 不能直接执行的指令宽度使用既有 GUEST 实际 CAS，由 context_transfer 一次安装相应目标现场、执行模式和独立环境，不在 HOST 内单独切换 ABI。GUEST 实际访问由页面语义与真实指令需要决定，不能由内部指针宽度决定。

未对齐、跨页、TEB 环境字段改道，以及 guard、只读或未提交页的访问，由同一承载线程执行 GUEST 探测，交真实处理器和 Windows 决定访问结果与故障。

探测先安装 GUEST 端点的 TEB 字段，再在原真实地址执行；它不拼接两次访问，也不以“不支持”为由拒绝有效的 x86 访问。内部 probe 暂时清除 TF，原 Unicorn CPU 的 TF 与指令退休语义保持不变。原生异常保持系统原记录，由 Windows/Wine 自动分派。

**类型定义位置：** [src/backend/runtime/runtime.h](../../../src/backend/runtime/runtime.h)（`struct runtime_atomic_value`）。

| CAS 路径 | 正常结果与异常边界 |
|---|---|
| HOST 直接 CAS | 本次实际调用提供 observed；在寄存器被辅助函数覆盖前取得真实 CAS 结果 |
| PE32 的 AMD64 辅助调用 | 按实际 ABI 传 compare/new 与结果地址；恢复 HOST 后消费 observed，不建立原生辅助调用包装对象 |
| 比较不匹配 | 本条 CAS 正常完成，仍返回真实 observed，不按访问失败重试 |
| 原生 #GP、guard、AV、SO | Windows/Wine 原分派，不捕获后改码、改 PC 或另行重投递 |
| 原 UC 判定的仿真访存故障 | 先交 Python invalid-memory hook；未消费时只作必要 Windows 投递，到达标准未处理入口后切回 HOST 通知 Python |
| 代码页写入 | 保留原 UC 精确 SMC 失效与跨实例代码一致性，不增加错误修补 |

## 代码变更与缓存同步

对应目标实现：[src/backend/runtime/memory/cache.c](../../../src/backend/runtime/memory/cache.c)。实际变化由当前上下文发布；事件在所属Uc的HOST边界消费，登记与自有事件回收不切域。

### 缓存类型与接口

#### 缓存变更发布接口

```c
/* runtime.h：HOST/GUEST，调用方不持项目锁，且不在 VEH 回调中执行；按统一内部接口普通发布实际变更，不操作其它实例的缓存、不切域。 */
/* address/size 为实际完成或已尝试写入的范围；发布者只借用值，可短暂等待 cache 叶锁，分配失败沿 common。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
/* 发布明确全清以覆盖共享section的执行别名；最后消费者通过或注销后锁外回收事件，不等待其它Uc完成。 */
void runtime_cache_flush(void);
```

#### 缓存事件与登记内部声明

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

### 缓存职责与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

### 缓存同步控制流

```mermaid
flowchart TD
    CHANGE["HOST/GUEST：实际写入或内存变更"] --> PUB["cache_publish：锁外分配事件，锁内发布范围与引用"]
    PUB --> RETURN["释放叶锁，当前调用返回"]
    EDGE["所属Uc的HOST执行边界"] --> SYNC["runtime_cache_sync：锁内取事件并推进游标"]
    SYNC --> APPLY["锁外处理TB/TLB失效并回收已消费事件"]
    CLOSE["本线程当前端关闭或线程回收"] --> DETACH["runtime_cache_detach：摘登记、撤销引用，锁外释放事件"]
```

本文件只处理实际变化事件及既有Uc缓存操作。仿真store的SMC接线、hook返回及执行跳转由 [UC集成补丁](execute.md#unicorn-集成补丁)实现；发布者不直接操作另一个正在运行的Uc，也不为发布或注销而切上下文。

### 代码一致性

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

原生代码修改沿 Windows 的[动态代码与指令缓存](../../windows.md#动态代码与指令缓存)契约完成同步。后端把系统指令缓存刷新适配到 UC 翻译失效；普通 API 返回和正常 callback 本身不是写入证据，不触发全量代码核对。没有写入通知、保护/映射变化或指令缓存刷新事件的原生裸写，不额外承诺在下一 TB 自动发现；不为它保留轮询，也不新增样本拒绝或错误分支。

#### 跨实例变更与所有权

系统页面与内存字节由 Windows 持有，TB/TLB 仍各归所属 Uc。实际脚本写入、内存变更及本进程指令缓存刷新向接管实例发布失效请求；接收者在自己的 HOST 执行边界消费，再操作自身 UC 缓存。写者不直接操作另一个正在运行的 Uc，不挂起样本线程。发布者可在 HOST 或 GUEST 的实际调用帧直接发布；GUEST 不为发布或立即消费事件切回 HOST，所属 Uc 在真实回到原 HOST 执行边界后再消费。公开 UC 写入等原本已在 HOST 的动作仍按原完成契约同步。

| 通知时点 | 实际动作 | 同步与生命周期 |
|---|---|---|
| 本线程唯一 Uc 创建、CPU attach 完成 | runtime_cache_attach 登记本线程 TLS 节点及 Uc 借用指针 | 登记覆盖该 Uc 生命周期，每线程一个节点 |
| 发布实际变更 | 遍历已登记 Uc，向其它线程正在执行的 Uc 发原 UC 异步退出请求 | 发布、摘取、移除由同一叶锁保护；执行状态沿用 UC，不复制活动标记或线程号 |
| HOST 消费边界 | hook 返回、原生交接和执行边界摘取请求，释放锁后才失效 TB/TLB | 只结束内层后继续原公开调用；不设置用户停止、不重置 count/timeout、不清除其它退出来源 |
| 公开停止与返回 | 未消费请求保留到下次执行 | 保留原登记节点，不因本次执行调用结束而更换通知目标 |
| 线程回收 / 实例释放 | 在本线程当前 HOST/GUEST 调用帧移除登记，撤销尚未消费引用 | 只操作元数据并在锁外释放自有事件，不执行将被回收的 Uc；允许真实线程退出放弃执行 C 帧 |


**类型定义位置：** [src/backend/runtime/runtime_int.h](../../../src/backend/runtime/runtime_int.h)（`struct runtime_cache_event`、`struct runtime_cache_registration`）；唯一事件链和登记存储由 [cache.c](../../../src/backend/runtime/memory/cache.c) 持有。

```c
/* 本模块HOST TLS唯一节点；Uc创建时登记，停止保留，关闭/线程回收摘链后可复用。 */
static __declspec(thread) runtime_cache_registration_t cache_thread_registration;
/* cache叶锁保护的登记链，只借用各线程TLS节点；线程退出前必须摘链。 */
static runtime_cache_registration_t * __ptr64 cache_registrations;
```


#### 实例缓存登记接口

本线程唯一 Uc 创建、CPU attach 完成后由 HOST 创建路径登记 HOST 后端 TLS 节点，关闭 Uc 释放 CPU 前摘除；线程回收在本线程当前 HOST/GUEST 帧直接摘除同一节点。注销只处理登记、pending 引用和自有事件，不操作 TB/TLB，不因节点的 HOST TLS 归属而切换上下文。登记有效期覆盖停止与继续，不另设通知线程登记接口。调用时无项目锁、非 VEH；内部叶锁仅保护登记、游标和通知元数据，摘下的事件在锁外释放，不在持锁期运行 Uc。

```mermaid
flowchart LR
    CREATE["HOST：本线程唯一 Uc 创建<br/>CPU attach 完成"] --> ATTACH["runtime_cache_attach(uc)<br/>cache 锁内登记 TLS 节点"]
    ATTACH --> LIVE["停止 / 继续均保留登记<br/>发布与消费使用原事件协议"]
    LIVE --> CLOSE["Uc 关闭 / 线程回收"]
    CLOSE --> DETACH["本线程当前 HOST/GUEST：runtime_cache_detach()<br/>锁内摘链、撤销 pending 引用"]
    DETACH --> FREE["锁外释放已无人引用事件<br/>随后才释放 Uc 或结束线程"]
```

登记节点由所属 HOST 创建路径建立，由本线程当前 HOST/GUEST 关闭或回收路径摘除；HOST/GUEST 发布者在 cache 叶锁内遍历同一登记链并更新 pending，不复制节点。GUEST 通过已有后端 TLS 定位借用 HOST 中的唯一节点；TB/TLB 操作仍仅在所属 Uc 的 HOST 消费边界执行，见[后端 TLS 定位](thread.md#后端-tls-定位)。


#### 缓存事件的内部声明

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
