#include "backend/common/common.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/memory/atomic.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/thread.h"
#include "backend/runtime/wow64/memory/memory.h"

/**
 * @brief 进入已安装 GUEST 的真实 ABI 调用帧并调用原子访存辅助函数。
 * @param arguments 存活 HOST 帧中的五个参数字，供 GUEST 真实 ABI 消费。
 * @param origin_pc 原 GUEST PC，作为真实帧的异常展开返回地址。
 */
__declspec(noreturn) void __fastcall context_atomic_call(const uintptr_t * arguments, uintptr_t origin_pc);
extern const uint8_t context_atomic_cas_1[], context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[], context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#endif

/** @brief 按真实地址与宽度选择本机 CAS 入口或 PE32 的 AMD64 入口。
 * @param address 原访存目标。
 * @param size 本次比较交换的字节宽度。
 * @param compare 期望旧值。
 * @param value 比较成功时写入的新值。
 * @param observed 接收实际比较到的旧值。
 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
#if !defined(_WIN64)
    if (size == 16 || memory_range_exceeds_pe32(address, size)) {
        wow64_call_amd64_atomic_cmpxchg(address, size, compare, value, observed);
        return;
    }
#endif
    const uint8_t * target = NULL;
    switch (size) {
    case 1: target = context_atomic_cas_1; break;
    case 2: target = context_atomic_cas_2; break;
    case 4: target = context_atomic_cas_4; break;
    case 8: target = context_atomic_cas_8; break;
#if defined(_WIN64)
    case 16: target = context_atomic_cas_16; break;
#endif
    }
    void (*operation)(uintptr_t, const runtime_atomic_value_t *,
        const runtime_atomic_value_t *, runtime_atomic_value_t *) = (void *)target;
    operation((uintptr_t)address, compare, value, observed);
}

/** @brief 在已安装的 GUEST 调用帧执行 CAS，正常完成后直接交回原 HOST。
 * @param address 本次帧对应 ABI 可表达的真实地址。
 * @param size 本次比较交换的字节宽度。
 * @param compare 借用的期望旧值缓冲区。
 * @param value 借用的替换值缓冲区。
 * @param observed 承接观察到的旧值的缓冲区。
 */
__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_atomic_cmpxchg_direct(address, size, compare, value, observed);
    runtime_host_tls_t * tls = common_thread_tls();
    context_switch(&tls->record, NULL);
    __builtin_unreachable();
}

/** @brief 准备与实际 GUEST CS 对应的原子访存帧，并沿环境交接执行实际 CAS。
 * @param address 样本原访问地址。
 * @param size 原 CAS 的字节宽度。
 * @param compare 安装到真实调用参数中的期望旧值。
 * @param value 安装到真实调用参数中的替换值。
 * @param observed 正常往返的旧值输出。
 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    runtime_host_tls_t * tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(tls->record.uc, &cpu);
    cpu.eflags &= ~(0x100u | 0x400u);
#if !defined(_WIN64)
    if (cpu.segment[1].flags & CONTEXT_LONG_CODE) {
        cpu.gpr[4] -= sizeof(uint64_t);
        cpu.gpr[1] = address;
        cpu.gpr[2] = size;
        cpu.gpr[8] = (uintptr_t)compare;
        cpu.gpr[9] = (uintptr_t)value;
        cpu.gpr[10] = (uintptr_t)observed;
        cpu.gpr[11] = cpu.pc;
        cpu.pc = (uintptr_t)wow64_amd64_guest_cmpxchg;
        context_switch(&tls->record, &cpu);
        return;
    }
#endif
    uintptr_t arguments[] = {(uintptr_t)address, size, (uintptr_t)compare,
        (uintptr_t)value, (uintptr_t)observed};
    cpu.gpr[4] -= sizeof(uintptr_t);
    cpu.gpr[1] = (uintptr_t)arguments;
    cpu.gpr[2] = cpu.pc;
    cpu.pc = (uintptr_t)context_atomic_call;
    context_switch(&tls->record, &cpu);
}
