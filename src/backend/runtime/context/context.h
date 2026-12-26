#ifndef WINUC_CONTEXT_H
#define WINUC_CONTEXT_H
#include "backend/runtime/context/state.h"

/**
 * @brief 把本 ABI 的后端 VEH 恢复到系统处理链首。
 * 真实 API 成功登记 First 非零的 VEH 后调用，位于 VEH 外且无调用方锁。系统 Add/Remove 失败在释放叶锁后沿 common 终止。
 */
void context_veh_rehead(void);

struct context_teb_views;
typedef struct context_thread_env context_thread_env_t;
typedef struct runtime_thread_record runtime_thread_record_t;

/** @brief 在样本执行前由 HOST 确定系统现场布局并登记本 ABI 的 VEH。 */
void context_init(void);
#if !defined(_WIN64)
/** @brief 发布 PE32 模块的线程现场偏移并初始化 WoW64 AMD64 侧，取得配套代码段描述符。 */
void context_wow64_init(void);
#endif

/**
 * @brief 把已有 NX 输入的实际有效组并入同一 Uc 的 GUEST 逻辑 CPU，然后消费该输入。
 * @param uc 接收现场的线程唯一 Uc。
 * @param[in,out] env 持有本次 NX 数据与有效组的线程配对环境。
 * @param[in,out] cpu 调用帧已取得的 Uc 现场，接收此次实际有效组。
 */
void context_guest_import_nx(uc_engine *uc, context_thread_env_t *env, runtime_cpu_state_t *cpu);

/**
 * @brief 在当前线程或已暂停线程上交接 HOST/GUEST 的 CPU、栈和环境。
 * 当前 HOST 切出后由原 HOST 续行返回。当前 GUEST 交回使用 NtContinue。
 * 已暂停目标使用系统现场接口安装，返回时仍保持挂起。调用方维持目标同步与有效期。无项目锁、非 VEH。
 * @param thread 目标线程的已配对记录。
 * @param[in,out] guest_cpu GUEST 目标现场，PE32 当前线程返回时接收实际交回的有效组。NULL 选择已准备的 HOST 续行。
 */
void context_switch(runtime_thread_record_t *thread, runtime_cpu_state_t *guest_cpu);
/**
 * @brief 从当前 HOST 帧进入本 ABI 的 GUEST，沿原 HOST 续行恢复。
 * 当前调用位于 VEH 外且无项目锁。
 * @param[in,out] guest_cpu PE32 往返使用的 GUEST 数值现场，并接收 NX 的有效组。
 * @param target 当前调用帧持有的目标 GUEST CONTEXT。
 */
void context_run_guest(runtime_cpu_state_t *guest_cpu, CONTEXT *target);
#if !defined(_WIN64)
/**
 * @brief 定位 WoW64 原生交接当前借用的 GUEST CPU 现场。
 * @param env 目标线程的配对环境。
 * @return 当前借用的现场，原生交接未建立或没有借用现场时返回 NULL。
 */
runtime_cpu_state_t * context_wow64_cpu(const context_thread_env_t * env);
/**
 * @brief 在原 HOST 帧恢复后消费待处理的 x86 NX 组。原 GS 仍代表同一 AMD64 TEB 时保留其基址。
 * @param[in,out] env 交付 NX 数据和有效组，并在消费后清除组标志。
 * @param[in,out] cpu 原 HOST 帧持有的 GUEST 数值现场，接收实际有效组。
 */
void context_resume_x86_nx(context_thread_env_t * env, runtime_cpu_state_t * cpu);
/**
 * @brief 把 x86 系统 CONTEXT 的有效组并入混合位数 GUEST 现场，原 GS 仍指向同一 AMD64 TEB 时保留其基址。
 * @param[in,out] cpu 待更新的 GUEST 数值现场。
 * @param source 系统交付的 x86 CONTEXT。
 * @param flags 实际有效寄存器组。
 * @param xstate 系统交付的扩展状态有效组掩码。
 */
void context_read_wow64_x86(runtime_cpu_state_t * cpu, const CONTEXT * source, DWORD flags, uint64_t xstate);
/**
 * @brief 在 AMD64 首次接入的跨 ABI 路径上准备线程资源。
 * @return 借用的配对环境 TEB 视图，随该线程配对存活。
 */
struct context_teb_views *context_wow64_first_thread_open(void);
#endif
/** @brief 从系统 NX 恢复的本 ABI 汇编落点，按已有 HOST 续行或首次接入交回执行。 */
void context_landing(void);
/** @brief 在 VEH 外准备首次受管 NX 的独立 HOST 栈及续行，再把执行切换到 runtime_thread_entry。 */
__declspec(noreturn) void context_first_landing(void);
/**
 * @brief 向 Windows 登记本 ABI 的后端 VEH 链首并保存登记句柄。
 * @return 系统登记成功为 true。失败沿 Windows 错误值交调用方。
 */
bool context_veh_register(void);

/**
 * @brief 由 Windows 安装系统 CONTEXT 并在其中指定的地址继续当前真实线程。
 * @param context 待安装的系统现场。
 * @param alert 是否交给系统处理当前线程的 alert 状态。
 * @return 系统拒绝续行时的 NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI NtContinue(CONTEXT * context, BOOLEAN alert);

#endif
