/* hardware：唯一硬件画像与专项生成（docs/handlers/hardware.md）。
 * hardware_cpuid 的声明在 runtime.h（调用方为只含 runtime.h 的集成补丁）；WMI / DXGI 方法 HOOK 归 wbem.h、dxgi.h。 */
#ifndef UC_WIN_HARDWARE_H
#define UC_WIN_HARDWARE_H

#include "backend/dispatch/api.h"
typedef struct hardware_value { DWORD type, length; BYTE bytes[1024]; } hardware_value_t;
void hardware_value_ansi(hardware_value_t *value); /* 字符串类型转换，保留错误值。 */

typedef enum hardware_cache_scope {
    HW_CACHE_PERFORMANCE, /* P 核各自或共享的缓存 */
    HW_CACHE_EFFICIENCY,  /* E 核各自或按簇共享的缓存 */
    HW_CACHE_PACKAGE,     /* 整个封装共享 */
} hardware_cache_scope_t;

typedef struct hardware_cache_profile {
    hardware_cache_scope_t scope; /* 缓存归属核心组或封装 */
    PROCESSOR_CACHE_TYPE type;
    unsigned level, bytes, ways, sharing_cores; /* 层级、容量、路数、共享核心数 */
} hardware_cache_profile_t;

typedef struct hardware_profile {
    uint64_t memory_bytes, available_memory_bytes, disk_bytes, free_disk_bytes; /* 固定容量与可用量，字节 */
    unsigned memory_modules, memory_speed_mhz;
    wchar_t memory_manufacturer[64], memory_part_number[32];
    unsigned disk_bytes_per_sector, disk_sectors_per_cluster;
    unsigned disk_tracks_per_cylinder, disk_sectors_per_track;
    wchar_t disk_manufacturer[64];
    wchar_t system_manufacturer[64], system_model[64];
    wchar_t disk_model[64], disk_serial[32], disk_firmware[16];
    unsigned performance_cores, efficiency_cores;
    unsigned performance_threads, efficiency_threads; /* 各类每核线程数；逻辑处理器总数由此计算 */
    char cpu_vendor[13];                              /* CPUID leaf 0 厂商串 */
    char cpu_brand[49];
    unsigned cpu_signature;                     /* CPUID leaf 1 EAX 与系统 / API 处理器签名 */
    unsigned cpu_mhz, cpu_max_mhz, cpu_bus_mhz; /* 当前/TSC、最大与外部时钟 */
    unsigned cpuid_max_basic, cpuid_max_extended;
    wchar_t gpu[128]; /* 显示适配器名称 */
    unsigned gpu_vendor_id, gpu_device_id, gpu_subsystem_id, gpu_revision;
    wchar_t gpu_manufacturer[64], gpu_driver_version[32];
    uint64_t gpu_memory_bytes;   /* 专用显存，字节 */
    unsigned temperature_tenths; /* 0.1°C；WMI 传感器固定读数 */
    uint64_t fan_rpm;            /* RPM；同上 */
    unsigned cache_line_bytes;
    hardware_cache_profile_t
        caches[7]; /* 每个归属内按 L1D、L1I、L2 排列，L3 在最后（拓扑记录与 CPUID 叶 4 按此顺序） */
} hardware_profile_t;

/* 进程期只读，共同消费者借用：各通用 handler、CPUID 与 PEB 处理器数，time_shared_read（KUSER 两个画像字段）。 */
extern const hardware_profile_t g_hardware_profile;

/* 画像逻辑处理器总数。 */
static inline unsigned hardware_logical_processors(void)
{
    return g_hardware_profile.performance_cores * g_hardware_profile.performance_threads +
           g_hardware_profile.efficiency_cores * g_hardware_profile.efficiency_threads;
}

/* 后端初始化第 7 步，只写 PEB.NumberOfProcessors。 */
void hardware_init(void);
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);
BOOL hardware_processor_feature(DWORD feature);
char *hardware_utf8(const wchar_t *text); /* 私有堆，调用方 common_free；保留错误值 */

/* 专项生成器；调用方拥有临时输出，目录为进程期只读借用；均无项目锁、非 VEH。 */
typedef struct hardware_registry_directory hardware_registry_directory_t;
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path);
size_t hardware_registry_count(const hardware_registry_directory_t *directory);
bool hardware_registry_value(const hardware_registry_directory_t *directory, const wchar_t *name,
                             hardware_value_t *value);
void hardware_registry_at(const hardware_registry_directory_t *directory, size_t index,
                          const wchar_t **name, hardware_value_t *value);
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value);
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value);
/* false 为表外且不写输出；true 包括不足缓冲/部分交付，status/bytes 是实际结果。 */
bool hardware_device_output(ULONG control, const void *input, void *output, ULONG capacity,
                            NTSTATUS *status, ULONG_PTR *bytes);
#if defined(_WIN64)
/* Same source, native AMD64 ABI inside the PE32 image. Directory data is the
 * same image-lifetime borrow; outputs remain owned by the current real frame. */
const hardware_registry_directory_t *hardware_registry_find64(const wchar_t *path);
bool hardware_registry_value64(const hardware_registry_directory_t *directory,
                              const wchar_t *name, hardware_value_t *value);
bool hardware_device_output64(ULONG control, const void *input, void *output, ULONG capacity,
                             NTSTATUS *status, ULONG_PTR *bytes);
#endif
/* out 为 NULL 时只返回所需字节数；非 NULL 时调用方已按返回长度提供存储。ex=false 不使用 relation。 */
size_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out);
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
unsigned hardware_signature_family(void);
unsigned hardware_signature_model(void);
KAFFINITY hardware_processor_mask(void);
#endif
