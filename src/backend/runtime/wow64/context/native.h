#ifndef WINUC_WOW64_CONTEXT_NATIVE_H
#define WINUC_WOW64_CONTEXT_NATIVE_H
#include "backend/runtime/context/environment.h"

/**
 * @brief 绑定 AMD64 现场操作、确定 GUEST 存储布局并登记 VEH。
 * @param slot_offset PE32 模块 TLS 中 AMD64 配对环境槽的字节偏移。
 * @param nx_cpu_offset TLS 中首次 NX 的 CPU 现场字节偏移。
 * @param nx_flags_offset TLS 中首次 NX 的有效组字节偏移。
 * @param xstate GUEST 扩展 CPU 状态掩码。
 * @param amd64_code 接收实际 AMD64 CS 的代码段描述。
 */
void wow64_amd64_context_init(uint32_t slot_offset, uint32_t nx_cpu_offset,
    uint32_t nx_flags_offset, uint64_t xstate, runtime_cpu_segment_t * amd64_code);

/**
 * @brief 从 AMD64 端定位当前线程的 PE32 后端静态 TLS 块。
 * @return 系统持有的模块块，PE32 装载器尚未发布时返回空指针。
 */
const BYTE *wow64_amd64_tls_module(void);
extern WORD wow64_amd64_cs;
/**
 * @brief 将 AMD64 NX 处理器登记到本机 VEH 链首。
 * @return 系统登记成功时为真。
 */
bool wow64_amd64_context_veh_register(void);
/**
 * @brief 采集已认领的 AMD64 NX 输入并设置系统恢复落点。
 * @param source 系统在本次 VEH 回调内借出的 GUEST 现场，写回恢复 PC、SP 及参数。
 * @param block 本次回调借用的 PE32 后端模块 TLS 块。
 */
void wow64_amd64_context_capture_nx(CONTEXT *source, const BYTE *block);
/**
 * @brief 取得 AMD64 系统现场缓冲所需长度。
 * @return 包含调试寄存器及所需扩展特性的存储字节数。
 */
ULONG wow64_amd64_context_length(void);
/**
 * @brief 取得用于普通 AMD64 GUEST 交接的 Windows 现场组。
 * @return Windows CONTEXT 标志。
 */
DWORD wow64_amd64_context_flags(void);
/**
 * @brief 按选定组在调用方缓冲中建立 AMD64 系统现场。
 * @param storage 容量至少为 wow64_amd64_context_length 的字节缓冲。
 * @param flags Windows CONTEXT 组。
 * @return 借用 storage 内的标准 CONTEXT 部分。
 */
CONTEXT *wow64_amd64_context_initialize_storage(void *storage, DWORD flags);
/**
 * @brief 将逻辑 GUEST CPU 现场导出到已初始化的 AMD64 CONTEXT。
 * @param cpu GUEST CPU 输入。
 * @param target 接收标准寄存器组及可用的 AVX 扩展状态。
 */
void wow64_amd64_context_guest_export(const runtime_cpu_state_t *cpu, CONTEXT *target);
/**
 * @brief 从系统 AMD64 现场导入有效 CPU 组。
 * @param cpu 接收本次交回的 GUEST CPU 数据。
 * @param source 系统 CONTEXT，按其有效组读取。
 */
void wow64_amd64_context_cpu_read(runtime_cpu_state_t *cpu, const CONTEXT *source);
/**
 * @brief 定位系统扩展现场中已启用的 AVX 区域。
 * @param context 含 Windows 扩展状态的 AMD64 CONTEXT。
 * @return 借用其 AVX 区域，掩码未启用时为空。
 */
void *wow64_amd64_context_active_avx(CONTEXT *context);
/**
 * @brief 在 AMD64 安装准备好的 GUEST 现场，等待同一 HOST 帧续行。
 * @param cpu 供受管 NX 写入的 GUEST 现场。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param work 本次 WoW64 ABI 帧借出的工作寄存器值，恢复 HOST 后结束借用。
 * @param target 已准备的 AMD64 CONTEXT。
 */
void wow64_amd64_context_run_guest(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const uint64_t *work, CONTEXT *target);
/** @brief 原生 GUEST 操作正常完成后沿已保存的 AMD64 HOST 续行返回。 */
__declspec(noreturn) void wow64_amd64_context_return_host(void);
extern NTSTATUS (NTAPI *wow64_amd64_rtl_copy_context)(PCONTEXT, ULONG, PCONTEXT);

#endif
