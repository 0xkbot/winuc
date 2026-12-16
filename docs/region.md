# region：guest 归属、执行权限与执行缓存

本文定义 guest 范围、执行权限、[接管内存接口](#接管内存接口)、执行缓存版本及[模块状态](#模块状态)的发布与回收。

guest 地址与范围长度不随后端 PE 位数收窄：地址使用 `gaddr_t`，范围长度使用 `uint64_t`。构造时的表容量与宿主缓冲区长度使用 `size_t`，已发布表的记录数使用[固定 64 位字段](#模块状态)。Windows API 的原型保持所属 ABI；API 返回的地址与长度在消费其实际结果时扩展为内部范围，不能经宿主指针类型截断。

阅读顺序：[归属与取指](#职责) → [页面语义](#页面语义) → [块结构与更新接口](#接口与块结构) → [脚本内存操作](#接管内存接口) → [发布与回收](#模块状态)。

## 职责

guest 指按下表装载、映射与改权明确登记的样本地址范围；其余内存统称为**普通模块**，采用原生执行。guest 没有当前 X 权限就不能执行。X 相关变化由对应同原型 HOOK 与 UC 接口发布；样本显式写 API 的请求和结果保留行为日志，但不据此推导执行归属。取指时只消费 region，不再查询其它归属来源。

这里的“普通模块”是执行归属类别，不表示该地址一定属于一个 PE 模块。X 表示执行权限；region 保存样本可见的 X，真实页的执行权限则可能已被后端撤掉，用来触发 NX 接管。

| 登记来源 | 时点 | 去 X |
|---|---|---|
| 样本映像 | [UC_CTL_WIN_INIT](loader.md#装载) 在依赖前准备 NX，依赖与 TLS 登记成功后发布 region | 依赖初始化前撤 X，发布前不接管目标取指 |
| 样本分配或映射的内存 | 分配 HOOK 成功后；映射 HOOK 成功后经 [memory_add_mapped](#接口与块结构)（SEC_IMAGE 与普通视图） | 是，按 [CFG 有效调用目标](handlers/memory/protection-query.md#cfg-有效调用目标) |
| 不在 region 内的本进程页被样本改为带 X | Protect HOOK 原调用成功后（[memory_track_code](#接口与块结构)） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |
| 脚本经原接口映射的内存 | `uc_mem_map` 成功后（[接管内存接口](#接管内存接口)） | 是，按 [CFG 有效调用目标](handlers/memory/protection-query.md#cfg-有效调用目标) |
| 不在 region 内的页被脚本经 `uc_mem_protect` 标为带 X | Protect 成功后（memory_track_code） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |

普通模块映像页在实际 Protect(X) 纳入 region 后保留宿主 X：仿真控制流进入这些页时由仿真器执行，原生代码调用时仍原生执行。后端不备份这些页的权限或内容。WriteProcessMemory / NtWriteVirtualMemory 的样本请求与真实结果保留行为日志，原参数交 Windows；写入本身不发布 region，完成量不由后端替换、读取或复制。既有 region 的代码修改由实际字节一致性消费；其余映像或宿主 X 页保持普通执行归属，可通过 UC 改权或实际 Protect(X) 明确纳入。跨进程写入仍交 Windows，原调用返回后按 [memory 跨进程写入归档](handlers/memory/write-archive.md#跨进程写入归档) 保存满足条件的请求数据；Windows 内部写入仍由 Windows 处理。

下文所说的去 X、建立或维持 NX，都只用于我方执行接管干预。样本自身的 guard、不可访问保护及其异常仍沿 Windows 原请求和原处理路径执行，不因地址已受管而改写或修补。handler 按实际 API 结果更新 region；只有我方干预本身无法建立或收束时，才进入内部致命路径。

## 取指归属判定

```mermaid
flowchart TD
    fetch[仿真取指] --> hit{region 命中？}
    hit -->|是| executable{current_x 为真？}
    executable -->|是| exec[按页面语义读取当前页指令字节]
    executable -->|否| fault[报告 guest 取指 AV，ExceptionInformation 第 0 项为 8<br/>不登记、不执行该页，交 env 投递]
    hit -->|否：普通模块| native[交 dispatch 按原目标进入原生域<br/>能否执行由 Windows 决定]
    exec --> cache[按代码一致性核对翻译与当前字节，再执行指令]
```

判定点在读取指令字节处（原 Unicorn 报告 `UC_ERR_FETCH_UNMAPPED` 的位置）。Unicorn 2.1.4 的 `translator_loop` 与 `disas_insn` 先以 `uc_addr_is_exit` 判断 `until` / exits，命中即停止，不读取指令字节；此前 `tb_gen_code` 取代码页只填 TLB（`accel/tcg/translator.c`、`target/i386/translate.c`、`accel/tcg/cputlb.c`）。因此终点先于归属判定生效。真实返回与展开入口按普通原生目标执行；仿真 store 不触发登记，每次实际访问仍遵循[页面语义](#页面语义)。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；只有[完整归属条件](runtime/execution.md#nx-交接)成立的我方执行 AV 才由后端认领。样本自身 guard 与不可访问保护不被后端认领，也不因 region 存在或 `current_x` 为 true 而改写或修补。

| 本次实际访问的故障 | 上报与处理 |
|---|---|
| guest 取指、读或写不可访问，或所需页状态查询失败 | 由 [GUEST 探测](runtime/memory.md#真实地址访存模型)取得实际访问结果；AV 字段及跨页故障地址见[访问违例](exception.md#访问违例) |
| 样本一次性 `PAGE_GUARD` 违例 | Windows 先消费 guard，再按 guest 故障现场交接；见[一次性 PAGE_GUARD](exception.md#一次性-page_guard) |
| 真实线程样本栈的 guard 边界 | GUEST 探测交 Windows 增长；失败按 guest 故障现场交接，见[栈增长与栈溢出](exception.md#栈增长与栈溢出) |

跨页、向量、部分完成与故障上报语义归 [异常交接 访问违例](exception.md#访问违例)，不使用后端必要访存的致命路径。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。

## 接口与块结构

region 的块结构与核心接口如下，内部声明位于 `region.h`。当前表、发布根与读者计数器均由 region 唯一持有，内部布局定义在 `region_int.h`，只供本模块的写者和共享读实现使用。HOST 与 PE32 内嵌 AMD64 读者使用同一份当前状态；runtime 不读取表布局或操作读者计数。

```c
typedef struct region_info {
    gaddr_t base;
    uint64_t size;                 // region 发布的当前块范围，不随 HOST 指针宽度收窄
    bool current_x, allocation_x;   // region 发布当前/登记 X；供取指和查询视图读取
    bool host_x;                    // 样本改过的普通模块映像页：保留宿主 X、不去 X；memory_track_code 写，
                                    // Protect HOOK 读并以原请求直接调用；其余块为 false
} region_info_t;

/* 修改 region 当前块时持独占锁，snapshot 复制时持共享锁；锁内只读写元数据。
 * 分配、guest 访问、系统查询及 Unicorn 操作在锁外。 */
extern SRWLOCK region_lock;
/* 全局版本：每次拓扑发布后、或实际 decommit 后以 release 原子加一；emu 以 acquire 读取并与本实例已同步的值比较，
 * 不等即在继续执行前同步 TLB 与翻译缓存，不需查表即可判断有无变化。 */
extern _Atomic(uint64_t) region_version;
void region_init(void);
// 按值返回；先登记原子读者借用、再加载当前表，复制完结束借用；无锁、不等待、不分配，可在 VEH 调用。
bool region_lookup(gaddr_t p, region_info_t *out);
// Windows 已完成实际操作；当前线程、无项目锁/VEH。
// 只更新既有块的 current_x，保留登记 X；不在 region 内的带 X 缺口由 memory_track_code 登记。
void region_protect(gaddr_t p, uint64_t n, bool x);
// 新范围登记：[p, p+n) 成为 guest，current_x = allocation_x = x，host_x 为 false；覆盖既有交集。
// 调用方：分配 / 映射 HOOK 成功后、uc_mem_map。
void region_add(gaddr_t p, uint64_t n, bool x);
// 真实 release/解除映射后撤销当前范围，使相应执行缓存失效。
void region_remove(gaddr_t p, uint64_t n);
// 真实 decommit 后只推进全局 region_version；不拆片、不发布表，保留归属及当前/登记 X。
void region_decommit(void);
/* 只登记带 X 的缺口；既有块保留。host_x 由 memory 消费 Windows 页面来源后给出。 */
void region_track(gaddr_t p, uint64_t n, bool host_x);
// 列出当前全部块（uc_mem_regions 使用）：*count 为块数，返回私有堆数组，所有权移交调用方，以 common_free 释放。
region_info_t *region_snapshot(size_t *count);
```

表项存在即表示该范围属于 guest；提交、R/W 和 guard 状态仍由 Windows 提供。`current_x` 表示当前 guest 执行权限，`allocation_x` 表示登记时的执行权限，两者分别用于 Protect 与 AllocationProtect 查询视图。decommit 保留归属以及当前和登记时的 X，访问会因 Windows 的实际未提交状态而失败；只有 release 或解除映射才撤销范围。实际系统状态统一通过 [common_query_guest](common/access.md#系统入口与对象身份) 取得固定 64 位 `MEMORY_BASIC_INFORMATION64` 查询结果，本模块不另设查询接口。

| 操作 | 当前状态与执行缓存 |
|---|---|
| 新范围登记 | 建立归属及当前/登记 X |
| 实际完成写入 | region 不参与；字节变化由 emu 的[代码一致性](runtime/translation.md#代码一致性)在执行前发现并重译 |
| Protect | 提交实际当前 X 与范围变化，使受影响执行映射失效 |
| decommit | 不改变拓扑及当前/登记 X，只推进全局版本，使各实例重新取得 Windows 实际页状态 |
| release / 解除映射 | 撤销实际范围的表项和执行映射 |
| 同址重新登记 | 按新范围建立当前状态，不复用已撤销的执行映射 |

`region_version` 是 region 唯一的执行缓存版本。各 Uc 保存自身已同步到的版本值，不保存逐块版本。拓扑更新发布新根后，通过 `atomic_fetch_add_explicit(..., 1, memory_order_release)` 推进版本。decommit 使用同样的原子加一，不复制或拆分当前表，因此两类写入不会覆盖彼此的递增。

承载线程在继续执行前读取该版本，并同步所需缓存。字节变化不推进 `region_version`；runtime 在实际翻译块入口比较当前代码与该块的译码字节，按[代码一致性](runtime/translation.md#代码一致性)契约处理。具体缓存同步见 [emu](runtime/README.md#emu)。

### 执行缓存

region 只发布拓扑与权限版本，字节变化由 [runtime 代码一致性](runtime/translation.md#代码一致性)处理；FlushInstructionCache 不需要 HOOK。改权成功时，后端按真实范围更新 X 和块边界；普通返回不推进 `region_version`。

### 登记范围推进

`memory_track_code` 在 Protect 成功后执行；请求范围允许混有已登记块与未登记页。

```c
/* memory.h；本线程、无后端锁、非 VEH。系统查询与撤 X 在锁外完成，
 * 实际失败沿原有致命边界处理；不转移资源所有权。 */
bool memory_track_code(gaddr_t p, uint64_t n);
```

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

```c
typedef struct memory_mapping memory_mapping_t;
/* 本线程、无项目锁、非 VEH；系统查询/撤 X 实际失败沿 common 致命边界。 */
memory_mapping_t *memory_mapping_prepare(gaddr_t base, uint64_t size);
void memory_mapping_publish(memory_mapping_t *mapping); /* 消费所有权 */
void memory_mapping_discard(memory_mapping_t *mapping); /* 消费所有权 */
```

## 接管内存接口

本节记录 WinUc 所使用的底层真实地址适配及当前实现行为。脚本通过 WinUc 的内存方法访问同一进程地址空间，底层协作见 [runtime](runtime/interfaces.md#接管实例上的接口)；接口设计遵守[项目定位](README.md#项目定位)，不由与普通 Uc 的差异推导额外能力要求。

[接管实例](runtime/interfaces.md#定制接口)通过原 Unicorn 接口管理内存，直接作用于真实进程内存，并按请求中的 `UC_PROT_EXEC` 确定 X 权限。脚本经原接口映射或标为可执行的内存即为样本代码，与样本经 HOOK 分配、改权的内存采用同一套登记与去 X 规则。调用方按接口约定传入地址、长度和权限，后端不重复执行 Unicorn 的参数预检；实际分配和改权结果由 Windows 决定。

WinUc 直接使用真实 Windows 地址，不建立独立的 Unicorn 地址映射；`uc_mem_map_ptr`、`uc_mmio_map` 返回 `UC_ERR_ARG`（见 [runtime 接管实例上的接口](runtime/interfaces.md#接管实例上的接口)）。普通实例上的这两个接口保持原语义。调用发生在调用方线程的 HOST 域，可位于用户 hook 内；调用时无项目锁，且不在 VEH 中。region 更新推进全局 `region_version`，各 Uc 在继续执行前按[执行缓存](#执行缓存)同步。

| 接口 | 实际操作 | region | 结果 |
|---|---|---|---|
| `uc_mem_map(addr, size, perms)` | 对新范围按系统分配粒度保留地址，只提交请求页；位于同实例已有保留范围内时直接提交。按原权限提交，仅实际 X 请求成功后撤 X | 成功段登记为 guest，`current_x` 与 `allocation_x` 取 `perms & UC_PROT_EXEC` | 分配失败返回 `UC_ERR_MAP`；已完成段保留；撤 X 失败走内部致命路径 |
| `uc_mem_protect(addr, size, perms)` | 按原请求执行真实 Protect。成功后，与原生 handler 共用 NX／region 处理流程，按既有块、`host_x` 与缺口逐段处理，覆盖完整请求范围 | 更新既有块 current_x，并登记结果带 X 的缺口 | Protect 失败返回 `UC_ERR_ARG`，不提交 region；我方撤 X 失败走内部致命路径 |
| `uc_mem_unmap(addr, size)` | 按实际保留边界逐段 `MEM_DECOMMIT`；地址保留到所属实例关闭，期间可由同实例重新提交 | 真实完成段 `region_remove` | 失败返回 `UC_ERR_ARG`，不回滚已完成段 |
| `uc_mem_regions` | 不改变 Windows 状态；逐块按 Windows 属性区段与 region 取交集 | R/W 取该段实际可访问性，X 取实际可访问性与 current_x 的交集；guard 和不可访问页与 uc_vmem_* 使用同一访问视图 | 返回分段后的样本视图，不用首页属性代表整块 |
| `uc_vmem_translate`（原接口） | 无地址翻译 | — | 输出等于输入地址 |

### 脚本读写与页面权限

`uc_mem_read` / `uc_mem_write` 按 Windows 当前连续区段读写本进程；这两个脚本接口不受 guest 页保护限制。需要时临时取得读写权限：只读或 COW 文件视图使用 `PAGE_WRITECOPY`，可共享写的视图保持共享写入。

复制外围的真实 `__finally` 恢复本次改权前的实际保护；恢复可执行保护时使用 `PAGE_TARGETS_NO_UPDATE` 保留 CFG 目标信息。普通 API 参数访问不使用该路径。

不发布字节通知或额外代码代次；TB 在执行入口消费实际译码字节与页面执行语义，见[代码一致性](runtime/translation.md#代码一致性)。实际未完成返回 `UC_ERR_READ_UNMAPPED` / `UC_ERR_WRITE_UNMAPPED`；已完成前缀保留；我方保护恢复失败进入已有致命边界；内部调用保护两个当前错误值。

`uc_vmem_read` / `uc_vmem_write` 同 `uc_mem_read` / `uc_mem_write`；调用方按约定传入零或单一 READ / WRITE / EXEC，`prot` 按样本视图逐页核对（X 取 region 当前 X，R/W 取 Windows 实际保护，guard 与 `PAGE_NOACCESS` 页不可读）。region 与错误结果同上述读写接口；实际页面权限不满足返回 `UC_ERR_READ_PROT` / `UC_ERR_WRITE_PROT` / `UC_ERR_FETCH_PROT`；不另设 `prot` 参数预检。

脚本读写每个区段直接复制，完整完成后才推进到下一段。读取失败返回错误，调用方不得消费该次读取的输出。脚本写入在每个区段完整复制并归还本次临时保护之后，对该区段调用原生 `NtFlushInstructionCache`，保留脚本修改代码后继续原生执行的能力；实际刷新失败返回 `UC_ERR_WRITE_UNMAPPED`，已写入字节保留。复制失败时不声称精确的部分完成量，不回滚实际写入；先前完整完成的区段继续保留。底层复制仅处理实际访存异常，权限转换及恢复由本接口负责。指令缓存刷新要求见[FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache)；Unicorn 翻译缓存继续按[runtime 代码一致性](runtime/translation.md#代码一致性)消费实际字节。

### 脚本分配归属

memory 模块是脚本 reservation 记录的唯一持有者。记录包含实际 `base`、`size`、所属 `runtime_instance *owner` 及链表链接，只回答资源归属。Windows 仍持有提交、保护和内容，region 持有样本登记；后端不另存有效页 bitmap 或实例侧副本。`region_lock` 仅保护记录的查询、发布与移除，系统调用、私有堆分配释放及 region 更新均在锁外执行。

```c
struct runtime_instance;
/* 本线程、非 VEH、无后端锁；内部保护两个错误值。每段完成后更新 region。 */
uc_err memory_script_map(struct runtime_instance *owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* loader 原始二进制装载：本线程、非 VEH、无后端锁。
 * *base 输入 Windows 分配地址请求，成功后输出实际基址；size 为请求字节数。
 * 按 perms 提交并完成 NX/region 登记；取得的 allocation 归 owner，memory_script_close 释放。
 * 实际 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
uc_err memory_script_allocate(struct runtime_instance *owner, gaddr_t *base,
                              uint64_t size, uint32_t perms);
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
void memory_script_close(struct runtime_instance *owner);
/* 真实 MEM_RELEASE 成功后消费，撤销范围内的唯一归属记录。 */
void memory_script_released(gaddr_t base, uint64_t size);
/* Windows 改权成功后共用：按完整范围提交 NX／region，返回是否撤 X。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
```

```mermaid
stateDiagram-v2
    [*] --> 保留: WinUc.mem_map 取得真实 reservation，登记 owner
    保留 --> 已提交: 提交请求页，撤 X 并登记 region
    已提交 --> 保留: mem_unmap 撤提交并移除目标 region
    保留 --> 已提交: 同 owner 同址或邻页重新提交
    保留 --> [*]: owner 关闭，按实际 base 整块释放
    已提交 --> [*]: owner 关闭或样本真实 MEM_RELEASE 成功
```

memory_script_allocate 为 loader 的原始二进制提供同一套 reservation、NX 与 region 归属，不另建 loader allocation 列表。它把地址与长度直接交 Windows 保留并提交，按实际基址记录 owner 并将带 X 的页发布为 guest；实际地址请求失败不改用其它地址、不探测备用范围。loader 写入文件字节后仍由该唯一记录持有资源；构造中的后续 IO 失败或实例关闭均调用 memory_script_close 释放。新增接口不改变 uc_mem_map 的原地址和权限契约。

同一保留范围只属于一个实例，后端不建立跨 owner 的子分配协议；地址冲突由真实 Windows 分配结果处理。`mem_unmap` 后，该保留范围尚未释放，外部分配不能占用，同一 owner 可以重新提交。跨保留范围的脚本请求逐段完成，逐段消费实际结果，不增加事务或回滚。新取得且提交失败的 reservation 在失败出口释放；已经完成的提交段保留。

样本真实调用 `VirtualFree`／`VirtualFreeEx`／`NtFreeVirtualMemory` 并成功完成 `MEM_RELEASE` 时，后端同时撤销对应的脚本归属和 region，之后 owner 关闭不会重复释放。同类 `MEM_DECOMMIT` 不改变 reservation 归属。

实例关闭时，memory 直接释放记录中属于该实例的剩余保留范围，不以事前查询或静默跳过代替资源清理；实际释放失败沿后端内部失败边界处理。依据：[VirtualAlloc 的保留粒度与页提交](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)、[VirtualFree 的撤提交与整块释放](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

## 模块状态

```mermaid
flowchart LR
    writer[region_lock 串行拓扑写者] --> topology[范围 / X：顺序复制并拆分当前表<br/>追加时合并相邻等价段]
    topology --> publish[原子发布到 region.c 私有原子根]
    publish --> cache[原子递增全局 region_version]
    cache --> retire[old 加入待回收链]
    retire --> zero{本次发布观察到读者归零？}
    zero -->|是| detach[锁内取出待回收链]
    zero -->|否| keep[保留链，供后续写调用回收]
    detach --> unlock[释放 region_lock]
    unlock --> reclaim[锁外释放取出的旧表]
    keep --> done[释放 region_lock 并返回]
    enter[读者原子加一] --> root[加载当前根并按值读取]
    root --> leave[完成读取后原子减一]
    leave -.-> zero
    decommit[实际 decommit] --> cacheonly[只原子递增全局 region_version]
```

拓扑更新按实际范围拆分块并补齐缺口；容量分配在锁外完成。锁内不访问 guest、不运行 Unicorn，也不调用可回调的 API。region 不建立第二份当前块表、页内容副本或写事务。

新表中的所有保留段、交集段和新增缺口都经同一追加动作写入。只有相邻段的 `current_x`、`allocation_x`、`host_x` 全部相同时才合并；缺口或任一 X 值不同都会保留边界。`region_snapshot` 返回合并后的当前块。

`region.c` 唯一定义发布根与原子活动读者计数。所有锁外表读取都按“原子加一 → 加载根 → 读取并复制 → 原子减一”的顺序借用，计数及根操作采用顺序一致原子序列。`region_read.c` 共源编译为两种 ABI 的 `region_lookup`，直接引用本模块的同一发布根和计数器；两种入口无论命中与否都会结束借用。`region_init` 在 VEH 登记前发布初表，不通过 runtime 配置传递根或计数器地址。

`region_update` 与 `region_snapshot` 在锁外读取当前块数、估计分配容量时，也遵守该协议，并在借用结束后才分配。snapshot 的实际复制仍在共享锁内完成。读者不会跨 Unicorn 执行、原生调用或等待持有表指针；VEH 不取项目锁、不等待，也不分配。

```c
/* region_int.h：两种 ABI 共享固定 64 位根地址、计数及回收链地址。 */
typedef uint64_t region_owner_word_t;
typedef struct region_table {
    region_owner_word_t count;
    region_owner_word_t retired_next;
    region_info_t blocks[];
} region_table_t;
/* 仅 region 模块内部可见；region.c 唯一定义，进程期有效，顺序一致原子访问。 */
extern _Atomic(region_owner_word_t) region_current_table;
extern _Atomic(region_owner_word_t) region_readers;
```

写调用把被替换的 old 表加入待回收链。如果本次发布观察到读者归零，写调用就取出整条链，在锁外释放，而不等待被分析暂停的读者。顺序一致原子序列保证：仍能加载 old 表的读者先登记；读者归零后，新读者只加载新根。VEH 读取不等待写者。

`region_lock` 与旧表回收由 region 管理；当前表根私有于 region，不复制每块的 X 或缓存版本。文件、section 的资源和映射寿命仍由 Windows 管理。只有解除映射成功后才提交实际范围变化，关闭这些句柄不会撤销仍存在的 region。

### 两种 ABI 的表访问

两种 ABI 的读者都按同一固定 64 位布局访问根、计数和表块，指针按实际 ABI 取回，不增加窄化校验。权威存储只在 HOST 编译版本定义，原生编译版本的 region_add / protect / remove / decommit / track 只将本次固定宽度实参同步交给相应 HOST 函数，执行真实表发布和回收；不把策略、锁或表复制到另一份实现。锁外返回的只有 region_info_t 值，表指针不越过本次借用。

region_read.c 跨 ABI 使用同一 region_lookup 接口与链接目标，不另存原生查找表。根地址、借用计数及表内 owner 地址与计数使用固定 64 位布局。根、读者计数、表、回收链、叶锁与版本均由同一 HOST 所有者持有，不因共源编译再定义状态。

### 分析暂停期间的元数据

真实线程可以在 region 读侧停住。region 的待回收链持有旧的不可变表；后续写调用观察到活动读者归零后才释放旧表，不等待暂停的读者。分析暂停前取得 `region_lock`，排除在途写者；真实 SuspendThread 完成后释放锁，分析端仍使用同一发布表。该锁只保护 region 元数据，不替代样本的 Windows 对象同步。

memory_add_mapped / memory_track_code 属于 memory.h：前者消费映射后的实际保护并撤 X，后者消费实际可执行缺口并按 MEM_IMAGE 决定 host_x。region 不查询 Windows、不调用 memory；memory 通过 region_track 保留已有块，仅发布新缺口。
