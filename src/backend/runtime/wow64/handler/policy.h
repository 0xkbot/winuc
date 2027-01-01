#ifndef WINUC_WOW64_HANDLER_POLICY_H
#define WINUC_WOW64_HANDLER_POLICY_H
#include "backend/runtime/handler/hardware/hardware.h"

/* These fixed calls borrow PE32-addressable inputs for the duration of the call. */
/**
 * @brief 在 PE32 硬件画像中按真实 NT 注册表路径定位目录。
 * @param path 本次调用借用的 PE32 可寻址 UTF-16 路径。
 * @return 画像借出的目录记录，未覆盖时为空。
 */
const hardware_registry_directory_t *wow64_call_x86_registry_find(const wchar_t *path);
/**
 * @brief 调用 PE32 画像生成对应目录下的注册表值。
 * @param directory 借用的 PE32 画像目录。
 * @param name PE32 可寻址的 UTF-16 值名称。
 * @param value 接收画像值的 PE32 可寻址存储。
 * @return 找到可生成的值时为真。
 */
bool wow64_call_x86_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);

/* Native views of the time state owned and initialized by runtime time. */
/**
 * @brief 从 AMD64 读取共用的单调经过时间。
 * @return 以 100 纳秒为单位的经过时间。
 */
uint64_t wow64_amd64_time_elapsed(void);
/**
 * @brief 以当前真实计数从 AMD64 补足共用时间视图。
 * @param target 要到达的经过时间，单位为 100 纳秒。
 */
void wow64_amd64_time_advance(uint64_t target);
/**
 * @brief 从 AMD64 读取基准墙钟加共用经过时间。
 * @return FILETIME 单位的墙钟。
 */
uint64_t wow64_amd64_time_wall(void);
/**
 * @brief 从 AMD64 按同一时间视图和系统频率生成 QPC 值。
 * @return 以系统 QPC 计数为单位的计数值。
 */
uint64_t wow64_amd64_time_qpc(void);

/* Same generators, compiled with native AMD64 SDK output layouts. */
/**
 * @brief 按 AMD64 输出布局生成硬件画像的固定 IOCTL 结果。
 * @param control 设备控制码。
 * @param input 请求参数缓冲。
 * @param input_length 输入缓冲字节数。
 * @param output 接收系统布局的输出缓冲。
 * @param capacity 输出最多可写字节数。
 * @param status 接收已处理请求的 NTSTATUS。
 * @param bytes 接收已处理请求的实际输出字节数。
 * @return 画像识别并处理该请求时为真。
 */
bool wow64_amd64_hardware_device_output(ULONG control, const void *input, ULONG input_length, void *output,
    ULONG capacity, NTSTATUS *status, uint64_t *bytes);
/**
 * @brief 按 AMD64 SDK 布局生成固定逻辑处理器拓扑。
 * @param ex 是否使用可变长扩展布局。
 * @param relation 扩展查询的关系筛选。
 * @param out 接收完整记录的输出缓冲区，可为 NULL。
 * @param capacity 输出缓冲区容量，单位为字节。
 * @param returned 可选，在写记录前接收所需字节数。
 * @return 所需字节数，容量不足时只交付长度。
 */
ULONG wow64_amd64_hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation,
    BYTE *out, ULONG capacity, PULONG returned);
/**
 * @brief 判断处理器关系是否属于固定画像支持的拓扑类型。
 * @param relation SDK 逻辑处理器关系。
 * @return 该关系由生成器覆盖时为真。
 */
bool wow64_amd64_hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
/**
 * @brief 从同一份硬件画像取得处理器位掩码。
 * @return 当前固定处理器组中启用的处理器掩码。
 */
uint64_t wow64_amd64_hardware_processor_mask(void);

#endif
