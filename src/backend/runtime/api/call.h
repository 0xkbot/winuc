#ifndef WINUC_API_CALL_H
#define WINUC_API_CALL_H
#include "backend/runtime/context/state.h"

typedef struct call_state call_state_t;
/* 本线程 HOST 持有的待返回日志记录栈。 */
struct call_state {
    struct call_pending * pending; /* 由 call_close 归还的私有数组。 */
    uint64_t pending_count, pending_capacity; /* 分别为有效记录数和已分配槽数。 */
};
/** @brief 按实际调用 ABI 和目标地址建立普通调用观察并选择入口。
 * @param state 本线程待返回调用日志栈。
 * @param uc 提供入口时的逻辑 CPU 及模式。
 * @param cpu 待交接的 GUEST 现场，命中干预时更新目标 PC。
 * @note 本线程 HOST、非 VEH、无项目锁。参数仅借用至本调用返回。
 */
void call_prepare_ordinary(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu);
/** @brief 按实际指令门选取监控和原生续行入口。
 * @param state 普通调用共用的本线程待返回日志栈。
 * @param uc 提供真实指令门、原续行及入口逻辑 CPU。
 * @param cpu 待交接现场，接收所选 PC。进入 AMD64 handler 时在 RCX 交付原 SYSCALL 续行。
 * @note 由 HOST 在 Uc 因指令退出后调用。
 */
void call_prepare_syscall(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu);
/** @brief 按实际返回 PC 消费待返回日志并输出调用结果。
 * @param state 本线程待返回记录及其所有权。
 * @param cpu 已导入 Uc 的实际返回现场，提供 PC 和逻辑寄存器。
 * @note HOST、非 VEH、无项目锁。未匹配返回 PC 时保留全部记录，命中时同步日志 IO 可阻塞。
 */
void call_return(call_state_t *state, const runtime_cpu_state_t *cpu);
/** @brief 释放本线程待返回日志的自有分配。
 * @param state 关闭时清零的线程调用状态。
 * @note Uc 关闭或线程退出且本线程已结束记录读写时调用。非 VEH、无项目锁。
 */
void call_close(call_state_t * state);

/** @brief 生成日志中带 L 前缀和引号的 UTF-8 字符串表示。
 * @param source 调用方保证可读的 UTF-16 字符串首址。
 * @param count 要格式化的 UTF-16 代码单元数，不包含隐式终止符。
 * @return NUL 结尾文本，调用方用 common_free 释放。
 */
char * call_format_wide(const wchar_t *source, uint64_t count);

#endif
