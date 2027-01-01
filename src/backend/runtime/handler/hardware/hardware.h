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
extern const hardware_profile_t hardware_profile;

/* 画像生成器仅在本次调用借用输出，不在 VEH 中调用，不持项目锁或执行 GUEST。 */
/**
 * @brief 将 CPUID 原始型号结果合成为固定画像，并按宿主能力约束所需特性位。
 * @param leaf 请求的 CPUID 叶号，按画像范围归一化。
 * @param sub 请求的 CPUID 子叶号。
 * @param regs 输入原始 EAX、EBX、ECX、EDX 四个值，原位接收画像结果。
 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned * regs);
/**
 * @brief 结合 Windows 支持情况和画像 CPUID 查询处理器特性。
 * @param feature Windows PF_* 特性编号。
 * @return 当前运行环境中该特性可用时返回 TRUE。
 */
BOOL hardware_processor_feature(DWORD feature);
/** @brief 根据 P 核、E 核数量及各自每核线程数计算逻辑处理器数。 */
static inline unsigned hardware_logical_processors(void)
{
    return hardware_profile.performance_cores * hardware_profile.performance_threads
        + hardware_profile.efficiency_cores * hardware_profile.efficiency_threads;
}
/**
 * @brief 从本线程已配对的唯一 Uc 读取型号数据，并合成画像 CPUID。
 * @param leaf 请求的 CPUID 叶号。
 * @param sub 请求的 CPUID 子叶号。
 * @param regs 接收 EAX、EBX、ECX、EDX 四个结果值，仅本次调用借用。
 */
void hardware_query_cpuid(unsigned leaf, unsigned sub, unsigned *regs);
/**
 * @brief 按核心归属定位固定 L2 缓存规格。
 * @param scope 具有独立 L2 规格的 P 核或 E 核归属。
 * @return 借用进程期只读画像中的缓存规格。
 */
const hardware_cache_profile_t *hardware_scope_l2(hardware_cache_scope_t scope);
/** @brief 在 GUEST 执行前将画像逻辑处理器数发布到相关 PEB。 */
void hardware_init(void);
/**
 * @brief 按核心及逻辑处理器编号生成本 ABI 的 CPU Set 记录。
 * @param information 由调用者提供的输出，容量为 hardware_logical_processors() 条。
 */
void hardware_cpu_set_write(SYSTEM_CPU_SET_INFORMATION *information);
typedef struct hardware_value {
    DWORD type, length;
    BYTE bytes[1024];
} hardware_value_t;
typedef struct hardware_registry_directory hardware_registry_directory_t;
/**
 * @brief 就地把已生成的 UTF-16 注册表字符串转换成系统 ANSI 编码。
 * @param value 数值结构，字符串转换后更新其内容和字节长度。
 */
void hardware_value_ansi(hardware_value_t *value);
/**
 * @brief 从 PCI 厂商、设备、子系统及修订号生成显卡硬件 ID。
 * @param id 接收以空字符结束的 ID，容量为 128 个宽字符。
 */
void hardware_gpu_id(wchar_t id[128]);
/**
 * @brief 由型号和序列号生成磁盘实例 ID。
 * @param id 接收以空字符结束的 ID，容量为 128 个宽字符。
 */
void hardware_disk_instance_id(wchar_t id[128]);
/**
 * @brief 由磁盘型号生成 SCSI 硬件 ID。
 * @param id 接收以空字符结束的 ID，容量为 128 个宽字符。
 */
void hardware_disk_id(wchar_t id[128]);
/**
 * @brief 由画像签名生成注册表处理器标识字符串。
 * @param id 接收以空字符结束的标识，容量为 256 个宽字符。
 */
void hardware_cpu_id(wchar_t id[256]);
/**
 * @brief 生成覆盖的设备 IO 应答，并按缓冲容量交付完整数据或可用的描述符前缀。
 * @param control 设备 IO 控制码。
 * @param input 存储属性查询的输入结构。
 * @param input_length 输入结构长度，单位为字节。
 * @param output 应答缓冲区。
 * @param capacity 输出缓冲区容量，单位为字节。
 * @param status 命中时接收 NT 完成状态。
 * @param bytes 命中时接收实际写入字节数。
 * @return 命中画像返回 true，未覆盖请求返回 false 并保留输出。
 */
bool hardware_device_output(ULONG control, const void *input, ULONG input_length, void *output,
    ULONG capacity, NTSTATUS *status, uint64_t *bytes);
/**
 * @brief 通过共享字段描述生成 SetupAPI 属性。
 * @param class_id 待查询设备的类 GUID。
 * @param property SPDRP 属性编号。
 * @param value 接收已编码的设备属性。
 * @return 设备类和属性均受支持时返回 true。
 */
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value);
/**
 * @brief 为画像覆盖的显示或磁盘设备生成 UTF-16 实例 ID 属性。
 * @param class_id 待查询设备的类 GUID。
 * @param value 接收 REG_SZ 类型的实例 ID。
 * @return 设备类受支持时返回 true。
 */
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value);
/**
 * @brief 按实际注册表键路径选择匹配的画像目录。
 * @param path 待查询的键路径，可带机器注册表前缀。
 * @return 命中时借用进程期只读目录，未命中返回 NULL。
 */
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path);
/**
 * @brief 读取画像目录可枚举的字段数。
 * @param directory 借用的画像目录。
 * @return 可用字段数。
 */
uint64_t hardware_registry_count(const hardware_registry_directory_t *directory);
/**
 * @brief 按名称解析画像目录中的字段并编码其注册表内容。
 * @param directory 借用的画像目录。
 * @param name 待查询的字段名，匹配时忽略大小写。
 * @param value 命中时接收已编码内容。
 * @return 找到字段时返回 true。
 */
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
/**
 * @brief 交付画像目录中指定条目的名称及编码后的值。
 * @param directory 借用的画像目录。
 * @param index 调用者确认在目录条数内的枚举索引。
 * @param name 接收进程期只读字段名的借用指针。
 * @param value 接收已编码内容。
 */
void hardware_registry_at(const hardware_registry_directory_t *directory, uint64_t index,
    const wchar_t **name, hardware_value_t *value);
/**
 * @brief 按本 ABI 计算或写入画像拓扑记录。
 * @param ex 选择扩展布局，旧式布局输出所有关系。
 * @param relation 扩展布局下的关系过滤条件。
 * @param out 接收完整记录的输出缓冲区，可为 NULL。
 * @param capacity 输出缓冲区容量，单位为字节。
 * @param returned 可选，在写记录前接收所需字节数。
 * @return 所需字节数，容量不足时只交付长度。
 */
ULONG hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    BYTE *out, ULONG capacity, PULONG returned);
/**
 * @brief 判断扩展处理器关系是否属于固定拓扑范围。
 * @param relation 调用者请求的关系类别。
 * @return 已覆盖时返回 true。
 */
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
/** @brief 从画像 CPUID 签名解出处理器系列号。 */
unsigned hardware_signature_family(void);
/** @brief 从画像 CPUID 签名解出处理器型号。 */
unsigned hardware_signature_model(void);
/** @brief 返回画像唯一处理器组的全体逻辑处理器掩码。 */
uint64_t hardware_processor_mask(void);
#endif
