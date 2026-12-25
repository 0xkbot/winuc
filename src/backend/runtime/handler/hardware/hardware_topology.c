#include "hardware.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
#include "backend/runtime/wow64/handler/policy.h"
#define hardware_scope_l2 native_scope_l2
#define hardware_processor_mask wow64_native_processor_mask
#define hardware_relation_known wow64_native_relation_known
#define hardware_topology_write wow64_native_topology_write
#define HARDWARE_SCOPE_LINKAGE static
#else
#define HARDWARE_SCOPE_LINKAGE
#endif

HARDWARE_SCOPE_LINKAGE const hardware_cache_profile_t *hardware_scope_l2(hardware_cache_scope_t scope)
{
    for (unsigned i = 0; i < 7; ++i)
        if (g_hardware_profile.caches[i].scope == scope && g_hardware_profile.caches[i].level == 2)
            return &g_hardware_profile.caches[i];
    __builtin_unreachable();
}
/* One call owns the records; cache references borrow the immutable profile. */
typedef struct topo_record {
    LOGICAL_PROCESSOR_RELATIONSHIP kind;
    uint64_t mask;
    BYTE flags, efficiency;
    const hardware_cache_profile_t *cache;
} topo_record_t;
static hardware_cache_scope_t core_scope(unsigned c, unsigned *local)
{
    *local = c < g_hardware_profile.performance_cores ? c : c - g_hardware_profile.performance_cores;
    return c < g_hardware_profile.performance_cores ? HW_CACHE_PERFORMANCE : HW_CACHE_EFFICIENCY;
}
static unsigned core_threads(unsigned c, unsigned *first)
{
    unsigned local = 0; hardware_cache_scope_t scope = core_scope(c, &local);
    unsigned threads = scope == HW_CACHE_PERFORMANCE ? g_hardware_profile.performance_threads : g_hardware_profile.efficiency_threads;
    *first = scope == HW_CACHE_PERFORMANCE ? local * threads :
        g_hardware_profile.performance_cores * g_hardware_profile.performance_threads + local * threads;
    return threads;
}
static uint64_t core_mask(unsigned c)
{
    unsigned first = 0;
    unsigned threads = core_threads(c, &first);
    return ((1ULL << threads) - 1) << first;
}
static uint64_t cores_mask(unsigned c, unsigned count)
{
    uint64_t mask = 0;
    for (unsigned i = 0; i < count; ++i) mask |= core_mask(c + i);
    return mask;
}
uint64_t hardware_processor_mask(void) { return (1ULL << hardware_logical_processors()) - 1; }
#if !defined(WINUC_WOW64_NATIVE)
void hardware_cpu_set_write(SYSTEM_CPU_SET_INFORMATION *information)
{
    unsigned cores = g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores;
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
            entry.CpuSet.EfficiencyClass = core < g_hardware_profile.performance_cores ? 1 : 0;
            information[index] = entry;
        }
    }
}

unsigned hardware_signature_family(void)
{
    unsigned base = (g_hardware_profile.cpu_signature >> 8) & 15;
    return base == 15 ? base + ((g_hardware_profile.cpu_signature >> 20) & 255) : base;
}
unsigned hardware_signature_model(void)
{
    unsigned family = (g_hardware_profile.cpu_signature >> 8) & 15;
    return ((g_hardware_profile.cpu_signature >> 4) & 15) |
        ((family == 6 || family == 15) ? (g_hardware_profile.cpu_signature >> 12) & 0xf0 : 0);
}
#endif
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation)
{
    return relation == RelationProcessorCore || relation == RelationNumaNode || relation == RelationCache
        || relation == RelationProcessorPackage || relation == RelationGroup || relation == RelationAll
        || relation == RelationProcessorDie || relation == RelationNumaNodeEx || relation == RelationProcessorModule;
}
static uint64_t topo_build(bool ex, topo_record_t *out)
{
    unsigned cores = g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores;
    uint64_t n = 0, all = hardware_processor_mask();
    if (ex) {
        out[n++] = (topo_record_t){RelationProcessorPackage, all, 0, 0, NULL};
        out[n++] = (topo_record_t){RelationProcessorDie, all, 0, 0, NULL};
    }
    for (unsigned c = 0; c < cores; ++c) {
        unsigned local = 0; hardware_cache_scope_t scope = core_scope(c, &local);
        bool performance = scope == HW_CACHE_PERFORMANCE;
        out[n++] = (topo_record_t){RelationProcessorCore, core_mask(c), performance ? LTP_PC_SMT : 0,
            performance ? 1 : 0, NULL};
        const hardware_cache_profile_t *l2 = hardware_scope_l2(scope);
        if (ex && local % l2->sharing_cores == 0)
            out[n++] = (topo_record_t){RelationProcessorModule, cores_mask(c, l2->sharing_cores), 0, 0, NULL};
        for (unsigned i = 0; i < 7; ++i) {
            const hardware_cache_profile_t *cache = &g_hardware_profile.caches[i];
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
static bool relation_selects(LOGICAL_PROCESSOR_RELATIONSHIP relation, LOGICAL_PROCESSOR_RELATIONSHIP kind)
{
    return relation == RelationAll || relation == kind || (relation == RelationNumaNodeEx && kind == RelationNumaNode);
}
static DWORD ex_size(LOGICAL_PROCESSOR_RELATIONSHIP kind)
{
    if (kind == RelationCache) return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Cache)
        + offsetof(CACHE_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY));
    if (kind == RelationGroup) return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Group)
        + offsetof(GROUP_RELATIONSHIP, GroupInfo) + sizeof(PROCESSOR_GROUP_INFO));
    return (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor)
        + offsetof(PROCESSOR_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY));
}
static void ex_record(const topo_record_t *r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e)
{
    DWORD size = ex_size(r->kind); memset(e, 0, size); e->Relationship = r->kind; e->Size = size;
    const WORD group_count = 1;
    if (r->kind == RelationCache) {
        e->Cache.Level = (BYTE)r->cache->level; e->Cache.Associativity = (BYTE)r->cache->ways;
        e->Cache.LineSize = (WORD)g_hardware_profile.cache_line_bytes; e->Cache.CacheSize = r->cache->bytes;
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
}
static void legacy_record(const topo_record_t *r, SYSTEM_LOGICAL_PROCESSOR_INFORMATION *e)
{
    memset(e, 0, sizeof(*e)); e->Relationship = r->kind; e->ProcessorMask = (ULONG_PTR)r->mask;
    if (r->kind == RelationProcessorCore) e->ProcessorCore.Flags = r->flags;
    else if (r->kind == RelationCache) {
        e->Cache.Level = (BYTE)r->cache->level; e->Cache.Associativity = (BYTE)r->cache->ways;
        e->Cache.LineSize = (WORD)g_hardware_profile.cache_line_bytes; e->Cache.Size = r->cache->bytes;
        e->Cache.Type = r->cache->type;
    } else if (r->kind == RelationNumaNode) e->NumaNode.NodeNumber = 0;
}
uint64_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out)
{
    /* Six records per core plus package/node/group cover the fixed 16-core profile. */
    topo_record_t records[104] = {0}; uint64_t count = topo_build(ex, records), offset = 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (ex && !relation_selects(relation, records[i].kind)) continue;
        if (out) {
            if (ex) ex_record(&records[i], (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(out + offset));
            else legacy_record(&records[i], (SYSTEM_LOGICAL_PROCESSOR_INFORMATION *)(out + offset));
        }
        offset += ex ? ex_size(records[i].kind) : sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
    }
    return offset;
}
