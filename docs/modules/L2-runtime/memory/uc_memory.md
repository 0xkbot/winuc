# uc_memory：UC 内存入口与真实地址访存

本页是[内存](memory.md)中 `uc_memory.c` 的完整契约。

## 访存总览

guest 地址即本进程真实地址；原生 API 和仿真访问使用同一地址，页面实际可访问性由 Windows 决定。

```mermaid
flowchart LR
    CPU["Unicorn 样本指令"] -->|取指归属与 X| ACCESS["access：region 判定"]
    CPU -->|实际读写| TLB["Windows 页面视图 / TLB"]
    TLB -->|普通页| REAL["真实地址"]
    TLB -->|TEB / KUSER| REDIRECT["GUEST 环境字段 / 固定样本表<br/>runtime_time_shared_read"]
    TLB -->|guard| GUEST["GUEST 实际访问<br/>Windows 原异常分派"]
    NATIVE["原生 API 与代码"] --> REAL
    SCRIPT["公开 mem_read / mem_write"] -->|指定 VA，不经仿真字段改道| REAL
```

**静态 TLS：**Windows 维护真实系统表，样本与宿主模块通过不同模块索引使用各自数据块，其他 DLL 共用系统环境。受管主 EXE 的仿真 TEB 读取经 [固定样本寻址表](../thread.md#静态-tls-寻址视图)，槽 0 和样本实际索引借用同一个系统样本块。

| 访问路径 | 数据来源 |
|---|---|
| HOST 内执行的 Unicorn、Python hook 与后端调用 | 真实系统原表及各模块自己的数据块 |
| GUEST 原生 API / loader / 共享 DLL | 同一真实系统原表；模块索引、扩容和回收沿 Windows 原流程 |
| 主 EXE 仿真自身静态 TLS | 固定样本表的槽 0 和实际索引；与标准原生索引访问同一个系统样本块 |
| 公开 mem_read / mem_write | 指定 VA 的真实进程内存，不经仿真 TEB 改道；读取真实 TEB 得到当前安装端的字段 |

固定样本表不表示其他模块，也不安装到真实 TEB。独立 DLL/raw 样本没有主 EXE 别名，默认读取系统当前原表。

**共享页：**guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [runtime_time_shared_read](../time.md#时间视图公共声明)，按时间视图及画像字段返回，其余字节为真实页内容，见 [共享页与 TSC](../time.md#共享页与-tsc)；该页只读，拒绝写入经原 UC 故障路径交付 Windows。

## 区间访问视图

memory_access_query 取得连续同属性系统区间，再与 region 的连续 managed/current_x 范围及 TEB/KUSER 改道边界取交集。PE32 高地址的系统页查询和高表区间定位在同一次 AMD64 HOST 调用内完成，交回原视图所需的区间和权限事实，原 HOST 继续计算本线程改道边界。base 等于请求地址，size 是从该地址起可统一消费的长度；页只是属性变化和 TLB 安装的最小单位。region 的 allocation_x/host_x 仍服务各自原消费者，不阻止本次相同执行语义的连续消费。

取指未登记范围交原生执行。受管范围的 guard 交 GUEST 实际访问，未提交或明确拒绝取指的范围交既有 UC 故障路径。其它受管范围按 current_x 的执行分类选择仿真或原 UC 取指权限 hook。`PAGE_EXECUTE` 撤 X 后的真实 `PAGE_READONLY` 供 HOST 取字节，原执行分类用于样本查询。rw 记录真实页面允许的读写，page 区分普通已提交、未提交、guard 和实际执行专用页。执行专用页的读沿实际系统访问，消费 Windows/Wine 当前可读性的真实结果。普通已提交页缺少对应读写权限时，经原 UC hook 后用 GUEST 原指令现场投递访问违例。查询不探测实际内容、不消费 guard、不修改保护。

```mermaid
flowchart TD
    QUERY["HOST：本 ABI 查询系统区间和所属 region<br/>PE32 高地址在一次 AMD64 HOST 调用完成"] --> VIEW["与 TEB / KUSER 改道边界取交集<br/>局部 memory_access_view_t"]
    VIEW --> FILL["TLB 按页安装权限和改道<br/>CPUIOTLBEntry 写入 win_size / win_fetch / win_page"]
    FILL --> ACCESS["当前慢路径按值消费区间<br/>同语义跨页保留原宽度"]
    ACCESS --> CHANGE["hook / GUEST 往返后结束旧视图有效期<br/>实际结果直接交付，后续访问重新查询"]
```

Windows 与 region 各自持有系统状态和执行归属；view 仅由本次查询帧持有。TLB 的 win_size、win_fetch 与 win_page 随项替换、victim 迁移和失效，慢路径从本次填充读取，不建立跨回调区间缓存。系统内存变更继续由实际完成点发布原缓存失效；SMC 和 watchpoint 的页级信息不由区间属性取代。

## UC 内存入口与页面视图

对应目标实现：`src/backend/runtime/memory/uc_memory.c`。本文件将UC内存请求适配为真实地址操作；分配归属由 [分配归属](memory.md#脚本分配归属)处理。

```c
typedef enum memory_access_fetch {
    MEMORY_ACCESS_FETCH_EMULATE,
    MEMORY_ACCESS_FETCH_GUARD,
    MEMORY_ACCESS_FETCH_NATIVE,
    MEMORY_ACCESS_FETCH_FAULT,
} memory_access_fetch_t;
typedef enum memory_access_page {
    MEMORY_ACCESS_PAGE_COMMITTED,
    MEMORY_ACCESS_PAGE_UNCOMMITTED,
    MEMORY_ACCESS_PAGE_GUARD,
    MEMORY_ACCESS_PAGE_EXECUTE_ONLY,
} memory_access_page_t;
/* 仿真器用于决定一段连续区间的访存和取指路径。 */
typedef struct memory_access_view {
    gaddr_t base; /* 本次查询的 GUEST 起始地址。 */
    uint64_t size; /* 从 base 起具有相同访问语义的字节数。 */
    uint32_t rw; /* UC_PROT_READ 和 UC_PROT_WRITE 权限位。 */
    memory_access_fetch_t fetch; /* 该区间的取指路径。 */
    bool redirect; /* 访存是否经过 TEB 字段或共享页改道。 */
    memory_access_page_t page; /* 按 Windows 提交状态和实际保护归类。 */
} memory_access_view_t;
/* 本线程 HOST、无项目锁、非 VEH；从 address 开始返回连续同语义区间。
 * 结果按值交付，不取得内存引用；系统查询实际失败沿既有致命边界。 */
memory_access_view_t memory_access_query(gaddr_t address);
/* 当前承载线程的页归属查询；只回答是否需 GUEST TEB 字段改道，不保存页面副本或跨调用借用。 */
bool memory_access_teb_page(gaddr_t page);
/* 按 address/size 读取 GUEST 环境字段或实际页；不取得对象，原生异常交系统。
 * 样本 PE 对应的静态 TLS 根字段按实际重叠字节处理：
 * allocation 非空或 root_written 为 true 时返回 context.guest_tls.root，
 * 否则读取真实 TEB 当前字段，不返回初始化快照。
 * 只使用该固定 PE 的字段宽度；PE32 切入 AMD64 不增加另一套样本表。 */
uint64_t memory_access_redirect_read(uint64_t address, unsigned size);
/* 按本次实际宽度写 GUEST 环境字段或真实页；原生异常交系统。
 * 静态 TLS 根写入在上述当前可见值上合并重叠字节，保存 root 并置 root_written=true，
 * 包括显式写入 0；不写真实 TEB，不转移自定义根或其数据的释放责任。
 * PE32 字段按 4 字节消费，保存到内部地址时零扩展；其他环境字段沿原契约。 */
void memory_access_redirect_write(uint64_t address, unsigned size, uint64_t value);
/* HOST、无项目锁、非 VEH；write 选择读写，size 为字节数。
 * prot=0 表示公开 mem_* 权限处理，否则为单一 READ / WRITE / EXEC。
 * 逐段复制、保护恢复及失败后的结果见脚本读写流程图。 */
uc_err uc_memory_access(uc_engine *uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write);
/* 严格按 address 映射。新范围按系统粒度保留，仅提交请求页；同 Uc 已有 reservation 内直接提交。
 * 成功段的current_x/allocation_x取perms中的EXEC，真实X请求成功后撤X并登记region，按完成点发布实际范围失效。
 * address 为 0 或 Windows 分配失败时返回 UC_ERR_MAP，已完成段保留；我方撤 X 失败沿内部致命边界。
 * reservation归uc，由关闭路径释放；不同于Python鸭子方法的首选地址分配。 */
uc_err uc_memory_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按perms请求真实Protect；成功后与原生handler共用NX/region完成流程（含实际范围失效发布），
 * 按既有块、host_x和缺口处理完整范围，更新current_x并登记结果带X的缺口。
 * Protect失败返回UC_ERR_ARG且不发布region；我方撤X失败沿内部失败边界。 */
uc_err uc_memory_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按Windows当前区段与请求范围的交集逐段MEM_DECOMMIT，移除实际完成段的region并发布该范围失效。
 * reservation保留至uc关闭，同Uc可重新提交；失败返回UC_ERR_ARG，已完成段不回滚。 */
uc_err uc_memory_unmap(uc_engine *uc, uint64_t address, uint64_t size);
/* 本线程 HOST、无项目锁、非 VEH。按 uc 的 GUEST 逻辑模式取得本次可见范围。
 * 成功时 count 为输出区段数，regions 按地址升序，末地址包含在内。调用方用 uc_free 释放。 */
uc_err uc_memory_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);
```

### 接管内存接口

本节定义 WinUc 底层真实地址适配的目标接口契约。脚本通过 WinUc 的内存方法访问同一进程地址空间，公开方法见 [Python 接口](../../../python.md#内存寄存器与-cpu-context)；接口设计遵守[项目定位](../../../architecture.md#项目定位)，不由与普通 Uc 的差异推导额外能力要求。

[接管实例](../../L3-loader/init.md#c-控制接口)通过原 Unicorn 接口管理内存，直接作用于真实进程内存，并按请求中的 `UC_PROT_EXEC` 确定 X 权限。脚本经原接口映射或标为可执行的内存即为样本代码，与样本经 HOOK 分配、改权的内存采用同一套登记与去 X 规则。调用方按接口约定传入地址、长度和权限，后端不重复执行 Unicorn 的参数预检；实际分配和改权结果由 Windows 决定。

WinUc 直接使用真实 Windows 地址。Windows/Wine 接管下，Python 的 `mem_map_ptr` 与 `mmio_map` 是同名鸭子方法：从 Windows 地址空间取得实际范围，传入地址仅为首选请求，返回最终地址；不沿用原 UC 的外部缓冲映射或 MMIO 回调模型，不修改 `uc_mem_map_ptr` / `uc_mmio_map` 的公开 C 原型。普通实例保持原 UC 语义。调用发生在调用方线程的 HOST 域，可位于用户 hook 内；调用时无项目锁，且不在 VEH 中。映射、改权与解除映射的失效由完成点按[变更失效发布](memory.md#变更失效发布)发布范围事件，各 Uc 在自身 HOST 执行边界消费。

Python `mem_map_ptr` 使用请求的 `perms`，`mmio_map` 分配 `UC_PROT_READ | UC_PROT_WRITE` 内存。两者成功时返回最终地址整数，分配失败时抛出 `UcError(UC_ERR_MAP)`。`uc_vmem_translate` 的输出始终等于输入地址。

首选地址为 0 时由 Windows 选址。两项分配均按实际基址提供后续访问、映射登记及解除映射。`uc_mem_map` 使用固定地址，传入地址 0 时返回 `UC_ERR_MAP`。

分配、解除映射和关闭的所有权见[脚本分配归属图](memory.md#脚本分配归属)；ptr、MMIO 回调及用户数据不参与本次分配的借用或回收。

### 公开内存枚举

`uc_memory_regions` 将本次 [`uc_win_guest_is_amd64(uc)`](../execute.md#创建配置与当前模式) 的结果作为 [`region_snapshot(include_high, &blocks)`](region.md#读侧查询与借用接口) 的 `include_high` 参数。CPU 尚未初始化时按创建模式取值，枚举不触发初始化。已交付的快照独立于后续模式和范围变更。PE32 的 x86 模式只取低于 4 GiB 的低表，AMD64 模式有序取两张表。PE32+ 取本构建的表。

在 [WoW64 扩展设计](region.md#wow64-扩展的分表与回收)中，同一 Uc 的逻辑模式可能变化，枚举必须以当前 GUEST 状态为准。x86 只列出低表，AMD64 按地址顺序先列出低表再列出高表。Python 位数和 Uc 创建配置均不足以区分这两种结果。

1. 按地址顺序取得范围值副本，结束表借用后再查询 Windows。枚举不改动登记、页面状态或权限。
2. 将每个块与 Windows 同属性区段取交集。先将区段基址提升到 `gaddr_t` 再加区段长度，保证 PE32 的排他上界可达 `0x1_0000_0000`。每段 `[begin, stop)` 输出为 `(begin, stop - 1, perms)`。权限感知的 `uc_vmem_*` 和枚举使用同一视图。guard、NOACCESS 和未提交段无权限。仅执行段只交付 `UC_PROT_EXEC`，其余段的 R/W 来自实际可访问性，X 取可访问性与 `current_x` 的交集。
3. `uc_memory_regions` 用 `common_free` 释放内部快照。成功时把结果数组交给 UC 调用方，`count` 只计输出区段，无可见段时为 0。结果数组分配或扩容失败时释放已取得的数组及快照，返回 `UC_ERR_NOMEM`。系统区段查询实际失败沿[致命终止](../../L1-common/trace.md#致命终止)处理。

以纯范围数据为例，起址 `0xFFFF_F000`、长度 `0x2000` 的登记，x86 快照只保留前 `0x1000` 字节，末地址为 `0xFFFF_FFFF`。AMD64 快照覆盖到 `0x1_0000_0FFF`。若只有高地址登记，x86 枚举为空，AMD64 仍能列出该登记。区段中的权限变化会继续细分结果。

显式地址读写、查询、改权及解除映射按各自接口传入的地址和长度处理，不以枚举结果作为访问范围。地址保留完整数值宽度，实际寻址能力仍受[当前构建](#真实地址访存模型)约束。

### 脚本读写与页面权限

```mermaid
flowchart TD
    INPUT["HOST：uc_memory_access<br/>按 Windows 当前区段推进"] --> CHECK{"prot"}
    CHECK -->|0：公开 mem_*| TEMP["必要时临时取得 R/W<br/>只读或 COW 视图用 WRITECOPY，共享写保持共享"]
    CHECK -->|READ / WRITE / EXEC：vmem_*| VIEW["R/W 取 Windows，X 取 region<br/>权限不足返回 UC_ERR_*_PROT"]
    TEMP --> COPY["本处原生指针 memcpy"]
    VIEW --> COPY
    COPY -->|本段完整完成| ADVANCE["推进已完成前缀"]
    COPY -->|局部处理器捕获访问异常| ERROR["返回 READ_UNMAPPED / WRITE_UNMAPPED<br/>保留已完成前缀，不消费失败段读输出"]
    COPY -->|原生异常保持未处理| SYSTEM["沿系统异常分派与终止流程"]
    COPY -->|写入或可能部分写入| TB["失效本次尝试区段的相交 TB"]
    TB --> FINALLY["finally 归还原保护<br/>恢复 X 使用 PAGE_TARGETS_NO_UPDATE"]
    ADVANCE --> FINALLY
    ERROR --> FINALLY
    FINALLY -->|写入| FLUSH["刷新原生指令缓存<br/>失败返回 WRITE_UNMAPPED，保留字节与 TB 失效"]
    FINALLY -->|读 / vmem 结果| RESULT["交付实际 UC 结果"]
    FLUSH --> RESULT
```

每段复制完成才推进，不承诺失败段的精确部分完成量。原保护恢复失败沿内部致命边界。原生指令缓存刷新和 UC TB 失效各有消费者，不能互相替代，依据见[动态代码与指令缓存](../../../windows/memory.md#动态代码与指令缓存)。

## 真实地址访存模型

### AMD64 HOST 地址访问

PE32 的显式内存接口保留完整地址和长度。x86 HOST 直接处理可由 x86 完整交付的 VM 操作，包含高地址的一次 VM 请求经固定原型完整交给 AMD64 HOST。系统操作返回后，x86 HOST 直接更新低表，按实际完成范围把高段交给原 AMD64 所有者，然后由 PE32 发布缓存失效。Uc 关闭释放其保留范围。内存枚举在 x86 模式读取低表，在 AMD64 模式按地址读取两张表。 [双表元数据接口](region.md#双表元数据接口)

```c
/* memory.h，PE32。起址、长度或请求范围无法由 PE32 完整交付时返回 true。 */
static inline bool memory_range_exceeds_pe32(gaddr_t address, uint64_t size);

/* uc_memory.h。公开 UC 复制的单段结果。 */
typedef enum memory_copy_result {
    MEMORY_COPY_UNAVAILABLE, /* 复制尚未开始。 */
    MEMORY_COPY_COMPLETE,    /* 本段已复制。 */
    MEMORY_COPY_FAULT,       /* 本段实际复制异常，由公开路径消费。 */
} memory_copy_result_t;

/* wow64/memory/memory.h。PE32 HOST 固定入口，按 AMD64 ABI 执行实际读写；
 * bytes 为本次借用的 PE32 可寻址缓冲。地址和长度保留完整宽度。 */
void wow64_call_amd64_memory_read(gaddr_t address, void *bytes, uint64_t size);
void wow64_call_amd64_memory_write(gaddr_t address, const void *bytes, uint64_t size);
/* 非零 temporary 由本次原生复制帧临时改权，恢复边界与实际复制共用。 */
memory_copy_result_t wow64_call_amd64_memory_copy(gaddr_t address, void *bytes,
    uint64_t size, bool write, DWORD temporary);
```

取指、读写和对齐的直接 CAS 按本次实际地址和操作宽度选择 HOST 函数。高地址代码页用完整 GUEST 地址参与缓存，Unicorn 通过原访存 helper 取得字节。公开读写由原 HOST 路径选取 Windows 区间和权限，AMD64 调用点在原 PE32 HOST 栈上建立实际调用帧并执行复制。返回后原 UC 调用点消费结果，原缓存所有者发布并消费失效。

AMD64 复制的硬件异常沿系统原生分派。系统执行局部处理器及其 `finally` 时，原 UC 调用点处理错误，临时保护沿该帧恢复。如果原 PE32 HOST 栈超出系统接受的 AMD64 展开范围且异常保持未处理，系统沿第二次机会和终止流程处理，UC 调用可能随进程终止。见 [Windows 用户态分派](../../../windows/exception.md#首次机会如何交付用户态)和[第二次机会](../../../windows/termination.md#第二次机会与系统错误处理通道)。需要真实 GUEST 环境的原生访问与异常归 [WoW64 原生交接](../context.md#已配对线程的-amd64-原生往返)。

接管实例没有引擎私有 RAM。Unicorn 的软件访存映射使用 guest 地址直接定位本进程真实页：页面的提交和读写权限取自 Windows 的基本页面查询结果，样本可见执行权限取自 region。HOST 的原 x86 页查询继续沿 WoW64 原系统路径使用。PE32 HOST 通过 AMD64 内存函数查询和访问高地址，PE32+ 直接用本 ABI 查询和访问。memory_access_query 交付连续范围，TLB 按页安装下表的直接访问、字段改道或实际访问路径；无直接权限的项不能命中对应快路径。

本线程 TEB 的栈边界、错误值和 x86 SEH 字段对应配对的 GUEST 保存值；静态 TLS 指针只提供仿真样本寻址，系统原根保持不变。改道不使实例取得线程环境所有权，也不另建切换机制。

| 页 | TLB 项 | 访问 |
|---|---|---|
| 已提交、无 `PAGE_GUARD`、非 `PAGE_NOACCESS` 的普通页 | 直接项，读写权限取 Windows 当前保护（`PAGE_WRITECOPY` 系列视为可写，写时复制由 Windows 完成），取指另按 [region 取指归属](access.md#取指归属判定) | 生成代码直接读写真实地址 |
| KUSER_SHARED_DATA 页；本线程 TEB 中含环境字段的页（PE32 接管 TEB32 和 TEB64，PE32+ 接管 TEB64） | 改道项，每次访问进入回调 | KUSER 读交 `runtime_time_shared_read`，写沿 UC 权限故障投递。访问按实际线性地址选择 TEB 视图及字段宽度。TEB 栈、错误值及 x86 SEH 字段读写 GUEST 保存值。样本静态 TLS 根按承载 ABI 的默认样本表、真实根和显式写入规则处理。其余字节读写真实页 |
| `PAGE_GUARD` | 不建立直接访问项 | 经 GUEST 实际访问路径在 GUEST 完成本次真实访存；Windows 消费 guard、处理栈增长及实际异常，正常完成后直接交付结果，不再走 UC 无效访存与投递路径 |
| 其余页：`PAGE_NOACCESS`、未提交、保留或实际 R/W 不允许 | 不建立对应的直接访问项 | 由原 UC hook 消费，未消费时以 GUEST 原指令现场投递访问违例 |

页状态查询等内部查询的失败属于后端缺陷，沿地址来源和有效期修复，不作为页面语义结果，也不并入上表的实际访问路径或默认值。

TEB 环境字段偏移属于 Windows 10/11 x64 与 WoW64 x86 平台观察依据（对应公开字段见 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)）：x64 StackBase `0x8`、StackLimit `0x10`、LastErrorValue `0x68`、LastStatusValue `0x1250`、DeallocationStack `0x1478`、GuaranteedStackBytes `0x1748`。

TEB32 另含 ExceptionList `0x0`，其余字段按相同顺序依次为 `0x4`、`0x8`、`0x34`、`0xBF4`、`0xE0C`、`0xF78`。这些是当前后端环境读写及访存改道共同使用的字段偏移，不将它们扩展为完整 TEB 布局。静态 TLS 按样本固定 PE 字段寻址，仿真读取使用 thread 定义的固定样本表或当前系统根，不保存系统表镜像。GuaranteedStackBytes 的交接见[线程环境字段](../context.md#线程环境字段)。FLS 根字段不改道，读写真实 TEB 字节，边界见 [context 配对环境](../context.md#配对环境建立与回收)。

后端不保存、安装或改道 x64 TEB.ExceptionList，仿真与原生代码直接读写其真实字节。[x64 异常分派](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)使用函数表与展开数据，该字段没有后端交接消费者。上述环境字段只对当前承载线程自身改道；仿真读取其它线程的 TEB 时，访问真实页。

PE32 的 TEB64 字段由 [AMD64 context](../context.md#已配对线程的-amd64-原生往返) 读写，TEB64 的 TLS 和 FLS 字段沿系统真实存储。样本显式访问 TEB32 时使用同一 PE32 样本 TLS 逻辑。公开 UC 内存接口读写指定真实地址，仿真中的 TEB 环境改道只由 guest 指令触发。

仿真故障使用同一 Uc 的样本指令现场及实际故障地址投递。GUEST 原生代码触发 guard、栈增长或其它异常时，Windows 已经拥有原生现场并按原流程处理及续行；仿真无法直接访问的真实页由 access 在 GUEST 完成本次操作，不预先做一次探测；系统现场保留实际访问位置，不截获后重投递为 UC 故障。

```mermaid
flowchart TD
    U["Unicorn 访存语义判定"] --> SOURCE{"故障来源"}
    SOURCE -->|UC 自身| HOOK["原 Python 无效访存 hook"]
    SOURCE -->|真实 Windows 页面访问| NATIVE
    HOOK -->|脚本显式处理| CONT["按原 UC 语义继续或重试"]
    HOOK -->|未处理的仿真故障| INPUT["保存本次真实 UC 故障事实<br/>退出内层，准备系统记录与样本 CONTEXT"]
    INPUT --> WINDOWS["Windows/Wine 分派<br/>调用样本 VEH/SEH，完成修复、搜索与展开"]
    NATIVE["GUEST 原生代码产生的异常"] --> WINDOWS
    WINDOWS -->|系统恢复执行| CONT
    WINDOWS -->|到达标准未处理异常入口| UNHANDLED["已登记的未处理回调<br/>同一 context_switch 切回 HOST"]
    UNHANDLED --> PY["UC_ERR_EXCEPTION → Python 通知 / 介入<br/>不保证可靠恢复，不自动丢弃 pending"]
    WINDOWS -->|系统实际终止| END["原线程 / 进程终止"]
```

hook 明确要求继续时，重新读取可能被其修改的 CPU、地址和 TLB 状态。栈增长、写时复制、guard 与 SO 沿 Windows 原流程；通知消费者和未处理回调边界见 [runtime](../execute.md#真实调用返回与异常)。

### 虚拟内存适配入口

本线程 HOST、无项目锁、非 VEH；TLB/redirect 使用本线程 GUEST 视图。普通内部读取使用本处原生指针和 memcpy，不调用跨端读写服务。脚本 mem_* 的 UC 输出及资源契约归[接管内存接口](#接管内存接口)。

PE32 HOST 通过下列固定入口调用 AMD64 HOST。基址、长度和输出缓冲由当前帧持有，系统状态和实际完成范围沿同次调用交回。AMD64 执行单元绑定本进程 x64 ntdll 的对应入口，按真实 `PVOID` 和 `SIZE_T` 消费参数。 [初始化顺序](../../L3-loader/init.md#初始化顺序)

```c
/* wow64/memory/memory.h，PE32 固定入口。输出均仅借用至返回。 */
NTSTATUS wow64_call_amd64_memory_query(gaddr_t address, MEMORY_BASIC_INFORMATION64 *information);
/* 系统基本信息及 region 连续长度在本次高地址调用内取得。 */
NTSTATUS wow64_call_amd64_memory_query_segment(gaddr_t address, MEMORY_BASIC_INFORMATION64 *information,
    uint64_t *size, bool *managed, region_execute_t *current_x);
NTSTATUS wow64_call_amd64_memory_allocate(gaddr_t *base, uint64_t *size, DWORD type, DWORD protection);
NTSTATUS wow64_call_amd64_memory_protect(gaddr_t *base, uint64_t *size, DWORD protection, DWORD *old);
NTSTATUS wow64_call_amd64_memory_free(gaddr_t *base, uint64_t *size, DWORD type);
NTSTATUS wow64_call_amd64_memory_flush_instruction_cache(gaddr_t address, uint64_t size);

/* wow64/ntdll.h，进程期借用已加载的原生 ntdll。 */
extern NTSTATUS (NTAPI *wow64_amd64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
extern NTSTATUS (NTAPI *wow64_amd64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
```

### 页面视图的私有声明

```c
/* 取得系统区间并与 region 和改道范围取交集，info / current_x 交付本次查询结果。 */
static memory_access_view_t memory_view_query(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 *info, region_execute_t *current_x);
/* size 为区间上限；按当前线程已知 TEB/KUSER 边界交付 redirect 及连续长度。 */
static uint64_t redirect_segment(gaddr_t address, uint64_t size, bool *redirect);
/* state/protection 为系统查询结果，executable 来自 region；返回 UC 权限位。 */
static uint32_t view_perms(DWORD state, DWORD protection, region_execute_t executable);
```

### Unicorn 区间交付字段

```c
/* qemu/include/exec/cpu-defs.h：CPUIOTLBEntry 中的项目新增字段。
 * 原生布局；仅由 WinUc 填充和本次慢路径消费，不改变 TCG 快路径项布局。 */
uint64_t win_size; /* 从本 TLB 页首开始的连续同语义长度。 */
uint8_t win_fetch; /* memory_access_fetch_t。 */
uint8_t win_page; /* memory_access_page_t。 */
```
