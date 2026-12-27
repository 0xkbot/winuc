#ifndef WINUC_WOW64_CONTEXT_H
#define WINUC_WOW64_CONTEXT_H
#include "backend/runtime/context/environment.h"

#if !defined(_WIN64)
/**
 * @brief 按 TEB32.WowTebOffset 的有符号偏移定位同一线程的真实 TEB64。
 * @param teb32 该线程的真实 TEB32 地址。
 * @return TEB64 地址。
 */
static inline gaddr_t wow64_teb64_address(gaddr_t teb32)
{
    LONG offset = 0;
    __builtin_memcpy(&offset, (const BYTE *)(uintptr_t)teb32 + 0x0fdc, sizeof(offset));
    return (gaddr_t)((int64_t)teb32 + offset);
}

/**
 * @brief 取得当前原生往返借用的 GUEST CPU 现场。
 * @param environment AMD64 配对环境地址。
 * @return 当前 HOST 帧的现场指针，借用至该次往返结束。
 */
runtime_cpu_state_t * wow64_call_amd64_context_cpu(gaddr_t environment);
/**
 * @brief 登记本次 x86 GUEST 切出的续行并安装其 TEB64 错误值。
 * @param cpu 借给受管 NX 的 GUEST 现场。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽，首次使用时写入。
 * @param host 本次 x86 HOST 的续行现场。
 */
void wow64_call_amd64_context_start_x86(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, CONTEXT *host);
/**
 * @brief 恢复 HOST 的 TEB64 环境并交付随后的 x86 续行。
 * @param environment AMD64 配对环境地址。
 * @param frame32 原 x86 HOST 续行。
 * @param target32 需要合成浮点控制状态时使用的输出缓冲。
 * @return 随后交给 x86 NtContinue 的现场。
 */
const CONTEXT *wow64_call_amd64_context_prepare_x86_resume(gaddr_t environment,
    const CONTEXT *frame32, CONTEXT *target32);
/**
 * @brief 从 PE32 HOST 安装 AMD64 GUEST 现场并沿实际控制流执行。
 * @param cpu GUEST 现场，供切出和 NX 交回。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽。
 * @param host32 兼容模式返回时使用的 x86 HOST 续行存储。
 */
void wow64_call_amd64_context_enter_guest(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, CONTEXT *host32);
/**
 * @brief 在已暂停线程上保存 HOST 现场，按实际模式安装 GUEST 现场和环境。
 * @param thread 已暂停的目标线程句柄。
 * @param views 目标线程的 TEB 保存值。
 * @param environment 目标线程的 AMD64 配对环境槽。
 * @param teb32 目标的真实 TEB32。
 * @param amd64_guest GUEST 现场是否采用 AMD64 模式。
 * @param cpu 目标 Uc 导出的 GUEST CPU 现场。
 * @param debug 顺序为 DR0、DR1、DR2、DR3、DR6、DR7 的 GUEST 调试寄存器。
 * @return 使用 AMD64 系统 CONTEXT 完成 CPU 交接时为真。
 */
bool wow64_call_amd64_context_suspend(HANDLE thread, context_teb_views_t *views,
    gaddr_t *environment, BYTE *teb32, bool amd64_guest,
    const runtime_cpu_state_t *cpu, const uint64_t *debug);
/**
 * @brief 恢复已暂停线程的 HOST 环境及已保存的 AMD64 系统现场。
 * @param thread 已暂停的目标线程句柄。
 * @param environment 该线程的 AMD64 配对环境地址。
 * @param teb 目标的真实 TEB32。
 * @return 已通过 AMD64 系统 CONTEXT 恢复 HOST 时为真。
 */
bool wow64_call_amd64_context_resume(HANDLE thread, gaddr_t environment, BYTE *teb);
/**
 * @brief 按字节组装本线程 GUEST 的 TEB64 读值。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽，首次访问隔离字段时建立。
 * @param offset TEB64 字节偏移。
 * @param size 读取字节数，至多八字节。
 * @return 以低字节在前解码的值。
 */
uint64_t wow64_call_amd64_context_teb_read(context_teb_views_t * views, gaddr_t * environment, unsigned offset, unsigned size);
/**
 * @brief 按字节写入本线程 GUEST 的 TEB64 视图。
 * @param views 当前线程的 TEB 保存值。
 * @param environment AMD64 配对环境槽，首次访问隔离字段时建立。
 * @param offset TEB64 字节偏移。
 * @param size 写入字节数，至多八字节。
 * @param value 低位包含要写入的字节。
 */
void wow64_call_amd64_context_teb_write(context_teb_views_t * views, gaddr_t * environment, unsigned offset, unsigned size, uint64_t value);
/**
 * @brief 释放线程的 AMD64 配对环境及同一分配中的 HOST 现场。
 * @param environment 释放前已结束借用的 AMD64 配对环境地址。
 */
void wow64_call_amd64_context_close(gaddr_t environment);
#endif

#endif
