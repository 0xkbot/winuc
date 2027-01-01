# hardware_topology：处理器拓扑编码

本页是[硬件画像](hardware.md)中 `hardware_topology.c` 的完整契约。

## 处理器计算与拓扑接口

### 处理器接口

`hardware_cpuid`、`hardware_query_cpuid` 和 `hardware_processor_feature` 的完整原型与处理器能力契约归 [处理器能力与 CPUID](hardware.md#处理器能力与-cpuid)。API、WMI 以及共享页消费者在当前所属端普通读取同一 Uc 的型号数据和同一画像；访问遵守实际寻址模式及统一布局，不执行用户 hook，也不因画像的初始化归属恢复另一端环境。

以下 Windows 拓扑输出接口仍归 hardware.h：

```c
/* ex 选择本 ABI 的 Ex/旧记录，旧记录不消费 relation。
 * 返回所需字节数并先写入可选 returned；out 非空且容量足够时写入完整记录。
 * 普通访存异常交 Windows。 */
ULONG hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    BYTE *out, ULONG capacity, PULONG returned);
/* 纯取值：判断是否覆盖 relation、从画像签名解出 family/model、生成本 ABI 亲和掩码。
 * 无锁、分配、等待或错误协议，不读取宿主硬件状态。 */
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
unsigned hardware_signature_family(void);
unsigned hardware_signature_model(void);
uint64_t hardware_processor_mask(void);
```

`hardware_topology_write` 在本次调用生成一份局部记录，计算所需字节后先发布长度，再用同一份记录编码。仅查询容量或缓冲不足时，生成器只交付所需长度。`hardware_relation_known` 判断关系是否属于本模块的生成范围，未知关系由入口转交 Windows。

handler 的 `hardware_query_cpuid` 消费 Uc 的型号原始结果并应用一次画像。 [Unicorn CPU 数据接口](../../../L0-patches/unicorn/x86.md#unicorn-cpu-数据接口)

### 拓扑记录的本次表示

```c
typedef struct topo_record {
    /* topo_build 生成，ex_record/legacy_record 编码为系统输出。 */
    LOGICAL_PROCESSOR_RELATIONSHIP kind;   /* Core / Module / Cache / Package / Die / NumaNode / Group */
    uint64_t mask;                        /* 覆盖的逻辑处理器 */
    BYTE flags, efficiency;                /* Core：LTP_PC_SMT 与效率类；其余为 0 */
    const hardware_cache_profile_t * cache; /* Cache 记录的规格 */
} topo_record_t;
```

### 拓扑生成的私有声明

```c
/* runtime/handler/hardware/hardware_topology.c 的文件私有声明。 */
/* core_scope 写核心在其归属内的 local 编号；mask 函数按画像逻辑线程编号生成掩码。
 * topo_build 写调用方记录并返回条数，后续选择/编码函数把记录写成本 ABI 系统布局。
 * 所有输入输出仅本次借用，无锁、分配或系统等待；记录不拥有 cache 引用。 */
static hardware_cache_scope_t core_scope(unsigned c, unsigned * local);
static uint64_t core_mask(unsigned c);
static uint64_t cores_mask(unsigned c, unsigned count);
static uint64_t topo_build(bool ex, topo_record_t * out);
static bool relation_selects(LOGICAL_PROCESSOR_RELATIONSHIP relation, LOGICAL_PROCESSOR_RELATIONSHIP kind);
static DWORD ex_size(LOGICAL_PROCESSOR_RELATIONSHIP kind);
/* 依真实输出ABI编码Windows拓扑记录：
 * Core：P核Flags=LTP_PC_SMT、EfficiencyClass=1；E核两者为0。
 * Module/Package/Die：Flags、EfficiencyClass均0。
 * Cache：Level/Associativity/LineSize/Size/Type取cache规格，掩码覆盖共享线程。
 * NumaNode：NodeNumber=0、mask=0xFFFFFF。
 * Group：MaximumGroupCount=ActiveGroupCount=1；GroupInfo[0]的最大/活动处理器数均24、mask=0xFFFFFF。
 * Ex 处理器、Cache 和 NUMA 记录各交付一个 GroupMask，Group=0。
 * SDK 将该位置声明为 GroupCount 时填 1，其余保留字节为 0。 */
static DWORD ex_record(const topo_record_t * r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX * e);
static void legacy_record(const topo_record_t * r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION * e);
```

Cache 和 NUMA 的当前 SDK 结构在 18 字节保留区后放置 `WORD GroupCount`。旧 SDK 的 20 字节保留区继续保持为零，组掩码按本 ABI 的 SDK 布局输出。 [Cache 布局](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-cache_relationship) · [NUMA 布局](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-numa_node_relationship)

## 拓扑记录

处理器核心记录和 CPU Set 共享每个核心的逻辑处理器起始编号及线程数。CPU Set 由该编号生成逻辑处理器索引、核心索引和效率类别，再写入本次 SDK 输出结构；记录属于本次调用。

`hardware_cpu_set_write(SYSTEM_CPU_SET_INFORMATION *information)` 写出按逻辑处理器编号排列的 `hardware_logical_processors()` 项。系统查询入口完成本次长度协商后传入调用方输出，生成器仅在此调用中借用该数组。

缓存归属的 L2 定位由 handler 的 hardware_scope_l2 唯一实现，CPUID 与本节拓扑输出共用该只读结果；完整声明见 [画像类型与处理器接口](hardware.md#画像类型与处理器接口声明)。

拓扑入口共用一套由画像生成的记录。逻辑处理器按以下规则编号：P 核 i（0–7）的两个线程为 2i、2i+1，E 核 j（0–7）为 16+j。所有逻辑处理器均位于处理器组 0，活动掩码为 0xFFFFFF。共享关系由 `caches` 的归属与 `sharing_cores` 决定：P 核缓存各核独占，E 核 L2 每 4 个 E 核共享一份，L3 由全部 16 核共享。模块（`RelationProcessorModule`）按共享 L2 的核心划分：每个 P 核一个模块，每 4 个 E 核一个模块。

Ex 的全量关系包含 Die，与 [GetLogicalProcessorInformationEx](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getlogicalprocessorinformationex) 的 RelationAll 定义一致。下表列出两种记录序列。遍历顺序为核心 0–15，P 核在前；共享记录只在其覆盖的第一个核心处输出，表中称为“首次覆盖”：

| 入口 | 记录顺序 |
|---|---|
| Ex（GetLogicalProcessorInformationEx、NtQuerySystemInformationEx 0x6B），`RelationAll` | Package、Die；每个核心依次 Core、该核心首次覆盖的 Module、L1D、L1I、该核心首次覆盖的 L2、该核心首次覆盖的 L3；最后 NumaNode、Group |
| Ex，单一 Relationship | 上一行序列中该类记录；`RelationProcessorDie` 输出一条覆盖全部处理器的 Die 记录，并包含在 `RelationAll` 中；`RelationNumaNodeEx` 输出与 NumaNode 相同的记录，Relationship 字段为 `RelationNumaNode` |
| 非 Ex（GetLogicalProcessorInformation、NtQuerySystemInformation 0x49） | 每个核心依次 Core、L1D、L1I、首次覆盖的 L2、首次覆盖的 L3；最后 Package、NumaNode |

字段编码见 ex_record / legacy_record 的声明注释，效率类含义依据 [PROCESSOR_RELATIONSHIP](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-processor_relationship)。实际ABI记录大小（字节）：

| 记录 | x64 | x86 |
|---|---|---|
| 非 Ex 每项 | 32 | 24 |
| Ex Core / Module / Package / Die / NumaNode | 48 | 44 |
| Ex Cache | 56 | 52 |
| Ex Group | 80 | 76 |

Win32 与 NT 入口的长度协商和长度不足结果见[失败边界](hardware.md#失败边界)；长度足够时按本次 ABI 写入完整记录。这些入口不先调用真实拓扑查询，两种位数都直接生成结果。

## 两种 ABI 的输出布局

拓扑生成算法分别用于 PE32 x86 与原生 x64 后端，读取各自进程的固定宽度只读画像；Windows 结构体和亲和掩码按实际输出架构的 ABI 定义，不在两种位数间直接拷贝拓扑字节。拓扑继续使用既有同源算法并按本次 Windows ABI 生成结构。
