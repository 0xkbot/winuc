#include "hardware.h"
#include <string.h>
#include <wchar.h>
#include <stdio.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/execute.h"
#include "backend/runtime/thread.h"

/**
 * @brief 按当前系统代码页编码 UTF-16 数据。
 * @param output 多字节输出缓冲区。
 * @param capacity 输出容量，单位为字节。
 * @param written 接收实际写入字节数。
 * @param input 源 UTF-16 数据。
 * @param input_bytes 输入数据字节数。
 * @return Windows 编码操作的 NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI RtlUnicodeToMultiByteN(PCHAR output, ULONG capacity,
    PULONG written, PCWCH input, ULONG input_bytes);

const hardware_profile_t hardware_profile = {
    .memory_bytes = 32ULL * 1024 * 1024 * 1024,
    .available_memory_bytes = 24ULL * 1024 * 1024 * 1024,
    .disk_bytes = 2000000000000ULL, .free_disk_bytes = 1000000000000ULL,
    .memory_modules = 2, .memory_speed_mhz = 4800,
    .memory_manufacturer = L"Kingston", .memory_part_number = L"KF548C38BB-16",
    .disk_bytes_per_sector = 512, .disk_sectors_per_cluster = 8,
    .disk_tracks_per_cylinder = 255, .disk_sectors_per_track = 63,
    .disk_manufacturer = L"Samsung",
    .system_manufacturer = L"ASUSTeK COMPUTER INC.", .system_model = L"System Product Name",
    .disk_model = L"Samsung SSD 990 PRO 2TB", .disk_serial = L"S7DNNX0W000001", .disk_firmware = L"4B2QJXD7",
    .performance_cores = 8, .efficiency_cores = 8,
    .performance_threads = 2, .efficiency_threads = 1, /* 共24逻辑处理器。 */
    .cpu_vendor = "GenuineIntel", .cpu_brand = "12th Gen Intel(R) Core(TM) i9-12900K",
    .cpu_signature = 0x00090672, /* family6、model0x97、stepping2。 */
    .cpu_mhz = 3000, .cpu_max_mhz = 5200, .cpu_bus_mhz = 100,
    .cpuid_max_basic = 0x1F, .cpuid_max_extended = 0x80000008,
    .gpu = L"NVIDIA GeForce RTX 4090", .gpu_vendor_id = 0x10DE, .gpu_device_id = 0x2684,
    .gpu_subsystem_id = 0x16E110DE, .gpu_revision = 0xA1,
    .gpu_manufacturer = L"NVIDIA", .gpu_driver_version = L"32.0.15.6094",
    .gpu_memory_bytes = 24ULL * 1024 * 1024 * 1024,
    .temperature_tenths = 450, .fan_rpm = 1200, .cache_line_bytes = 64,
    /* scope、type、level、bytes、ways、sharing_cores。 */
    .caches = {
        { HW_CACHE_PERFORMANCE, CacheData,        1, 48 * 1024,        12, 1 },
        { HW_CACHE_PERFORMANCE, CacheInstruction, 1, 32 * 1024,         8, 1 },
        { HW_CACHE_PERFORMANCE, CacheUnified,     2, 1280 * 1024,      10, 1 },
        { HW_CACHE_EFFICIENCY,  CacheData,        1, 32 * 1024,         8, 1 },
        { HW_CACHE_EFFICIENCY,  CacheInstruction, 1, 64 * 1024,         8, 1 },
        { HW_CACHE_EFFICIENCY,  CacheUnified,     2, 2 * 1024 * 1024,  16, 4 },
        { HW_CACHE_PACKAGE,     CacheUnified,     3, 30 * 1024 * 1024, 12, 16 }
    }
};

/**
 * @brief 计算覆盖连续编号所需的二进制位数。
 * @param count 待编号的项目数。
 * @return 可表示从零开始的全部项目编号的最小位宽。
 */
static unsigned id_bits(unsigned count)
{
    unsigned bits = 0;
    while ((1u << bits) < count) ++bits;
    return bits;
}
/** @brief 返回每个 P 核逻辑线程编号所占的位数。 */
static unsigned smt_bits(void) { return id_bits(hardware_profile.performance_threads); }
/** @brief 返回全部物理核心编号所占的位数。 */
static unsigned core_bits(void)
{
    return id_bits(hardware_profile.performance_cores + hardware_profile.efficiency_cores);
}
/**
 * @brief 为确定性缓存参数叶编码 P 核或封装缓存规格。
 * @param sub 缓存子叶号，等于或大于四时保留调用方预先清零的结果。
 * @param out 接收 EAX、EBX、ECX、EDX 四个值。
 */
static void cpuid_cache(unsigned sub, unsigned out[4])
{
    if (sub >= 4) return;
    const hardware_cache_profile_t *c = &hardware_profile.caches[sub == 3 ? 6 : sub];
    unsigned type = c->type == CacheData ? 1 : c->type == CacheInstruction ? 2 : 3;
    unsigned sharing = sub == 3 ? (1u << (smt_bits() + core_bits())) : (1u << smt_bits());
    out[0] = type | (c->level << 5) | 0x100 | ((sharing - 1) << 14)
        | ((hardware_profile.performance_cores + hardware_profile.efficiency_cores - 1) << 26);
    out[1] = (hardware_profile.cache_line_bytes - 1) | ((c->ways - 1) << 22);
    out[2] = c->bytes / (c->ways * hardware_profile.cache_line_bytes) - 1;
    out[3] = sub == 3 ? 4 : 0;
}
/**
 * @brief 为扩展拓扑叶编码 SMT 层、核心层及层级终止。
 * @param sub 待查询的拓扑子叶号。
 * @param out 接收四个寄存器值，未赋值的字段沿用调用方清零值。
 */
static void cpuid_topology(unsigned sub, unsigned out[4])
{
    out[2] = sub;
    if (sub == 0) {
        out[0] = smt_bits(); out[1] = hardware_profile.performance_threads; out[2] |= 0x100;
    } else if (sub == 1) {
        out[0] = smt_bits() + core_bits(); out[1] = hardware_logical_processors(); out[2] |= 0x200;
    }
}
/**
 * @brief 按 CPUID 叶和子叶合成固定画像，对需要实际支持的能力取型号与宿主能力交集。
 * @param leaf CPUID 请求叶号，超出画像范围时改按最高基本叶处理。
 * @param sub CPUID 子叶号，随查询传给型号和宿主。
 * @param regs 输入原始型号的 EAX、EBX、ECX、EDX，原位接收画像结果。
 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned *regs)
{
    if ((leaf > hardware_profile.cpuid_max_basic && leaf < 0x80000000u)
        || leaf > hardware_profile.cpuid_max_extended) {
        leaf = hardware_profile.cpuid_max_basic;
        runtime_host_tls_t *tls = common_thread_tls();
        uc_win_cpuid(tls->record.uc, leaf, sub, regs);
    }
    unsigned model[4] = {regs[0], regs[1], regs[2], regs[3]};
    unsigned host[4] = {0};
    __asm__ volatile("cpuid" : "=a"(host[0]), "=b"(host[1]), "=c"(host[2]), "=d"(host[3]) : "a"(leaf), "c"(sub));
    memset(regs, 0, 4 * sizeof(*regs));
    switch (leaf) {
    case 0:
        regs[0] = hardware_profile.cpuid_max_basic;
        memcpy(&regs[1], hardware_profile.cpu_vendor, 4);
        memcpy(&regs[3], hardware_profile.cpu_vendor + 4, 4);
        memcpy(&regs[2], hardware_profile.cpu_vendor + 8, 4);
        break;
    case 1:
        regs[0] = hardware_profile.cpu_signature;
        regs[1] = (hardware_logical_processors() << 16) | ((hardware_profile.cache_line_bytes / 8) << 8);
        regs[2] = model[2] & host[2] & ~((1u << 31) | (1u << 28) | (1u << 12) | (1u << 29));
        regs[3] = (model[3] & host[3]) | (1u << 28);
        break;
    case 2: regs[0] = 0x00feff01; regs[1] = 0xf0; break;
    case 4: cpuid_cache(sub, regs); break;
    case 7:
        for (unsigned i = 0; i < 4; ++i) regs[i] = model[i] & host[i];
        if (sub == 0) {
            regs[0] = model[0];
            regs[1] &= ~((1u << 5) | (1u << 16) | (1u << 17) | (1u << 21) | (1u << 26)
                | (1u << 27) | (1u << 28) | (1u << 30) | (1u << 31));
            regs[2] &= ~((1u << 1) | (1u << 6) | (1u << 11) | (1u << 12) | (1u << 14));
            regs[3] &= ~((1u << 2) | (1u << 3) | (1u << 8) | (1u << 23));
        } else if (sub == 1) regs[0] &= ~((1u << 4) | (1u << 5));
        break;
    case 0xb: case 0x1f: cpuid_topology(sub, regs); break;
    case 0xd:
        memcpy(regs, model, sizeof(model));
        if (sub == 0) { regs[0] &= host[0]; regs[3] &= host[3]; }
        else if (sub == 1) { regs[0] &= host[0]; regs[2] &= host[2]; regs[3] &= host[3]; }
        break;
    case 0x15: regs[0] = 1; regs[1] = hardware_profile.cpu_mhz; regs[2] = 1000000; break;
    case 0x16: regs[0] = hardware_profile.cpu_mhz; regs[1] = hardware_profile.cpu_max_mhz; regs[2] = hardware_profile.cpu_bus_mhz; break;
    case 0x1a: regs[0] = 0x40000000; break;
    case 0x80000000: regs[0] = hardware_profile.cpuid_max_extended; break;
    case 0x80000001:
        regs[2] = model[2] & host[2]; regs[3] = model[3] & host[3];
        regs[2] &= ~((1u << 11) | (1u << 16));
        break;
    case 0x80000002: case 0x80000003: case 0x80000004:
        memcpy(regs, hardware_profile.cpu_brand + (leaf - 0x80000002) * 16, 16); break;
    case 0x80000006:
        regs[2] = ((hardware_scope_l2(HW_CACHE_PERFORMANCE)->bytes / 1024) << 16) | 0x7000 | hardware_profile.cache_line_bytes; break;
    case 0x80000007: regs[3] = 1u << 8; break;
    case 0x80000008:
        regs[0] = model[0]; regs[1] = model[1] & host[1]; regs[3] = model[3] & host[3]; break;
    }
}
/**
 * @brief 从当前线程的 Uc 获取 CPUID 型号原始数据，再向同一组结果应用画像。
 * @param leaf 待查询的 CPUID 叶号。
 * @param sub 待查询的 CPUID 子叶号。
 * @param regs 由调用方提供的四格结果缓冲区，依序写入 EAX、EBX、ECX、EDX。
 */
void hardware_query_cpuid(unsigned leaf, unsigned sub, unsigned *regs)
{
    runtime_host_tls_t *tls = common_thread_tls();
    uc_win_cpuid(tls->record.uc, leaf, sub, regs);
    hardware_cpuid(leaf, sub, regs);
}
static const struct { DWORD feature; unsigned leaf, reg, bit; } instructions[] = {
    {PF_COMPARE_EXCHANGE_DOUBLE, 1, 3, 8}, {PF_MMX_INSTRUCTIONS_AVAILABLE, 1, 3, 23},
    {PF_XMMI_INSTRUCTIONS_AVAILABLE, 1, 3, 25}, {PF_XMMI64_INSTRUCTIONS_AVAILABLE, 1, 3, 26},
    {PF_3DNOW_INSTRUCTIONS_AVAILABLE, 0x80000001, 3, 31}, {PF_RDTSC_INSTRUCTION_AVAILABLE, 1, 3, 4},
    {PF_PAE_ENABLED, 1, 3, 6}, {PF_SSE3_INSTRUCTIONS_AVAILABLE, 1, 2, 0},
    {PF_COMPARE_EXCHANGE128, 1, 2, 13}, {PF_COMPARE64_EXCHANGE128, 1, 2, 13},
    {PF_CHANNELS_ENABLED, 1, 2, 3}, {PF_XSAVE_ENABLED, 1, 2, 26},
    {PF_RDWRFSGSBASE_AVAILABLE, 7, 1, 0}, {PF_FASTFAIL_AVAILABLE, 1, 3, 0},
    {PF_NX_ENABLED, 0x80000001, 3, 20}, {PF_RDRAND_INSTRUCTION_AVAILABLE, 1, 2, 30},
    {PF_RDTSCP_INSTRUCTION_AVAILABLE, 0x80000001, 3, 27}, {PF_RDPID_INSTRUCTION_AVAILABLE, 7, 2, 22},
    {PF_SSSE3_INSTRUCTIONS_AVAILABLE, 1, 2, 9}, {PF_SSE4_1_INSTRUCTIONS_AVAILABLE, 1, 2, 19},
    {PF_SSE4_2_INSTRUCTIONS_AVAILABLE, 1, 2, 20}, {PF_AVX_INSTRUCTIONS_AVAILABLE, 1, 2, 28},
    {PF_AVX2_INSTRUCTIONS_AVAILABLE, 7, 1, 5}, {PF_AVX512F_INSTRUCTIONS_AVAILABLE, 7, 1, 16},
};
/**
 * @brief 按 Windows 可用性和画像 CPUID 回答处理器特性查询。
 * @param feature 待查询的 Windows PF_* 特性编号。
 * @return 当前环境报告可用时返回 TRUE。
 */
BOOL hardware_processor_feature(DWORD feature)
{
    if (!IsProcessorFeaturePresent(feature)) return FALSE;
    for (unsigned i = 0; i < sizeof(instructions) / sizeof(instructions[0]); ++i) {
        if (instructions[i].feature == feature) {
            if (feature == PF_FASTFAIL_AVAILABLE) return TRUE;
            unsigned regs[4] = {0}; hardware_query_cpuid(instructions[i].leaf, 0, regs);
            return (regs[instructions[i].reg] & (1u << instructions[i].bit)) != 0;
        }
    }
    return IsProcessorFeaturePresent(feature);
}
/** @brief 向当前进程的 PEB 发布画像逻辑处理器总数，PE32 同时更新 WoW64 的原生 PEB。 */
void hardware_init(void)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
#if defined(_WIN64)
    BYTE *peb = NULL; memcpy(&peb, teb + 0x60, sizeof(peb));
    *(ULONG *)(peb + 0xb8) = hardware_logical_processors();
#else
    BYTE *peb = NULL; memcpy(&peb, teb + 0x30, sizeof(peb));
    *(ULONG *)(peb + 0x64) = hardware_logical_processors();
    LONG offset = 0; memcpy(&offset, teb + 0xfdc, sizeof(offset));
    uint64_t native_peb = 0; memcpy(&native_peb, teb + offset + 0x60, sizeof(native_peb));
    *(ULONG *)((BYTE *)(uintptr_t)native_peb + 0xb8) = hardware_logical_processors();
#endif
}
/**
 * @brief 将已生成的注册表字符串转换为系统 ANSI 编码。
 * @param value 字符串内容及字节长度会原位更新的画像值，类型字段保留原值。
 */
void hardware_value_ansi(hardware_value_t *value)
{
    if (value->type != REG_SZ && value->type != REG_EXPAND_SZ && value->type != REG_MULTI_SZ) return;
    char bytes[1024] = {0};
    ULONG count = 0;
    NTSTATUS status = RtlUnicodeToMultiByteN(bytes, sizeof(bytes), &count,
        (const WCHAR *)value->bytes, value->length);
    if (status < 0) trace_failure_fatal("RtlUnicodeToMultiByteN status=0x%08lx", (ULONG)status);
    memcpy(value->bytes, bytes, count); value->length = count;
}
/**
 * @brief 按画像 PCI 四元组格式化显卡硬件 ID。
 * @param id 接收零结尾 ID 的 128 宽字符缓冲区。
 */
void hardware_gpu_id(wchar_t id[128])
{
    swprintf(id, 128, L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X&REV_%02X", hardware_profile.gpu_vendor_id,
        hardware_profile.gpu_device_id, hardware_profile.gpu_subsystem_id, hardware_profile.gpu_revision);
}
/**
 * @brief 按画像磁盘型号格式化 SCSI 硬件 ID。
 * @param id 接收零结尾 ID 的 128 宽字符缓冲区。
 */
void hardware_disk_id(wchar_t id[128]) { swprintf(id, 128, L"SCSI\\Disk%ls", hardware_profile.disk_model); }
/**
 * @brief 按磁盘型号和序列号格式化 SCSI 实例 ID。
 * @param id 接收零结尾实例 ID 的 128 宽字符缓冲区。
 */
void hardware_disk_instance_id(wchar_t id[128])
{
    swprintf(id, 128, L"SCSI\\Disk%ls\\%ls", hardware_profile.disk_model, hardware_profile.disk_serial);
}
/**
 * @brief 将 CPUID 签名中的系列、型号和步进格式化为注册表处理器标识。
 * @param id 接收零结尾标识的 256 宽字符缓冲区。
 */
void hardware_cpu_id(wchar_t id[256])
{
    swprintf(id, 256, L"Intel64 Family %u Model %u Stepping %u", hardware_signature_family(), hardware_signature_model(),
        hardware_profile.cpu_signature & 15);
}
