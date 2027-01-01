#ifndef WINUC_WOW64_NTDLL_H
#define WINUC_WOW64_NTDLL_H
#include "backend/runtime/context/state.h"

#if !defined(_WIN64)
/**
 * @brief 从 PE32 初始化 AMD64 运行时并绑定原生系统入口。
 * @param context_offset 后端模块 TLS 中 AMD64 配对环境槽的字节偏移。
 * @param nx_cpu_offset TLS 中首次 NX 的 CPU 现场字节偏移。
 * @param nx_flags_offset TLS 中首次 NX 的有效组字节偏移。
 * @param xstate GUEST 扩展 CPU 状态掩码。
 * @param amd64_code 接收实际 AMD64 代码段描述。
 * @param failed_operation 早期绑定失败时接收 PE32 映像中的静态诊断文本地址。
 * @return 初始化状态。
 */
NTSTATUS wow64_call_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t * amd64_code, uint64_t *failed_operation);
#elif defined(WINUC_WOW64_NATIVE)
#define WOW64_CURRENT_PROCESS ((HANDLE)(LONG_PTR)-1)

extern void * wow64_amd64_c_specific_handler;
/* AMD64 ntdll 初始化绑定，原生异常投递与 VEH 共用。 */
extern void (NTAPI *wow64_amd64_rtl_raise_status)(NTSTATUS);
/**
 * @brief 借用已绑定的本进程 AMD64 ntdll 直接导出，缺失时按后端致命失败处理。
 * @param name 导出名称。
 * @return 进程期有效的导出地址。
 */
void * wow64_amd64_ntdll_export(const char * name);
/**
 * @brief 取得已绑定的 AMD64 ntdll 映像基址。
 * @return 系统装载器持有的进程期映像地址。
 */
const BYTE * wow64_amd64_ntdll_image(void);

/**
 * @brief 绑定已装载的 AMD64 ntdll，登记展开表并初始化原生模块。
 * @param context_offset PE32 模块 TLS 中 AMD64 配对环境槽的字节偏移。
 * @param nx_cpu_offset TLS 中首次 NX 的 CPU 现场字节偏移。
 * @param nx_flags_offset TLS 中首次 NX 的有效组字节偏移。
 * @param xstate GUEST 扩展 CPU 状态掩码。
 * @param amd64_code 接收实际 AMD64 代码段描述。
 * @param failed_operation 早期失败时接收静态诊断文本地址。
 * @return AMD64 初始化状态。
 */
NTSTATUS wow64_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t * amd64_code, uint64_t *failed_operation);
#endif

#endif
