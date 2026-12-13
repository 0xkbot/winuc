/* hardware：唯一硬件画像、专项数据生成与 CPUID 合成（docs/handlers/hardware.md）。
 * WMI / DXGI 方法与传感器在 wbem.c、dxgi.c，绑定分别在 wbem_binding.c、dxgi_binding.c。 */
#include "hardware.h"
#include "backend/trace/trace.h"
#include <intrin.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

const hardware_profile_t g_hardware_profile = {
    .memory_bytes = 32ull << 30,
    .available_memory_bytes = 24ull << 30,
    .memory_modules = 2,
    .memory_speed_mhz = 4800,
    .memory_manufacturer = L"Kingston",
    .memory_part_number = L"KF548C38BB-16",
    .disk_bytes = 2000000000000ull,
    .free_disk_bytes = 1000000000000ull,
    .disk_bytes_per_sector = 512,
    .disk_sectors_per_cluster = 8,
    .disk_tracks_per_cylinder = 255,
    .disk_sectors_per_track = 63,
    .disk_manufacturer = L"Samsung",
    .system_manufacturer = L"ASUSTeK COMPUTER INC.",
    .system_model = L"System Product Name",
    .disk_model = L"Samsung SSD 990 PRO 2TB",
    .disk_serial = L"S7DNNX0W000001",
    .disk_firmware = L"4B2QJXD7",
    .performance_cores = 8,
    .efficiency_cores = 8,
    .performance_threads = 2,
    .efficiency_threads = 1,
    .cpu_vendor = "GenuineIntel",
    .cpu_brand = "12th Gen Intel(R) Core(TM) i9-12900K",
    .cpu_signature = 0x00090672u,
    .cpu_mhz = 3000,
    .cpu_max_mhz = 5200,
    .cpu_bus_mhz = 100,
    .cpuid_max_basic = 0x1F,
    .cpuid_max_extended = 0x80000008u,
    .gpu = L"NVIDIA GeForce RTX 4090",
    .gpu_vendor_id = 0x10DE,
    .gpu_device_id = 0x2684,
    .gpu_subsystem_id = 0x16E110DE,
    .gpu_revision = 0xA1,
    .gpu_manufacturer = L"NVIDIA",
    .gpu_driver_version = L"32.0.15.6094",
    .gpu_memory_bytes = 24ull << 30,
    .temperature_tenths = 450,
    .fan_rpm = 1200,
    .cache_line_bytes = 64,
    .caches =
        {
            {HW_CACHE_PERFORMANCE, CacheData, 1, 48u << 10, 12, 1},
            {HW_CACHE_PERFORMANCE, CacheInstruction, 1, 32u << 10, 8, 1},
            {HW_CACHE_PERFORMANCE, CacheUnified, 2, 1280u << 10, 10, 1},
            {HW_CACHE_EFFICIENCY, CacheData, 1, 32u << 10, 8, 1},
            {HW_CACHE_EFFICIENCY, CacheInstruction, 1, 64u << 10, 8, 1},
            {HW_CACHE_EFFICIENCY, CacheUnified, 2, 2u << 20, 16, 4},
            {HW_CACHE_PACKAGE, CacheUnified, 3, 30u << 20, 12, 16},
        },
};

#define CACHE_COUNT (sizeof(g_hardware_profile.caches) / sizeof(g_hardware_profile.caches[0]))

/* ---------------------------------------------------------------- 画像派生值 */

/* 生成画像全部逻辑处理器对应的位掩码，供亲和性与拓扑输出共用。 */
KAFFINITY hardware_processor_mask(void) { return ((KAFFINITY)1 << hardware_logical_processors()) - 1; }

/* 签名的 family / model / stepping（Intel SDM Vol. 2A CPUID 叶 1 EAX 的显示规则）。 */
unsigned hardware_signature_family(void)
{
    unsigned family = (g_hardware_profile.cpu_signature >> 8) & 0xF;
    return family == 0xF ? family + ((g_hardware_profile.cpu_signature >> 20) & 0xFF) : family;
}

/* 从画像 CPUID 签名解出含扩展位的型号。 */
unsigned hardware_signature_model(void)
{
    unsigned family = (g_hardware_profile.cpu_signature >> 8) & 0xF;
    unsigned model = (g_hardware_profile.cpu_signature >> 4) & 0xF;
    return family == 0x6 || family == 0xF ? model | ((g_hardware_profile.cpu_signature >> 12) & 0xF0) : model;
}

/* 容纳 count 个编号所需的位数。 */
static unsigned id_bits(unsigned count)
{
    unsigned bits = 0;
    while ((1u << bits) < count)
        bits++;
    return bits;
}

/* x2APIC 编号的 SMT 位宽与 Core 层位移（docs/handlers/hardware.md#cpuid）。 */
static unsigned smt_bits(void)
{
    unsigned p = g_hardware_profile.performance_threads, e = g_hardware_profile.efficiency_threads;
    return id_bits(p > e ? p : e);
}

/* 计算画像核心 ID 的位宽。 */
static unsigned core_bits(void)
{
    return id_bits(g_hardware_profile.performance_cores + g_hardware_profile.efficiency_cores);
}

/* 某归属的 L2（模块划分依据）。 */
static const hardware_cache_profile_t *scope_l2(hardware_cache_scope_t scope)
{
    const hardware_cache_profile_t *found = NULL;
    for (size_t i = 0; i < CACHE_COUNT; i++)
        if (g_hardware_profile.caches[i].scope == scope && g_hardware_profile.caches[i].level == 2)
            found = &g_hardware_profile.caches[i];
    return found;
}

/* ---------------------------------------------------------------- 拓扑记录（docs/handlers/hardware.md#拓扑记录） */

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

/* 按 docs/handlers/hardware.md#拓扑记录 的顺序生成全部记录；ex 为 Ex 序列（含 Die，RelationAll 时滤除）。 */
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
        unsigned module = scope_l2(scope)->sharing_cores;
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

/* UTF-16 转 UTF-8（私有堆，调用方释放）；干预行用，在自身边界保留两个当前错误值。消费者：本模块、wbem、dxgi。 */
char *hardware_utf8(const wchar_t *text)
{
    common_errors_t saved = common_errors_save();
    int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    if (bytes == 0)
        common_failure_fatal(&(common_failure_t){.operation = "WideCharToMultiByte", .status = GetLastError()});
    char *out = common_alloc((size_t)bytes);
    if (WideCharToMultiByte(CP_UTF8, 0, text, -1, out, bytes, NULL, NULL) == 0)
        common_failure_fatal(&(common_failure_t){.operation = "WideCharToMultiByte", .status = GetLastError()});
    common_errors_restore(saved);
    return out;
}

/* 由画像 PCI 四元组生成显卡硬件标识，供显示、SetupAPI 与 WMI 共用。 */
void hardware_gpu_id(wchar_t id[128])
{
    common_errors_t saved = common_errors_save();
    swprintf(id, 128, L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X&REV_%02X", g_hardware_profile.gpu_vendor_id,
             g_hardware_profile.gpu_device_id, g_hardware_profile.gpu_subsystem_id, g_hardware_profile.gpu_revision);
    common_errors_restore(saved);
}

/* 由画像磁盘身份生成统一 PnP 实例标识，供 SetupAPI 与 WMI 共用。 */
void hardware_disk_instance_id(wchar_t id[128])
{
    common_errors_t saved = common_errors_save();
    swprintf(id, 128, L"SCSI\\Disk%ls\\%ls", g_hardware_profile.disk_model, g_hardware_profile.disk_serial);
    common_errors_restore(saved);
}

/* ---------------------------------------------------------------- CPUID（docs/handlers/hardware.md#cpuid） */

/* 叶 4：当前逻辑处理器（P 核 0）可见的第 sub 个缓存（P 核各级，随后封装 L3）。 */
static void cpuid_cache(unsigned sub, unsigned out[4])
{
    static const unsigned type_code[] = {[CacheUnified] = 3, [CacheInstruction] = 2, [CacheData] = 1};
    const hardware_cache_profile_t *cache = NULL;
    unsigned seen = 0;
    for (size_t i = 0; i < CACHE_COUNT && cache == NULL; i++) {
        hardware_cache_scope_t scope = g_hardware_profile.caches[i].scope;
        if ((scope == HW_CACHE_PERFORMANCE || scope == HW_CACHE_PACKAGE) && seen++ == sub)
            cache = &g_hardware_profile.caches[i];
    }
    out[0] = out[1] = out[2] = out[3] = 0;
    if (cache == NULL)
        return; /* 类型 0：没有更多缓存 */
    unsigned line = g_hardware_profile.cache_line_bytes;
    unsigned sharing = cache->scope == HW_CACHE_PACKAGE
                           ? (1u << (smt_bits() + core_bits())) - 1
                           : (1u << id_bits(cache->sharing_cores * g_hardware_profile.performance_threads)) - 1;
    out[0] = type_code[cache->type] | cache->level << 5 | 1u << 8 | sharing << 14 | ((1u << core_bits()) - 1) << 26;
    out[1] = (line - 1) | (cache->ways - 1) << 22;
    out[2] = cache->bytes / (cache->ways * line) - 1;
    out[3] = cache->scope == HW_CACHE_PACKAGE ? 0x4 : 0;
}

/* 叶 0xB / 0x1F：SMT 与 Core 两层，当前 x2APIC ID 为 0。 */
static void cpuid_topology(unsigned sub, unsigned out[4])
{
    out[0] = out[1] = out[3] = 0;
    out[2] = sub & 0xFF;
    if (sub == 0) {
        out[0] = smt_bits();
        out[1] = g_hardware_profile.performance_threads;
        out[2] = 1u << 8;
    } else if (sub == 1) {
        out[0] = smt_bits() + core_bits();
        out[1] = hardware_logical_processors();
        out[2] = 2u << 8 | 1;
    }
}

/* 指令路径和 runtime_current_cpuid 共用；regs 输入为同一实例的原始 CPU 模型。 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned regs[4])
{
    if ((leaf > g_hardware_profile.cpuid_max_basic && leaf < 0x80000000u) ||
        leaf > g_hardware_profile.cpuid_max_extended)
        leaf = g_hardware_profile.cpuid_max_basic;
    int host[4] = {0};
    __cpuidex(host, (int)leaf, (int)sub);
    unsigned out[4] = {0};
    switch (leaf) {
    case 0x0:
        out[0] = g_hardware_profile.cpuid_max_basic;
        memcpy(&out[1], g_hardware_profile.cpu_vendor, 4);
        memcpy(&out[3], g_hardware_profile.cpu_vendor + 4, 4);
        memcpy(&out[2], g_hardware_profile.cpu_vendor + 8, 4);
        break;
    case 0x1:
        out[0] = g_hardware_profile.cpu_signature;
        out[1] = hardware_logical_processors() << 16 | (g_hardware_profile.cache_line_bytes / 8) << 8;
        out[2] = (unsigned)host[2] & regs[2] & ~(1u << 31);
        out[3] = ((unsigned)host[3] & regs[3]) | 1u << 28;
        break;
    case 0x2:
        out[0] = 0x00FEFF01u;
        out[1] = 0xF0u;
        break;
    case 0x4:
        cpuid_cache(sub, out);
        break;
    case 0x7:
        if (sub == 0) {
            out[1] = (unsigned)host[1] & regs[1];
            out[2] = (unsigned)host[2] & regs[2];
            out[3] = (unsigned)host[3] & regs[3];
        }
        break;
    case 0xB:
    case 0x1F:
        cpuid_topology(sub, out);
        break;
    case 0xD:
        memcpy(out, regs, sizeof(out));
        if (sub == 0) {
            out[0] &= (unsigned)host[0];
            out[3] &= (unsigned)host[3];
        } else if (sub == 1) {
            out[0] &= (unsigned)host[0];
        }
        break;
    case 0x15:
        out[0] = 1;
        out[1] = g_hardware_profile.cpu_mhz;
        out[2] = 1000000;
        break;
    case 0x16:
        out[0] = g_hardware_profile.cpu_mhz;
        out[1] = g_hardware_profile.cpu_max_mhz;
        out[2] = g_hardware_profile.cpu_bus_mhz;
        break;
    case 0x1A:
        out[0] = 0x40000000u;
        break;
    case 0x80000000u:
        out[0] = g_hardware_profile.cpuid_max_extended;
        break;
    case 0x80000001u:
        out[2] = (unsigned)host[2] & regs[2];
        out[3] = (unsigned)host[3] & regs[3];
        break;
    case 0x80000002u:
    case 0x80000003u:
    case 0x80000004u:
        memcpy(out, g_hardware_profile.cpu_brand + 16 * (leaf - 0x80000002u), 16);
        break;
    case 0x80000006u: {
        const hardware_cache_profile_t *l2 = scope_l2(HW_CACHE_PERFORMANCE);
        out[2] = (l2->bytes >> 10) << 16 | 0x7u << 12 | g_hardware_profile.cache_line_bytes;
        break;
    }
    case 0x80000007u:
        out[3] = 1u << 8;
        break;
    case 0x80000008u:
        out[0] = regs[0] & 0xFFFFu;
        out[1] = regs[1] & (unsigned)host[1];
        break;
    default:
        break;
    }
    memcpy(regs, out, sizeof(out));
}

/* 画像处理器数归硬件；PEB 调试字段由 process_init 处理。 */
void hardware_init(void)
{
#if defined(_WIN64)
    BYTE *peb = (BYTE *)__readgsqword(0x60);
    *(ULONG *)(peb + 0xB8) = hardware_logical_processors();
#else
    BYTE *peb = (BYTE *)__readfsdword(0x30);
    *(ULONG *)(peb + 0x64) = hardware_logical_processors();
#endif
}

/* 当前实例指令能力与真实处理器特性的交集，API / 共享页共用；内部调用保留错误值。 */
BOOL hardware_processor_feature(DWORD feature)
{
    if (feature >= PF_AVX_INSTRUCTIONS_AVAILABLE && feature <= PF_AVX512F_INSTRUCTIONS_AVAILABLE)
        return FALSE;
    /* PF 常量与 CPUID 位的对应是属性定义，不保存任何实例状态。 */
    static const struct {
        DWORD feature;
        unsigned leaf, reg, bit;
    } instructions[] = {
        {2, 1, 3, 8},
        {3, 1, 3, 23},
        {6, 1, 3, 25},
        {8, 1, 3, 4},
        {10, 1, 3, 26},
        {11, 1, 3, 26},
        {13, 1, 2, 0},
        {14, 1, 2, 13},
        {15, 1, 2, 13},
        {17, 1, 2, 26},
        {28, 1, 2, 30},
        {36, 1, 2, 9},
        {37, 1, 2, 19},
        {38, 1, 2, 20},
        {22, 7, 1, 0},
        {33, 7, 2, 22},
        {42, 7, 1, 9},
        {60, 7, 1, 8},
        {61, 7, 2, 28},
        {7, 0x80000001u, 3, 31},
        {32, 0x80000001u, 3, 27},
        {35, 0x80000001u, 2, 29},
    };
    common_errors_t saved = common_errors_save();
    BOOL result = IsProcessorFeaturePresent(feature);
    for (size_t i = 0; i < sizeof(instructions) / sizeof(instructions[0]); i++) {
        if (instructions[i].feature == feature) {
            unsigned regs[4] = {0};
            runtime_current_cpuid(instructions[i].leaf, 0, regs);
            result = result && ((regs[instructions[i].reg] >> instructions[i].bit) & 1);
        }
    }
    common_errors_restore(saved);
    return result;
}
