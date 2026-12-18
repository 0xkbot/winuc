/* One topology generator, compiled against the actual output ABI. */
#include "hardware.h"
#include "hardware_int.h"
#include "backend/common/common_abi_int.h"
#define CACHE_COUNT (sizeof(g_hardware_profile.caches) / sizeof(g_hardware_profile.caches[0]))
KAFFINITY hardware_processor_mask(void) { return ((KAFFINITY)1 << hardware_logical_processors()) - 1; }
/* Shared algorithm compiled against the actual Windows output ABI. */
/* 某归属的 L2（模块划分依据）。 */
const hardware_cache_profile_t *hardware_scope_l2(hardware_cache_scope_t scope)
{
    const hardware_cache_profile_t *found = NULL;
    for (size_t i = 0; i < CACHE_COUNT; i++)
        if (g_hardware_profile.caches[i].scope == scope && g_hardware_profile.caches[i].level == 2)
            found = &g_hardware_profile.caches[i];
    return found;
}

/* ---------------------------------------------------------------- 拓扑记录（docs/handlers/hardware/hardware.md#拓扑记录） */

typedef struct topo_record {
    LOGICAL_PROCESSOR_RELATIONSHIP kind;   /* Core / Module / Cache / Package / Die / NumaNode / Group */
    KAFFINITY mask;                        /* 覆盖的逻辑处理器 */
    BYTE flags, efficiency;                /* Core：LTP_PC_SMT 与效率类；其余为 0 */
    const hardware_cache_profile_t *cache; /* Cache 记录的规格 */
} topo_record_t;

/* Ex：Package、Die、16×(Core 与首次覆盖的 Module、缓存)、NumaNode、Group；非 Ex 更少。 */
#define TOPO_MAX 96

/* 核心 c（P 核在前）的归属、组内序号与线程掩码。 */
static hardware_cache_scope_t core_scope(unsigned c, unsigned *local)
{
    bool performance = c < g_hardware_profile.performance_cores;
    *local = performance ? c : c - g_hardware_profile.performance_cores;
    return performance ? HW_CACHE_PERFORMANCE : HW_CACHE_EFFICIENCY;
}

/* 生成一个画像物理核心所含逻辑线程的掩码。 */
static KAFFINITY core_mask(unsigned c)
{
    unsigned local = 0;
    unsigned p = g_hardware_profile.performance_cores, pt = g_hardware_profile.performance_threads;
    unsigned et = g_hardware_profile.efficiency_threads;
    unsigned first = core_scope(c, &local) == HW_CACHE_PERFORMANCE ? local * pt : p * pt + local * et;
    unsigned threads = c < p ? pt : et;
    return (((KAFFINITY)1 << threads) - 1) << first;
}

/* 核心 c 开始、count 个同归属核心的线程掩码。 */
static KAFFINITY cores_mask(unsigned c, unsigned count)
{
    KAFFINITY mask = 0;
    for (unsigned i = 0; i < count; i++)
        mask |= core_mask(c + i);
    return mask;
}

/* 按 docs/handlers/hardware/hardware.md#拓扑记录 的顺序生成全部记录；ex 为 Ex 序列（含 Die，RelationAll 时滤除）。 */
static size_t topo_build(bool ex, topo_record_t *out)
{
    size_t n = 0;
    unsigned cores = g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores;
    if (ex) {
        out[n++] = (topo_record_t){RelationProcessorPackage, hardware_processor_mask(), 0, 0, NULL};
        out[n++] = (topo_record_t){RelationProcessorDie, hardware_processor_mask(), 0, 0, NULL};
    }
    for (unsigned c = 0; c < cores; c++) {
        unsigned local = 0;
        hardware_cache_scope_t scope = core_scope(c, &local);
        bool performance = scope == HW_CACHE_PERFORMANCE;
        unsigned threads = performance ? g_hardware_profile.performance_threads : g_hardware_profile.efficiency_threads;
        out[n++] = (topo_record_t){RelationProcessorCore, core_mask(c), threads > 1 ? LTP_PC_SMT : 0,
                                   performance ? 1 : 0, NULL};
        unsigned module = hardware_scope_l2(scope)->sharing_cores;
        if (ex && local % module == 0)
            out[n++] = (topo_record_t){RelationProcessorModule, cores_mask(c, module), 0, 0, NULL};
        for (size_t i = 0; i < CACHE_COUNT; i++) {
            const hardware_cache_profile_t *cache = &g_hardware_profile.caches[i];
            if (cache->scope == HW_CACHE_PACKAGE && c == 0)
                out[n++] = (topo_record_t){RelationCache, hardware_processor_mask(), 0, 0, cache};
            else if (cache->scope == scope && local % cache->sharing_cores == 0)
                out[n++] = (topo_record_t){RelationCache, cores_mask(c, cache->sharing_cores), 0, 0, cache};
        }
    }
    if (!ex)
        out[n++] = (topo_record_t){RelationProcessorPackage, hardware_processor_mask(), 0, 0, NULL};
    out[n++] = (topo_record_t){RelationNumaNode, hardware_processor_mask(), 0, 0, NULL};
    if (ex)
        out[n++] = (topo_record_t){RelationGroup, hardware_processor_mask(), 0, 0, NULL};
    return n;
}

/* Relationship 是否为画像处理的值；其余（含将来的新值）保留 Windows 结果。 */
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation)
{
    switch (relation) {
    case RelationProcessorCore:
    case RelationNumaNode:
    case RelationCache:
    case RelationProcessorPackage:
    case RelationGroup:
    case RelationProcessorDie:
    case RelationNumaNodeEx:
    case RelationProcessorModule:
    case RelationAll:
        return true;
    }
    return false;
}

/* 判断当前查询关系是否包含一条画像拓扑记录。 */
static bool relation_selects(LOGICAL_PROCESSOR_RELATIONSHIP relation, LOGICAL_PROCESSOR_RELATIONSHIP kind)
{
    if (relation == RelationAll)
        return kind != RelationProcessorDie;
    if (relation == RelationNumaNodeEx)
        return kind == RelationNumaNode;
    return kind == relation;
}

/* 返回一条拓扑记录在扩展 Windows 布局中的字节数。 */
static DWORD ex_size(LOGICAL_PROCESSOR_RELATIONSHIP kind)
{
    if (kind == RelationCache)
        return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Cache.GroupMask) + sizeof(GROUP_AFFINITY));
    if (kind == RelationGroup)
        return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Group.GroupInfo) +
                       sizeof(PROCESSOR_GROUP_INFO));
    if (kind == RelationNumaNode)
        return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, NumaNode.GroupMask) + sizeof(GROUP_AFFINITY));
    return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor.GroupMask) + sizeof(GROUP_AFFINITY));
}

/* 将内部画像拓扑记录写成扩展处理器关系结构。 */
static void ex_record(const topo_record_t *r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e)
{
    GROUP_AFFINITY group = {.Mask = r->mask, .Group = 0};
    e->Relationship = r->kind;
    e->Size = ex_size(r->kind);
    if (r->kind == RelationCache) {
        e->Cache.Level = (BYTE)r->cache->level;
        e->Cache.Associativity = (BYTE)r->cache->ways;
        e->Cache.LineSize = (WORD)g_hardware_profile.cache_line_bytes;
        e->Cache.CacheSize = r->cache->bytes;
        e->Cache.Type = r->cache->type;
        e->Cache.GroupCount = 1;
        e->Cache.GroupMask = group;
    } else if (r->kind == RelationGroup) {
        e->Group.MaximumGroupCount = 1;
        e->Group.ActiveGroupCount = 1;
        e->Group.GroupInfo[0].MaximumProcessorCount = (BYTE)hardware_logical_processors();
        e->Group.GroupInfo[0].ActiveProcessorCount = (BYTE)hardware_logical_processors();
        e->Group.GroupInfo[0].ActiveProcessorMask = r->mask;
    } else if (r->kind == RelationNumaNode) {
        e->NumaNode.NodeNumber = 0;
        e->NumaNode.GroupCount = 1;
        e->NumaNode.GroupMask = group;
    } else {
        e->Processor.Flags = r->flags;
        e->Processor.EfficiencyClass = r->efficiency;
        e->Processor.GroupCount = 1;
        e->Processor.GroupMask[0] = group;
    }
}

/* 将内部画像拓扑记录写成旧版处理器关系结构。 */
static void legacy_record(const topo_record_t *r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION *e)
{
    e->ProcessorMask = r->mask;
    e->Relationship = r->kind;
    if (r->kind == RelationProcessorCore) {
        e->ProcessorCore.Flags = r->flags;
    } else if (r->kind == RelationCache) {
        e->Cache.Level = (BYTE)r->cache->level;
        e->Cache.Associativity = (BYTE)r->cache->ways;
        e->Cache.LineSize = (WORD)g_hardware_profile.cache_line_bytes;
        e->Cache.Size = r->cache->bytes;
        e->Cache.Type = r->cache->type;
    }
}

/* 按画像生成拓扑结果：返回所需长度；out 非 NULL 时写入全部记录（调用方保证长度足够）。
 * ex 为 false 时 relation 不使用。 */
size_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out)
{
    topo_record_t records[TOPO_MAX];
    size_t count = topo_build(ex, records);
    size_t offset = 0;
    for (size_t i = 0; i < count; i++) {
        if (!ex) {
            if (out != NULL) {
                SYSTEM_LOGICAL_PROCESSOR_INFORMATION e;
                memset(&e, 0, sizeof(e));
                legacy_record(&records[i], &e);
                memcpy(out + offset, &e, sizeof(e));
            }
            offset += sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
            continue;
        }
        if (!relation_selects(relation, records[i].kind))
            continue;
        DWORD size = ex_size(records[i].kind);
        if (out != NULL) {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX e;
            memset(&e, 0, sizeof(e));
            ex_record(&records[i], &e);
            memcpy(out + offset, &e, size);
        }
        offset += size;
    }
    return offset;
}
