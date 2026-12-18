/* syscall：服务号表、门帧与 ABI 适配。契约见 docs/design/runtime/syscall.md。门种类枚举归 runtime.h，门返回桩归 context_x64.asm / context_x86.asm。 */
#ifndef UC_WIN_SYSCALL_H
#define UC_WIN_SYSCALL_H

#include "backend/common/common.h"
/* Unicorn 公开头的 platform.h 定义未使用的 static 函数；只对第三方头屏蔽该告警。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "runtime.h"
#pragma clang diagnostic pop

/* 参数视图只借用原始门参数区；在GUEST真实调用帧直接读取。
 * slot为机器字槽，x86按值64位参数占两槽；不观察/预检指针内容。 */
typedef const uintptr_t *syscall_args_t;
#define SYSCALL_STACK_ARG(args, type, slot) \
    (*(type const *)((const BYTE *)(args) + (slot) * sizeof(uintptr_t)))
#if defined(_WIN64)
#define SYSCALL_PARAMETERS uintptr_t syscall_a0, uintptr_t syscall_a1, \
    uintptr_t syscall_a2, uintptr_t syscall_a3, syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) ((type)(uintptr_t)( \
    (index) == 0 ? syscall_a0 : (index) == 1 ? syscall_a1 : \
    (index) == 2 ? syscall_a2 : (index) == 3 ? syscall_a3 : \
    SYSCALL_STACK_ARG(syscall_args, uintptr_t, (index) - 4)))
#else
#define SYSCALL_PARAMETERS syscall_args_t syscall_args
#define SYSCALL_ARG(type, index) SYSCALL_STACK_ARG(syscall_args, type, index)
#endif

/* 后端初始化：API索引及两种ABI绑定完成后，guest执行前单线程调用一次。 */
void syscall_init(void);
struct runtime_instance;
/* 实例关闭已经完成真实在途收尾后，释放其原生系统门代码。 */
void syscall_close(struct runtime_instance *owner);
/* CPU已停、HOST本线程、无项目锁/VEH；返回只读binding或NULL。
 * 日志arguments始终为原参数区；AMD64无handler保持原SP和门寄存器进入系统门，
 * 返回代码归owner。x86无handler直接借用原参数区进入WoW64门；未收录同样交系统处理。
 * handler/x86适配仅构造各自必要控制帧，失败沿原边界处理。 */
const struct api_binding *syscall_prepare(struct runtime_instance *owner, runtime_cpu_state_t *context,
    gaddr_t continuation, runtime_syscall_gate_t gate, gaddr_t *arguments);

/* HOST原指令交接，仅生成原门指令及实际续行，不读取/解释参数或选择handler。
 * 返回owner持有的可执行落点；本次交接帧负责精确的原生PC到guest PC映射。 */
gaddr_t syscall_instruction(struct runtime_instance *owner, const runtime_cpu_state_t *context,
    gaddr_t continuation, runtime_syscall_gate_t gate);

/* GUEST门返回桩，按实际门帧恢复原SP、续行及ABI寄存器；不由C调用。 */
void syscall_handler_return(void);


#endif
