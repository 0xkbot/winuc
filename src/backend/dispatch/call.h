/* 调用准备和返回日志；状态归 dispatch，runtime 只持有实际执行范围。 */
#ifndef UC_WIN_CALL_H
#define UC_WIN_CALL_H
#include "backend/common.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop

typedef struct call_state call_state_t;
typedef struct call_scope { _Alignas(8) uint64_t state_address; uint64_t base; } call_scope_t;
typedef struct call_return {
    gaddr_t pc, sp;
    uint64_t integer;
    uint64_t floating; /* XMM0 low 64 bits. */
    BYTE x87[10]; /* FXSAVE logical ST0; x86 ABI consumes this field. */
    bool code64; /* Actual return context; compare pending stacks only within its ABI. */
} call_return_t;
/* 实例取得；参数日志关闭时返回 NULL。实例关闭时由所有者销毁。 */
call_state_t *call_state_create(void);
void call_state_destroy(call_state_t *state);
/* 实际执行帧：同实例嵌套取当前计数，进入其它实例或最外层调用取零。 */
call_scope_t call_scope_begin(call_state_t *state, bool nested);
/* Current thread; discard this scope only after real terminal unwind completion. */
void call_scope_discard(call_scope_t *scope);
void call_init(void);
void call_forget(gaddr_t base, size_t size);
/* CPU 已停、当前线程、无项目锁/VEH；修改本次安装输入，不执行 Windows。 */
void call_prepare(call_scope_t *scope, runtime_cpu_state_t *context, gaddr_t target);
void call_prepare_syscall(call_scope_t *scope, runtime_cpu_state_t *context, gaddr_t continuation,
                          runtime_syscall_gate_t gate);
/* 只读实际返回值、PC/SP；只消费 scope 范围，不读取 runtime 布局或 Uc。 */
void call_return(call_scope_t *scope, const call_return_t *result);
/* 本线程、无项目锁、非 VEH。借用 count 个 UTF-16 代码单元，返回带引号的 UTF-8 文本。
 * 调用方用 common_free 释放，分配失败沿 common 致命路径处理。 */
char *call_format_wide(const wchar_t *text, size_t count);
/* 标记当前实际帧栈顶结果已报告，随后经 trace_vlog 写干预行。 */
void call_log_result(const char *format, ...);
/* AMD64 ABI, current real native frame; reads the current shared pending root
 * at report time. No locks/VEH; format and arguments are borrowed until return. */
void call_log_result64(const char *format, ...);
#endif
