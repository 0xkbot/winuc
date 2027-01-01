#ifndef WINUC_WOW64_API_H
#define WINUC_WOW64_API_H
#include "backend/runtime/context/state.h"

/* AMD64 HOST 命中监控时交付 PE32 的调用观察结果。 */
typedef struct wow64_call_observation {
    /* name 是 PE32 堆分配基址，signature 借用进程期签名，arguments 指向分配内的实参。两个地址可为 0。 */
    gaddr_t name, signature, arguments;
    /* 实际返回 PC 和隐藏返回缓冲区地址，未使用缓冲区时 result_address 为 0。 */
    gaddr_t return_pc, result_address;
} wow64_call_observation_t;

#if !defined(_WIN64)
/**
 * @brief 从 PE32 HOST 观察 AMD64 调用，按真实地址或服务号选择监控。
 * @param cpu 调用点的 GUEST CPU 现场。
 * @param target 普通函数地址或系统服务号。
 * @param syscall 为真时按 AMD64 syscall ABI 解释键和参数位置。
 * @param return_pc syscall 指令后的原续行，普通调用从栈取得。
 * @param observation 命中时接收参数、返回位置、签名及由 PE32 堆持有的名称。
 * @return 已绑定的 handler 地址，未命中或无 handler 时为零。
 */
gaddr_t wow64_call_amd64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
/**
 * @brief 从 PE32 HOST 请求按 AMD64 签名生成调用返回日志文本。
 * @param cpu GUEST 实际返回时的 CPU 现场。
 * @param signature 借用的 AMD64 签名地址。
 * @param arguments 调用入口保留的原始参数字节。
 * @param result_address 间接返回对象地址，直接返回时为零。
 * @return 由 PE32 调用者用 common_free 归还的 UTF-8 文本。
 */
char * wow64_call_amd64_api_format(const runtime_cpu_state_t * cpu, gaddr_t signature,
    const uint8_t * arguments, gaddr_t result_address);
/**
 * @brief 为已撤 X 的 AMD64 syscall 在可执行缓冲中写入续行入口。
 * @param pc 原 syscall 指令 PC。
 * @param next_pc 原调用点后续指令 PC。
 * @param entry 接收生成入口的可写缓冲。
 */
void wow64_call_amd64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t * entry);
#else
/** @brief 绑定 AMD64 日志依赖并按本进程 ntdll 的实际导出建立地址和服务号索引。 */
void wow64_amd64_api_init(void);
/**
 * @brief 在 AMD64 提取已登记调用的实际参数和返回边界，交给 PE32 日志消费者。
 * @param cpu 调用点的 GUEST CPU 现场。
 * @param target 函数实际地址或完整服务号。
 * @param syscall 为真时使用服务号索引和 syscall 参数位置。
 * @param return_pc syscall 原续行，普通调用从 GUEST 栈读取。
 * @param observation 命中时接收供 PE32 消费的观察数据。
 * @return 已绑定的 handler 地址，未命中或无 handler 时为零。
 */
gaddr_t wow64_amd64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation);
/**
 * @brief 在 AMD64 HOST 格式化返回现场和入口保存的实参。
 * @param cpu GUEST 返回现场。
 * @param signature 进程期借用的 AMD64 签名地址。
 * @param arguments 日志记录保存的实参字节。
 * @param result_address 间接返回对象地址，直接返回时为零。
 * @return PE32 堆上的 UTF-8 文本，PE32 消费者用 common_free 归还。
 */
char *wow64_amd64_api_format(const runtime_cpu_state_t *cpu, gaddr_t signature,
    const uint8_t *arguments, gaddr_t result_address);
/**
 * @brief 将借用的 UTF-16 文本转换为日志 UTF-8。
 * @param source 本次调用借用的 UTF-16 字符缓冲。
 * @param count 输入的 UTF-16 码元数。
 * @return AMD64 分配的带引号和转义的 UTF-8 文本，由调用方用 wow64_amd64_free 释放。
 */
char *wow64_amd64_api_format_wide(const wchar_t *source, uint64_t count);
/**
 * @brief 在 AMD64 生成执行原 syscall 并回到原控制流的入口。
 * @param pc 原 syscall 指令 PC。
 * @param next_pc 原调用点后续指令 PC。
 * @param entry 调用者提供的机器码输出缓冲。
 */
void wow64_amd64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t * entry);
#endif
#endif
