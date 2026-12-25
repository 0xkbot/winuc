#ifndef WINUC_HARDWARE_H
#define WINUC_HARDWARE_H
#include "backend/common/common.h"
typedef enum hardware_cache_scope {
    HW_CACHE_PERFORMANCE, /* P 核各自或共享的缓存 */
    HW_CACHE_EFFICIENCY,  /* E 核各自或按簇共享的缓存 */
    HW_CACHE_PACKAGE,     /* 整个封装共享 */
} hardware_cache_scope_t;
typedef struct hardware_cache_profile {
    hardware_cache_scope_t scope;      // 缓存归属核心组或封装
    PROCESSOR_CACHE_TYPE type;         // 固定规格的指令/数据/统一缓存类别，供 CPUID 与拓扑共同读取
    unsigned level, bytes, ways, sharing_cores; // 层级、容量、路数、共享核心数
} hardware_cache_profile_t;
typedef struct hardware_profile {
    uint64_t memory_bytes, available_memory_bytes, disk_bytes, free_disk_bytes; // 固定容量与可用量，字节
    unsigned memory_modules, memory_speed_mhz; // 固定 DIMM 数与频率，容量按总量等分
    wchar_t memory_manufacturer[64], memory_part_number[32]; // DIMM 厂商与料号，WMI 内存属性消费
    unsigned disk_bytes_per_sector, disk_sectors_per_cluster; // API / WMI 共用几何
    unsigned disk_tracks_per_cylinder, disk_sectors_per_track; // 磁盘 IO 几何换算
    wchar_t disk_manufacturer[64]; // 磁盘属性与 WMI 厂商
    wchar_t system_manufacturer[64], system_model[64]; // BIOS 注册表及 WMI 系统身份
    wchar_t disk_model[64], disk_serial[32], disk_firmware[16]; // IO 描述符、WMI 及设备身份共用
    unsigned performance_cores, efficiency_cores; // P/E 物理核心数，拓扑和处理器总量的来源
    unsigned performance_threads, efficiency_threads; // 各类每核线程数；逻辑处理器总数由此计算
    char cpu_vendor[13];               // CPUID leaf 0 厂商串
    char cpu_brand[49];                 // CPUID 品牌叶及画像处理器名称，含终止 NUL
    unsigned cpu_signature;            // CPUID leaf 1 EAX 与系统/API 处理器签名
    unsigned cpu_mhz, cpu_max_mhz, cpu_bus_mhz; // 当前/TSC、最大与外部时钟
    unsigned cpuid_max_basic, cpuid_max_extended; // 画像叶范围
    wchar_t gpu[128];                  // 显示适配器名称
    unsigned gpu_vendor_id, gpu_device_id, gpu_subsystem_id, gpu_revision; // 完整 PCI 四元组
    wchar_t gpu_manufacturer[64], gpu_driver_version[32]; // 注册表、SetupAPI 和 WMI 的 GPU 身份
    uint64_t gpu_memory_bytes;         // 专用显存，字节：24GiB
    unsigned temperature_tenths;       // 0.1°C；WMI 传感器固定读数，宿主有无该类实例都返回
    uint64_t fan_rpm;                  // RPM；同上
    unsigned cache_line_bytes;         // 拓扑缓存记录及 CPUID 缓存行大小
    hardware_cache_profile_t caches[7]; // 各归属 L1D/L1I/L2 与封装 L3，拓扑和 CPUID 借用
} hardware_profile_t;
extern const hardware_profile_t g_hardware_profile;
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned * regs);
BOOL hardware_processor_feature(DWORD feature);
/* All generators borrow caller output for this call; no locks, guest execution or VEH. */
static inline unsigned hardware_logical_processors(void)
{
    return g_hardware_profile.performance_cores * g_hardware_profile.performance_threads
        + g_hardware_profile.efficiency_cores * g_hardware_profile.efficiency_threads;
}
void hardware_query_cpuid(unsigned leaf, unsigned sub, unsigned *regs);
const hardware_cache_profile_t *hardware_scope_l2(hardware_cache_scope_t scope);
void hardware_init(void);
/* One call writes hardware_logical_processors() ABI-native entries. */
void hardware_cpu_set_write(SYSTEM_CPU_SET_INFORMATION *information);
typedef struct hardware_value {
    DWORD type, length;
    BYTE bytes[1024];
} hardware_value_t;
typedef struct hardware_registry_directory hardware_registry_directory_t;
void hardware_value_ansi(hardware_value_t *value);
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);
void hardware_disk_id(wchar_t id[128]);
void hardware_cpu_id(wchar_t id[256]);
bool hardware_device_output(ULONG control, const void *input, ULONG input_length, void *output,
    ULONG capacity, NTSTATUS *status, uint64_t *bytes);
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value);
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value);
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path);
uint64_t hardware_registry_count(const hardware_registry_directory_t *directory);
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
void hardware_registry_at(const hardware_registry_directory_t *directory, uint64_t index,
    const wchar_t **name, hardware_value_t *value);
uint64_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out);
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
unsigned hardware_signature_family(void);
unsigned hardware_signature_model(void);
uint64_t hardware_processor_mask(void);
#endif
