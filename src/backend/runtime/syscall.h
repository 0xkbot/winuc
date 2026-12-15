/* syscall：服务号表、门帧与 ABI 适配。契约见 docs/syscall.md。门种类枚举归 runtime.h，门返回桩归 context_x64.asm / context_x86.asm。 */
#ifndef UC_WIN_SYSCALL_H
#define UC_WIN_SYSCALL_H

#include "backend/common.h"
/* Unicorn 公开头的 platform.h 定义未使用的 static 函数；只对第三方头屏蔽该告警。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop

/* 后端初始化第 8 步、guest 执行前单线程调用一次：从已映射的 ntdll 导出表建立服务号表。 */
void syscall_init(void);

/* 本承载线程、无项目锁；context 为本次交接现场（env 已由 Uc CPU 导出），gate / continuation 来自本次退出。
 * 以 EAX 查服务号表，按门种类在 guest 栈建立门帧（common_copy_to_guest_required直接写入、不改权，实际失败经致命路径终止），
 * 并把 context 改为门调用帧：收录时 SP 为门调用帧入口、RCX 取 R10（x64），返回 NT 目标地址，PC 由调用方设置；
 * 未收录时 PC 为门返回桩、SP 为门返回桩入口、返回值寄存器为 STATUS_INVALID_SYSTEM_SERVICE，返回 0。 */
gaddr_t syscall_adapt(runtime_cpu_state_t *context, gaddr_t continuation, runtime_syscall_gate_t gate);

/* 门返回桩入口（context_x64.asm / context_x86.asm）：在 GUEST 使用样本栈，读取本次门帧恢复原 SP、续行 PC 与 ABI 寄存器。
 * 只作为门帧中的返回地址或未收录服务号的安装 PC，不由 C 调用。 */
void syscall_gate_return(void);

#endif
