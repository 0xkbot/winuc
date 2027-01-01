#include "hardware.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define HARDWARE_SCOPE_L2 native_scope_l2
#define HARDWARE_TOPOLOGY_FN(name) wow64_amd64_hardware_##name
#define HARDWARE_SCOPE_LINKAGE static
#else
#define HARDWARE_SCOPE_L2 hardware_scope_l2
#define HARDWARE_TOPOLOGY_FN(name) hardware_##name
#define HARDWARE_SCOPE_LINKAGE
#endif

/**
 * @brief 在静态缓存表中按核心类型选择 L2 缓存规格。
 * @param scope P 核或 E 核的缓存归属。
 * @return 对应缓存规格的进程期借用指针。
 */
HARDWARE_SCOPE_LINKAGE const hardware_cache_profile_t *HARDWARE_SCOPE_L2(hardware_cache_scope_t scope)
{
    for (unsigned i = 0; i < 7; ++i)
        if (hardware_profile.caches[i].scope == scope && hardware_profile.caches[i].level == 2)
            return &hardware_profile.caches[i];
    __builtin_unreachable();
}
/* One call owns the records; cache references borrow the immutable profile. */
typedef struct topo_record {
    LOGICAL_PROCESSOR_RELATIONSHIP kind;
    uint64_t mask;
    BYTE flags, efficiency;
    const hardware_cache_profile_t *cache;
} topo_record_t;
/**
 * @brief 将全局核心编号转换成 P 核或 E 核范围内的编号。
 * @param c 待解析的物理核心编号。
 * @param local 接收该归属范围内从零开始的编号。
 * @return 核心所属的画像缓存范围。
 */
static hardware_cache_scope_t core_scope(unsigned c, unsigned *local)
{
    *local = c < hardware_profile.performance_cores ? c : c - hardware_profile.performance_cores;
    return c < hardware_profile.performance_cores ? HW_CACHE_PERFORMANCE : HW_CACHE_EFFICIENCY;
}
/**
 * @brief 取得物理核心的逻辑处理器范围。
 * @param c 待查询的物理核心编号。
 * @param first 接收所属首个逻辑处理器编号。
 * @return 该物理核心的逻辑处理器数。
 */
static unsigned core_threads(unsigned c, unsigned *first)
{
    unsigned local = 0; hardware_cache_scope_t scope = core_scope(c, &local);
    unsigned threads = scope == HW_CACHE_PERFORMANCE ? hardware_profile.performance_threads : hardware_profile.efficiency_threads;
    *first = scope == HW_CACHE_PERFORMANCE ? local * threads :
        hardware_profile.performance_cores * hardware_profile.performance_threads + local * threads;
    return threads;
}
/**
 * @brief 生成指定核心所有逻辑处理器的亲和掩码。
 * @param c 物理核心编号。
 * @return 该核心各逻辑处理器位的并集。
 */
static uint64_t core_mask(unsigned c)
{
    unsigned first = 0;
    unsigned threads = core_threads(c, &first);
    return ((1ULL << threads) - 1) << first;
}
/**
 * @brief 生成一段连续物理核心覆盖的逻辑处理器掩码。
 * @param c 首个物理核心编号。
 * @param count 连续物理核心数量。
 * @return 各核心逻辑处理器掩码的并集。
 */
static uint64_t cores_mask(unsigned c, unsigned count)
{
    uint64_t mask = 0;
    for (unsigned i = 0; i < count; ++i) mask |= core_mask(c + i);
    return mask;
}
/** @brief 生成画像中覆盖所有逻辑处理器的单组亲和掩码。 */
uint64_t HARDWARE_TOPOLOGY_FN(processor_mask)(void) { return (1ULL << hardware_logical_processors()) - 1; }
#if !defined(WINUC_WOW64_NATIVE)
/**
 * @brief 按每核的起始逻辑处理器编号、线程数和效率类写出 CPU Set 条目。
 * @param information 容量足以容纳全部画像逻辑处理器记录的输出数组。
 */
void hardware_cpu_set_write(SYSTEM_CPU_SET_INFORMATION *information)
{
    unsigned cores = hardware_profile.performance_cores + hardware_profile.efficiency_cores;
    for (unsigned core = 0; core < cores; ++core) {
        unsigned first = 0;
        unsigned threads = core_threads(core, &first);
        for (unsigned index = first; index < first + threads; ++index) {
            SYSTEM_CPU_SET_INFORMATION entry = {0};
            entry.Size = sizeof(entry);
            entry.Type = CpuSetInformation;
            entry.CpuSet.Id = 0x100 + index;
            entry.CpuSet.LogicalProcessorIndex = (BYTE)index;
            entry.CpuSet.CoreIndex = (BYTE)core;
            entry.CpuSet.EfficiencyClass = core < hardware_profile.performance_cores ? 1 : 0;
            information[index] = entry;
        }
    }
}

/** @brief 解析 CPUID 签名中的基本系列，并按编码规则合并扩展系列。 */
unsigned hardware_signature_family(void)
{
    unsigned base = (hardware_profile.cpu_signature >> 8) & 15;
    return base == 15 ? base + ((hardware_profile.cpu_signature >> 20) & 255) : base;
}
/** @brief 从 CPUID 签名提取基本型号，并在相应系列下合并扩展型号位。 */
unsigned hardware_signature_model(void)
{
    unsigned family = (hardware_profile.cpu_signature >> 8) & 15;
    return ((hardware_profile.cpu_signature >> 4) & 15) |
        ((family == 6 || family == 15) ? (hardware_profile.cpu_signature >> 12) & 0xf0 : 0);
}
#endif
/**
 * @brief 判断请求的 Win32 拓扑关系是否由当前画像生成。
 * @param relation 调用者请求的逻辑处理器关系。
 * @return 属于固定拓扑关系集合时返回 true。
 */
bool HARDWARE_TOPOLOGY_FN(relation_known)(LOGICAL_PROCESSOR_RELATIONSHIP relation)
{
    return relation == RelationProcessorCore || relation == RelationNumaNode || relation == RelationCache
        || relation == RelationProcessorPackage || relation == RelationGroup || relation == RelationAll
        || relation == RelationProcessorDie || relation == RelationNumaNodeEx || relation == RelationProcessorModule;
}
/**
 * @brief 生成可供本次查询选择和编码的处理器拓扑记录。
 * @param ex 选择扩展拓扑的记录集合。
 * @param out 接收中间记录，记录借用只读缓存规格。
 * @return 实际生成的记录数。
 */
static uint64_t topo_build(bool ex, topo_record_t *out)
{
    unsigned cores = hardware_profile.performance_cores + hardware_profile.efficiency_cores;
    uint64_t n = 0, all = HARDWARE_TOPOLOGY_FN(processor_mask)();
    if (ex) {
        out[n++] = (topo_record_t){RelationProcessorPackage, all, 0, 0, NULL};
        out[n++] = (topo_record_t){RelationProcessorDie, all, 0, 0, NULL};
    }
    for (unsigned c = 0; c < cores; ++c) {
        unsigned local = 0; hardware_cache_scope_t scope = core_scope(c, &local);
        bool performance = scope == HW_CACHE_PERFORMANCE;
        out[n++] = (topo_record_t){RelationProcessorCore, core_mask(c), performance ? LTP_PC_SMT : 0,
            performance ? 1 : 0, NULL};
        const hardware_cache_profile_t *l2 = HARDWARE_SCOPE_L2(scope);
        if (ex && local % l2->sharing_cores == 0)
            out[n++] = (topo_record_t){RelationProcessorModule, cores_mask(c, l2->sharing_cores), 0, 0, NULL};
        for (unsigned i = 0; i < 7; ++i) {
            const hardware_cache_profile_t *cache = &hardware_profile.caches[i];
            if (cache->scope == HW_CACHE_PACKAGE) {
                if (c != 0) continue;
            } else if (cache->scope != scope || local % cache->sharing_cores != 0) continue;
            out[n++] = (topo_record_t){RelationCache,
                cache->scope == HW_CACHE_PACKAGE ? all : cores_mask(c, cache->sharing_cores), 0, 0, cache};
        }
    }
    if (!ex) out[n++] = (topo_record_t){RelationProcessorPackage, all, 0, 0, NULL};
    out[n++] = (topo_record_t){RelationNumaNode, all, 0, 0, NULL};
    if (ex) out[n++] = (topo_record_t){RelationGroup, all, 0, 0, NULL};
    return n;
}
/**
 * @brief 判断一条记录是否符合扩展拓扑查询的过滤关系。
 * @param relation 查询要求的关系。
 * @param kind 记录的关系类别。
 * @return 关系匹配时返回 true。
 */
static bool relation_selects(LOGICAL_PROCESSOR_RELATIONSHIP relation, LOGICAL_PROCESSOR_RELATIONSHIP kind)
{
    return relation == RelationAll || relation == kind || (relation == RelationNumaNodeEx && kind == RelationNumaNode);
}
/**
 * @brief 计算本 ABI 中一条扩展拓扑记录的大小。
 * @param kind 决定输出布局的记录关系。
 * @return 当前单处理器组布局的字节数。
 */
static DWORD ex_size(LOGICAL_PROCESSOR_RELATIONSHIP kind)
{
    if (kind == RelationCache) return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Cache)
        + offsetof(CACHE_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY));
    if (kind == RelationGroup) return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Group)
        + offsetof(GROUP_RELATIONSHIP, GroupInfo) + sizeof(PROCESSOR_GROUP_INFO));
    return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor)
        + offsetof(PROCESSOR_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY));
}
/**
 * @brief 以本 ABI 的 Windows 扩展拓扑布局编码一条记录。
 * @param r 待编码记录，缓存规格由画像持有。
 * @param e 输出位置，至少有 ex_size(r->kind) 字节。
 * @return 当前记录的实际字节数。
 */
static DWORD ex_record(const topo_record_t *r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e)
{
    DWORD size = ex_size(r->kind); memset(e, 0, size); e->Relationship = r->kind; e->Size = size;
    const WORD group_count = 1;
    if (r->kind == RelationCache) {
        e->Cache.Level = (BYTE)r->cache->level; e->Cache.Associativity = (BYTE)r->cache->ways;
        e->Cache.LineSize = (WORD)hardware_profile.cache_line_bytes; e->Cache.CacheSize = r->cache->bytes;
        e->Cache.Type = r->cache->type; e->Cache.GroupMask.Mask = (KAFFINITY)r->mask;
        /* SDK layouts with GroupCount use the final WORD of the old reserved area. */
        if (sizeof(e->Cache.Reserved) == 18)
            memcpy((BYTE *)&e->Cache + offsetof(CACHE_RELATIONSHIP, Reserved) + sizeof(e->Cache.Reserved),
                &group_count, sizeof(group_count));
    } else if (r->kind == RelationNumaNode) {
        e->NumaNode.NodeNumber = 0; e->NumaNode.GroupMask.Mask = (KAFFINITY)r->mask;
        if (sizeof(e->NumaNode.Reserved) == 18)
            memcpy((BYTE *)&e->NumaNode + offsetof(NUMA_NODE_RELATIONSHIP, Reserved) + sizeof(e->NumaNode.Reserved),
                &group_count, sizeof(group_count));
    } else if (r->kind == RelationGroup) {
        e->Group.MaximumGroupCount = 1; e->Group.ActiveGroupCount = 1;
        e->Group.GroupInfo[0].MaximumProcessorCount = (BYTE)hardware_logical_processors();
        e->Group.GroupInfo[0].ActiveProcessorCount = (BYTE)hardware_logical_processors();
        e->Group.GroupInfo[0].ActiveProcessorMask = (KAFFINITY)r->mask;
    } else {
        e->Processor.Flags = r->flags;
        /* EfficiencyClass follows Flags in the actual Windows output layout. */
        ((BYTE *)&e->Processor)[1] = r->efficiency;
        e->Processor.GroupCount = group_count; e->Processor.GroupMask[0].Mask = (KAFFINITY)r->mask;
    }
    return size;
}
/**
 * @brief 以本 ABI 的 Windows 旧式拓扑布局编码一条记录。
 * @param r 待编码记录，缓存规格由画像持有。
 * @param e 接收一个旧式拓扑记录。
 */
static void legacy_record(const topo_record_t *r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION *e)
{
    memset(e, 0, sizeof(*e)); e->Relationship = r->kind; e->ProcessorMask = (ULONG_PTR)r->mask;
    if (r->kind == RelationProcessorCore) e->ProcessorCore.Flags = r->flags;
    else if (r->kind == RelationCache) {
        e->Cache.Level = (BYTE)r->cache->level; e->Cache.Associativity = (BYTE)r->cache->ways;
        e->Cache.LineSize = (WORD)hardware_profile.cache_line_bytes; e->Cache.Size = r->cache->bytes;
        e->Cache.Type = r->cache->type;
    } else if (r->kind == RelationNumaNode) e->NumaNode.NodeNumber = 0;
}
/**
 * @brief 生成本次拓扑记录，交付所需长度及容量允许的完整输出。
 * @param ex 选择扩展记录，否则生成旧式记录。
 * @param relation 扩展记录的筛选条件。
 * @param out 接收完整记录的输出缓冲区，可为 NULL。
 * @param capacity 输出缓冲区容量，单位为字节。
 * @param returned 可选，在写记录前接收所需字节数。
 * @return 所需字节数。
 */
ULONG HARDWARE_TOPOLOGY_FN(topology_write)(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    BYTE *out, ULONG capacity, PULONG returned)
{
    /* Six records per core plus package/node/group cover the fixed 16-core profile. */
    topo_record_t records[104] = {0};
    uint64_t count = topo_build(ex, records);
    const ULONG legacy_size = sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
    ULONG required = 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (ex && !relation_selects(relation, records[i].kind)) continue;
        required += ex ? ex_size(records[i].kind) : legacy_size;
    }
    if (returned) *returned = required;
    if (!out || capacity < required) return required;

    ULONG offset = 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (ex) {
            if (relation_selects(relation, records[i].kind))
                offset += ex_record(&records[i], (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(out + offset));
        } else {
            legacy_record(&records[i], (SYSTEM_LOGICAL_PROCESSOR_INFORMATION *)(out + offset));
            offset += legacy_size;
        }
    }
    return required;
}
