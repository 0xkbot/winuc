#ifndef WINUC_EXCEPTION_H
#define WINUC_EXCEPTION_H
#include "backend/runtime/context/state.h"

typedef enum runtime_exception_cause {
    RUNTIME_EXCEPTION_ARCHITECTURAL, /* 普通架构事件；转换结合 vector 与实际 CPU 解释。 */
    RUNTIME_EXCEPTION_DIVIDE_OVERFLOW, /* 除法 helper 确认的非零商溢出，区别于除零。 */
    RUNTIME_EXCEPTION_PRIVILEGED, /* CPL/IOPL 拒绝处写入，转换为实际特权故障。 */
} runtime_exception_cause_t;

/* 供 HOST 转换成本次 Windows 异常的 CPU 事件事实。 */
typedef struct runtime_exception_facts {
    uint64_t pc, next_pc; /* 故障指令或已提交 trap 的 PC，以及软件中断的续行 PC。 */
    int32_t vector; /* 原架构异常或中断号。 */
    bool software_interrupt; /* 软件 INT 事件使用对应的续行和分派语义。 */
    runtime_exception_cause_t cause; /* 指令生产点确认的原因，区分同一 vector 的不同异常。 */
    uint32_t simd_cause; /* 本次操作的未屏蔽 SIMD 异常位。 */
} runtime_exception_facts_t;

/** @brief 在样本执行前登记应用程序未处理异常过滤器，并保留系统返回的原过滤器供回调转交。 */
void runtime_exception_init(void);
/**
 * @brief 根据 GUEST 的实际逻辑模式把仿真 CPU 故障转换为系统记录，并将分派用 PC 提交到同一 Uc。
 * 本线程在 HOST 的 VEH 外无项目锁调用。
 * @param uc 持有发生故障的 GUEST 逻辑 CPU 的 Uc。
 * @param fault 本次指令故障事实，只读借用到返回。
 * @param[in,out] cpu 本次交接已导出的故障现场，接收系统分派的 PC。
 * @param[out] exception 接收供系统异常投递使用的记录。
 * @return NtRaiseException 的 FirstChance 标志，普通故障为 true，fast-fail 为 false。
 */
bool runtime_exception_convert(uc_engine *uc, const runtime_exception_facts_t *fault,
    runtime_cpu_state_t *cpu, EXCEPTION_RECORD64 *exception);
/**
 * @brief 经唯一上下文切换在实际 GUEST 模式投递本次仿真故障，然后沿原 HOST 续行交回。
 * 当前 HOST 在 VEH 外且无项目锁时调用。
 * @param[in,out] cpu 故障 CPU 现场。PE32 路径将实际交回的有效组写回此处。
 * @param fault 借用的本次 Windows 异常记录。
 * @param first 交给 NtRaiseException 的 FirstChance 标志。
 */
void runtime_exception_deliver(runtime_cpu_state_t *cpu, const EXCEPTION_RECORD64 *fault, bool first);
/**
 * @brief 在 HOST 已导入交回现场后，同步输出本线程的系统未处理异常通知。
 * @param record 本次系统未处理异常记录，借用到返回。
 */
void runtime_exception_log_unhandled(const EXCEPTION_RECORD64 * record);

#endif
