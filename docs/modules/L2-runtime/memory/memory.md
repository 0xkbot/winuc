# memory.c：真实分配、归属与权限完成

对应目标实现：[src/backend/runtime/memory/memory.c](../../../../src/backend/runtime/memory/memory.c)。本文件管理真实地址保留范围、映像构造期间的 NX 记录和权限完成动作；UC 接口适配见 [uc_memory.c](uc_memory.md)。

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

Windows reservation 是保留的真实地址范围；region 保存 Windows 页面属性无法表达的样本执行归属和被我方 NX 隐去的执行权限。页面提交与内容仍归 Windows，缓存失效由 [cache.c](cache.md#代码一致性)消费实际变化。UC读写和映射入口见 [uc_memory.c](uc_memory.md)。

### 登记范围推进

`memory_track_code` 在 Protect 成功后执行；请求范围允许混有已登记块与未登记页。

Protect 原请求完整成功后，`memory_commit_protection` 先对实际结果范围调用一次 `region_protect`，更新已有块的 `current_x`。该动作保留 `allocation_x` 和 `host_x`，不登记缺口；随后才逐段处理需要撤 X 或新增登记的部分，不重复提交已有块。即使 X 没有改变，本次读写权限的实际变化仍须推进版本，使后续 TLB 使用新的页面视图。

分配 HOOK 在本帧普通调用 region_allocate，完成本次元数据发布，不切回 HOST。仅提交路径先对完整实际范围调用一次 region_protect，只更新既有块的 current_x；随后遍历跳过既有块，仅对缺口调用 region_add。含 MEM_RESERVE 的新保留范围仍直接 region_add，现有块的 allocation_x / host_x 不由仅提交路径覆盖。撤 X、CFG 与原调用失败边界见 [分配](../handler/memory_hook.md#分配)。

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

memory_script_allocate 为 loader 原始二进制及 Python mem_map_ptr/mmio_map 鸭子方法提供同一套 reservation、NX 与 region 归属，不另建分配列表。base 为 0 时由 Windows 选址；非零先请求首选范围，不能取得时再请求 Windows 选址，不枚举备用地址。成功后按实际基址记录 owner 并将带 X 的页发布为 guest；两次系统请求均不能取得范围时返回 UC_ERR_MAP。loader 写入文件字节后仍由该唯一记录持有资源；构造中的后续 IO 失败或实例关闭均调用 memory_script_close 释放。`uc_mem_map` 的地址和权限契约见[接管内存接口](uc_memory.md#接管内存接口)。

同一保留范围只属于一个实例，后端不建立跨 owner 的子分配协议；地址冲突由真实 Windows 分配结果处理。`mem_unmap` 后，该保留范围尚未释放，外部分配不能占用，同一 owner 可以重新提交。跨保留范围的脚本请求逐段完成，逐段消费实际结果，不增加事务或回滚。新取得且提交失败的 reservation 在失败出口释放；已经完成的提交段保留。

样本真实调用 `VirtualFree`／`VirtualFreeEx`／`NtFreeVirtualMemory` 并成功完成 `MEM_RELEASE` 时，后端同时撤销对应的脚本归属和 region，之后 owner 关闭不会重复释放。同类 `MEM_DECOMMIT` 不改变 reservation 归属。

实例关闭时，memory 直接释放记录中属于该实例的剩余保留范围，不以事前查询或静默跳过代替资源清理；实际释放失败沿后端内部失败边界处理。依据：[VirtualAlloc 的保留粒度与页提交](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)、[VirtualFree 的撤提交与整块释放](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

### 分配、改权与构造布局

Protect handler 的局部事实 protect_first_t 归 [handler/memory_hook.c](../handler/memory_hook.md)；本文件只提供范围及权限完成能力。

**类型定义位置：** [src/backend/runtime/memory/memory.c](../../../../src/backend/runtime/memory/memory.c)（`struct script_reservation`、`struct memory_mapping`）。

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

本目录在 runtime 内共同维护真实分配、UC访问、受管执行范围及变化后的缓存消费；目录分工不新增状态层或服务协议。

| 实现 | 数据与执行关系 |
|---|---|
| [memory](memory.md) | Windows真实分配、reservation归属、NX和权限完成 |
| [uc_memory](uc_memory.md) | UC内存入口、页面视图、TEB/共享页改道 |
| [region](region.md) / [region_read](region_read.md) | 发布影子X和地址范围，读侧借用同一不可变表 |
| [access](access.md) / [atomic](atomic.md) | 指令访问分类、实际原子操作及原UC hook消费 |
| [cache](cache.md) | 系统效果完成后发布变更，所属HOST同步本Uc缓存 |
