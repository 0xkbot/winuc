#ifndef WINUC_WOW64_EXCEPTION_H
#define WINUC_WOW64_EXCEPTION_H
#include "backend/runtime/context/environment.h"

#if !defined(_WIN64)
/**
 * @brief 从当前 PE32 HOST 向 AMD64 GUEST 投递仿真故障。
 * @param cpu GUEST 故障现场，供系统分派和 NX 交回。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param record UC 故障转换得到的系统异常记录。
 * @param first 是否按首次机会投递。
 * @param host32 兼容模式返回时使用的 x86 HOST 续行存储。
 */
void wow64_call_amd64_exception_deliver(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const EXCEPTION_RECORD64 *record, bool first, CONTEXT *host32);
#elif defined(WINUC_WOW64_NATIVE)
/** @brief 在 AMD64 ntdll 可用后绑定系统异常投递及状态抛出入口。 */
void wow64_amd64_exception_init(void);
#endif

#endif
