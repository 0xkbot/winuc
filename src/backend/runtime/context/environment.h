#ifndef WINUC_CONTEXT_ENVIRONMENT_H
#define WINUC_CONTEXT_ENVIRONMENT_H
#include "backend/runtime/context/state.h"

/* 单端上下文切换所需的 TEB 保存值。 */
typedef struct context_teb_values {
    gaddr_t stack_base, stack_limit, deallocation_stack; /* 借用的栈上界、栈下界和 TEB 栈分配基址。 */
    uint32_t guaranteed_stack, last_error, last_status; /* TEB 中三个 ULONG 字段的原值。 */
} context_teb_values_t;

typedef struct context_teb_views {
    context_teb_values_t host, guest; /* 承载 ABI 的两端 TEB 保存值。 */
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    gaddr_t host_exception_list, guest_exception_list; /* 两端真实 x86 SEH 链首。 */
    context_teb_values_t host_teb64, guest_teb64; /* WoW64 的两端 TEB64 保存值。 */
#endif
} context_teb_views_t;

/* GUEST 仿真读取静态 TLS 时使用的寻址视图。 */
typedef struct runtime_tls_view {
    void *allocation; /* 线程自有的固定数组，槽 0 与样本索引借用同一个系统块。 */
    gaddr_t root; /* 仿真 TEB 改道使用的 TLS 根值。 */
    bool root_written; /* 样本显式写过 root，包含写入零。 */
} runtime_tls_view_t;

/* 同一真实线程的 HOST/GUEST 配对环境。 */
typedef struct context_thread_env {
    context_teb_views_t views;
    runtime_tls_view_t guest_tls;
#if !defined(_WIN64)
    gaddr_t wow64; /* WoW64 AMD64 配对环境的地址。 */
#endif
    void * host_allocation; /* HOST 系统现场的分配基址，解除配对时释放。 */
    CONTEXT * host_context; /* 借用上方分配内的唯一 HOST 现场，恢复后清除 ContextFlags。 */
    runtime_cpu_state_t nx_cpu; /* 本次交回 HOST 的 GUEST CPU 数值。 */
    DWORD nx_flags; /* 本次 NX 输入所提供的有效现场组。 */
} context_thread_env_t;
/* 线程接入的本次来源，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* 公开构造，当前实际环境属 HOST。 */
    CONTEXT_ENV_ORIGIN_GUEST,  /* 首个受管 NX，当前实际环境属 GUEST。 */
} context_env_origin_t;

/**
 * @brief 在已发布的后端模块静态 TLS 中建立当前线程配对，并保存来源端继续执行所需的环境。
 * 当前真实线程只有在 HOST 定位槽尚未建立时调用，位于 VEH 外且无项目锁。
 * 通过 thread 发布真实身份，并为两端交接取得唯一 HOST 现场存储。已有 NX 数据仍在同一个 TLS 块。
 * @param origin 本次实际环境的归属，HOST 公开构造或 GUEST 首次受管 NX。
 */
void context_env_open(context_env_origin_t origin);
/**
 * @brief 在本线程资源消费者结束后解除配对，释放唯一 HOST 现场存储并清除定位槽。
 * 由 runtime_thread_detach 在 VEH 外且无项目锁时调用。thread 摘除记录并关闭身份句柄。后端静态 TLS 及系统表由 Windows 最终回收。
 */
void context_env_close(void);

#endif
