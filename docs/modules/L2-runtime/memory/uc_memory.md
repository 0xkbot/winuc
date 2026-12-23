# uc_memory：UC 内存入口与真实地址访存

本页是[内存](memory.md)中 `uc_memory.c` 的完整契约。

## 访存总览

guest 地址即本进程真实地址；原生 API 和仿真访问使用同一地址，页面实际可访问性由 Windows 决定。

```mermaid
flowchart LR
    CPU["Unicorn 样本指令"] -->|取指归属与 X| ACCESS["access：region 判定"]
    CPU -->|实际读写| TLB["Windows 页面视图 / TLB"]
    TLB -->|普通页| REAL["真实地址"]
    TLB -->|TEB / KUSER| REDIRECT["GUEST 环境字段 / 固定样本表<br/>time_shared_read"]
    TLB -->|guard / 保护不允许 / 未提交| GUEST["GUEST 实际访问<br/>Windows 原异常分派"]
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

**共享页：**guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [time_shared_read](../time.md#时间视图公共声明)，按时间视图及画像字段返回，其余字节为真实页内容，见 [共享页与 TSC](../time.md#共享页与-tsc)；该页只读，实际写入在 GUEST 交 Windows 处理。

## 区间访问视图

runtime_memory_query 一次 VirtualQuery 取得连续同属性系统区间，再与 region 的连续 managed/current_x 范围及 TEB/KUSER 改道边界取交集。base 等于请求地址，size 是从该地址起可统一消费的长度；页只是属性变化和 TLB 安装的最小单位。region 的 allocation_x/host_x 仍服务各自原消费者，不阻止本次相同执行语义的连续消费。

取指未登记范围交原生执行；受管但未提交、guard、NOACCESS 的范围交 GUEST 实际访问；其余受管范围按 current_x 选择仿真或原 UC 取指权限 hook。rw 只记录真实页面允许的读写。查询不探测实际内容、不消费 guard、不修改保护。

```mermaid
flowchart TD
    QUERY["本线程 HOST：VirtualQuery 一次取得系统区间"] --> REGION["region_access_segment：命中段或缺口<br/>合并相邻 managed/current_x 相同范围"]
    REGION --> VIEW["与 TEB / KUSER 改道边界取交集<br/>局部 runtime_memory_view_t"]
    VIEW --> FILL["TLB 按页安装权限和改道<br/>CPUIOTLBEntry 写入 win_size / win_fetch"]
    FILL --> ACCESS["当前慢路径按值消费区间<br/>同语义跨页保留原宽度"]
    ACCESS --> CHANGE["hook / GUEST 往返后结束旧视图有效期<br/>实际结果直接交付，后续访问重新查询"]
```

Windows 与 region 各自持有系统状态和执行归属；view 仅由本次查询帧持有。TLB 的 win_size/win_fetch 随项替换、victim 迁移和失效，慢路径从本次填充读取，不建立跨回调区间缓存。系统内存变更继续由实际完成点发布原缓存失效；SMC 和 watchpoint 的页级信息不由区间属性取代。

## UC 内存入口与页面视图

对应目标实现：`src/backend/runtime/memory/uc_memory.c`。本文件将UC内存请求适配为真实地址操作；分配归属由 [分配归属](memory.md#脚本分配归属)处理。

```c
typedef enum runtime_fetch {
    RUNTIME_FETCH_EMULATE,
    RUNTIME_FETCH_WINDOWS,
    RUNTIME_FETCH_NATIVE,
    RUNTIME_FETCH_FAULT,
} runtime_fetch_t;
typedef struct runtime_memory_view {
    gaddr_t base;
    uint64_t size;
    uint32_t rw; /* UC_PROT_READ / WRITE。 */
    runtime_fetch_t fetch;
    bool redirect;
} runtime_memory_view_t;
/* 本线程 HOST、无项目锁、非 VEH；从 address 开始返回连续同语义区间。
 * 结果按值交付，不取得内存引用；系统查询实际失败沿既有致命边界。 */
runtime_memory_view_t runtime_memory_query(gaddr_t address);
/* 当前承载线程的页归属查询；只回答是否需 GUEST TEB 字段改道，不保存页面副本或跨调用借用。 */
bool runtime_teb_page(gaddr_t page);
/* 按 address/size 读取 GUEST 环境字段或实际页；不取得对象，原生异常交系统。
 * 样本 PE 对应的静态 TLS 根字段按实际重叠字节处理：
 * allocation 非空或 root_written 为 true 时返回 runtime_tls_view.root，
 * 否则读取真实 TEB 当前字段，不返回初始化快照。
 * 只使用该固定 PE 的字段宽度；PE32 切入 AMD64 不增加另一套样本表。 */
uint64_t runtime_redirect_read(uint64_t address, unsigned size);
/* 按本次实际宽度写 GUEST 环境字段或真实页；原生异常交系统。
 * 静态 TLS 根写入在上述当前可见值上合并重叠字节，保存 root 并置 root_written=true，
 * 包括显式写入 0；不写真实 TEB，不转移自定义根或其数据的释放责任。
 * PE32 字段按 4 字节消费，保存到内部地址时零扩展；其他环境字段沿原契约。 */
void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value);
/* HOST、无项目锁、非 VEH；write 选择读写，size 为字节数。
 * prot=0 表示公开 mem_* 权限处理，否则为单一 READ / WRITE / EXEC。
 * 逐段复制、保护恢复及失败后的结果见脚本读写流程图。 */
uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write);
/* 严格按address映射：新范围按系统粒度保留，仅提交请求页；同Uc已有reservation内直接提交。
 * 成功段的current_x/allocation_x取perms中的EXEC，真实X请求成功后撤X并登记region，按完成点发布实际范围失效。
 * Windows分配失败返回UC_ERR_MAP，已完成段保留；我方撤X失败沿内部致命边界。
 * reservation归uc，由关闭路径释放；不同于Python鸭子方法的首选地址分配。 */
uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按perms请求真实Protect；成功后与原生handler共用NX/region完成流程（含实际范围失效发布），
 * 按既有块、host_x和缺口处理完整范围，更新current_x并登记结果带X的缺口。
 * Protect失败返回UC_ERR_ARG且不发布region；我方撤X失败沿内部失败边界。 */
uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms);
/* 按Windows当前区段与请求范围的交集逐段MEM_DECOMMIT，移除实际完成段的region并发布该范围失效。
 * reservation保留至uc关闭，同Uc可重新提交；失败返回UC_ERR_ARG，已完成段不回滚。 */
uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size);
/* 将region块与Windows属性区段取交集，输出分段样本视图；不改变系统状态。
 * R/W取该段实际可访问性，X取可访问性与current_x的交集，guard/noaccess与uc_vmem_*一致，
 * 不用首页属性代表整块。 */
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count);
```

### 接管内存接口

本节定义 WinUc 底层真实地址适配的目标接口契约。脚本通过 WinUc 的内存方法访问同一进程地址空间，公开方法见 [Python 接口](../../../python.md#内存寄存器与-cpu-context)；接口设计遵守[项目定位](../../../architecture.md#项目定位)，不由与普通 Uc 的差异推导额外能力要求。

[接管实例](../../L3-loader/init.md#c-控制接口)通过原 Unicorn 接口管理内存，直接作用于真实进程内存，并按请求中的 `UC_PROT_EXEC` 确定 X 权限。脚本经原接口映射或标为可执行的内存即为样本代码，与样本经 HOOK 分配、改权的内存采用同一套登记与去 X 规则。调用方按接口约定传入地址、长度和权限，后端不重复执行 Unicorn 的参数预检；实际分配和改权结果由 Windows 决定。

WinUc 直接使用真实 Windows 地址。Windows/Wine 接管下，Python 的 `mem_map_ptr` 与 `mmio_map` 是同名鸭子方法：从 Windows 地址空间取得实际范围，传入地址仅为首选请求，返回最终地址；不沿用原 UC 的外部缓冲映射或 MMIO 回调模型，不修改 `uc_mem_map_ptr` / `uc_mmio_map` 的公开 C 原型。普通实例保持原 UC 语义。调用发生在调用方线程的 HOST 域，可位于用户 hook 内；调用时无项目锁，且不在 VEH 中。映射、改权与解除映射的失效由完成点按[变更失效发布](memory.md#变更失效发布)发布范围事件，各 Uc 在自身 HOST 执行边界消费。

Python mem_map_ptr 使用请求perms，mmio_map 使用默认 UC_PROT_ALL。两者均成功返回最终地址整数，分配失败抛 UcError(UC_ERR_MAP)；ptr不参与复制或别名映射，不登记MMIO回调或借用用户数据。uc_vmem_translate 的输出始终等于输入地址。

这两项首选地址分配直接消费 Windows 的实际分配结果，不预查地址是否空闲，不枚举备用地址。实际基址是后续访问、映射登记及解除映射的唯一地址来源；申请值与实际值不同不构成失败。这两项变更不改变 `uc_mem_map` 的指定地址契约。

分配、解除映射和关闭的所有权见[脚本分配归属图](memory.md#脚本分配归属)；ptr、MMIO 回调及用户数据不参与本次分配的借用或回收。

### 脚本读写与页面权限

```mermaid
flowchart TD
    INPUT["HOST：runtime_mem_access<br/>按 Windows 当前区段推进"] --> CHECK{"prot"}
    CHECK -->|0：公开 mem_*| TEMP["必要时临时取得 R/W<br/>只读或 COW 视图用 WRITECOPY，共享写保持共享"]
    CHECK -->|READ / WRITE / EXEC：vmem_*| VIEW["R/W 取 Windows，X 取 region<br/>权限不足返回 UC_ERR_*_PROT"]
    TEMP --> COPY["本处原生指针 memcpy"]
    VIEW --> COPY
    COPY -->|本段完整完成| ADVANCE["推进已完成前缀"]
    COPY -->|实际访问失败| ERROR["返回 READ_UNMAPPED / WRITE_UNMAPPED<br/>保留已完成前缀，不消费失败段读输出"]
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

接管实例没有引擎私有 RAM。Unicorn 的软件访存映射使用 guest 地址直接定位本进程真实页：页面的提交和读写权限取自 Windows 的基本页面查询结果，样本可见执行权限取自 region。HOST 的原 x86 页查询继续沿 WoW64 原系统路径使用。高地址访问由64位后端承担；查询地址、长度和结果布局再按实际系统入口的 ABI 无损交付，见 [实际系统调用边界](../../L1-common/core.md#初始化与状态)。runtime_memory_query 交付连续范围，TLB 按页安装下表的直接访问、字段改道或实际访问路径；无直接权限的项不能命中对应快路径。

本线程 TEB 的栈边界、错误值和 x86 SEH 字段对应配对的 GUEST 保存值；静态 TLS 指针只提供仿真样本寻址，系统原根保持不变。改道不使实例取得线程环境所有权，也不另建切换机制。

| 页 | TLB 项 | 访问 |
|---|---|---|
| 已提交、无 `PAGE_GUARD`、非 `PAGE_NOACCESS` 的普通页 | 直接项，读写权限取 Windows 当前保护（`PAGE_WRITECOPY` 系列视为可写，写时复制由 Windows 完成），取指另按 [region 取指归属](access.md#取指归属判定) | 生成代码直接读写真实地址 |
| KUSER_SHARED_DATA 页；本线程真实 TEB 中含环境字段的页（32 位构建使用 TEB32，64 位构建使用 TEB64） | 改道项，每次访问进入回调 | KUSER 读交 `time_shared_read`，写在 GUEST 交 Windows 处理；TEB 栈、错误值及 x86 SEH 字段读写 GUEST 保存值；样本静态 TLS 根按本页 `runtime_redirect_read/write` 的默认样本表、真实根和显式写入规则处理；其余字节读写真实页 |
| `PAGE_GUARD` | 不建立直接访问项 | 经 GUEST 实际访问路径在 GUEST 完成本次真实访存；Windows 消费 guard、处理栈增长及实际异常，正常完成后直接交付结果，不再走 UC 无效访存与投递路径 |
| 其余页：`PAGE_NOACCESS`、未提交、保留或实际 R/W 不允许 | 不建立对应的直接访问项 | 经 GUEST 实际访问路径完成本次真实访问；Windows 修复后直接交付结果，最终未处理才通知 UC |

页状态查询等内部查询的失败属于后端缺陷，沿地址来源和有效期修复，不作为页面语义结果，也不并入上表的实际访问路径或默认值。

TEB 环境字段偏移属于 Windows 10/11 x64 与 WoW64 x86 平台观察依据（对应公开字段见 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)）：x64 StackBase `0x8`、StackLimit `0x10`、LastErrorValue `0x68`、LastStatusValue `0x1250`、DeallocationStack `0x1478`、GuaranteedStackBytes `0x1748`。

TEB32 另含 ExceptionList `0x0`，其余字段按相同顺序依次为 `0x4`、`0x8`、`0x34`、`0xBF4`、`0xE0C`、`0xF78`。这些是当前后端环境读写及访存改道共同使用的字段偏移，不将它们扩展为完整 TEB 布局。静态 TLS 按样本固定 PE 字段寻址，仿真读取使用 thread 定义的固定样本表或当前系统根，不保存系统表镜像。GuaranteedStackBytes 的交接见[线程环境字段](../context.md#线程环境字段)。FLS 根字段不改道，读写真实 TEB 字节，边界见 [context 配对环境](../context.md#配对环境建立与回收)。

后端不保存、安装或改道 x64 TEB.ExceptionList，仿真与原生代码直接读写其真实字节。[x64 异常分派](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)使用函数表与展开数据，该字段没有后端交接消费者。上述环境字段只对当前承载线程自身改道；仿真读取其它线程的 TEB 时，访问真实页。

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
    WINDOWS -->|到达标准未处理异常入口| UNHANDLED["已登记的未处理回调<br/>同一 context_transfer 切回 HOST"]
    UNHANDLED --> PY["UC_ERR_EXCEPTION → Python 通知 / 介入<br/>不保证可靠恢复，不自动丢弃 pending"]
    WINDOWS -->|系统实际终止| END["原线程 / 进程终止"]
```

hook 明确要求继续时，重新读取可能被其修改的 CPU、地址和 TLB 状态。栈增长、写时复制、guard 与 SO 沿 Windows 原流程；通知消费者和未处理回调边界见 [runtime](../execute.md#真实调用返回与异常)。

### 虚拟内存适配入口

本线程 HOST、无项目锁、非 VEH；TLB/redirect 使用本线程 GUEST 视图。普通内部读取使用本处原生指针和 memcpy，不调用跨端读写服务。脚本 mem_* 的 UC 输出及资源契约归[接管内存接口](#接管内存接口)。

### 页面视图的私有声明

```c
/* Windows 查询结果为本帧借用；组合 region 与改道区间，不再次查询系统。 */
static runtime_memory_view_t memory_view(gaddr_t address,
    const MEMORY_BASIC_INFORMATION64 *info);
/* size 为区间上限；按当前线程已知 TEB/KUSER 边界交付 redirect 及连续长度。 */
static uint64_t redirect_segment(gaddr_t address, uint64_t size, bool *redirect);
/* state/protection 为系统查询结果，executable 来自 region；返回 UC 权限位。 */
static uint32_t view_perms(DWORD state, DWORD protection, bool executable);
```

### Unicorn 区间交付字段

```c
/* qemu/include/exec/cpu-defs.h：CPUIOTLBEntry 中的项目新增字段。
 * 原生布局；仅由 WinUc 填充和本次慢路径消费，不改变 TCG 快路径项布局。 */
uint64_t win_size; /* 从本 TLB 页首开始的连续同语义长度。 */
uint8_t win_fetch; /* runtime_fetch_t。 */
```

## WoW64 高地址公开访问

PE32 `runtime_mem_access` 使用固定 `wow64_mem_access` ABI 边界进入同源 AMD64 完整处理体；prot、写入方向、完整地址及长度、Uc 和缓冲借用保持原原型。系统区间查询输出 `MEMORY_BASIC_INFORMATION64`，按完整数值消费 BaseAddress，PE32 不以自身指针宽度解释高地址。

实际复制、局部 `__except`、保护恢复 `__finally`、写入尝试区段失效和原生指令缓存刷新均留在原 AMD64 处理体。HOST 公开访问使用已有低地址 HOST 栈，失效与 sync 的固定普通 ABI 边界立即调用原 PE32 缓存消费，不推迟每段完成点，也不在原生端重编 PE32 Uc 函数指针。GUEST64 NT handler 的元数据发布仍调用共源 native cache 发布者，高地址 GUEST 栈不进入上述 HOST 固定调用。异常沿实际 SEH 帧返回既定 UC 结果，不用 void 复制入口替代。

PE32 HOST 在仿真 AMD64 的 TEB64 改道页时，隔离字段仍定位同一低地址线程环境；其余真实字节（包括 PEB64 指针、系统 TLS 根等）使用已有固定 `wow64_memory_read/write` 执行实际 AMD64 memcpy，不在 PE32 将线性地址缩为普通指针。字段归属及异常传播保持原契约，不扩大隔离范围。

字段改道 `redirect_field/runtime_redirect_read/write` 由 HOST 内 Unicorn 的 cputlb 调用，只按 HOST 构建编译。WoW64 的 AMD64 公开访问处理体继续共源使用 `memory_view/redirect_segment` 分段及真实 memcpy、局部 SEH，不调用字段改道；因此不为该处理体另编时间共享页改道或 CPUID 观察链。
