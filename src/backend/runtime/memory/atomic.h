#ifndef WINUC_MEMORY_ATOMIC_H
#define WINUC_MEMORY_ATOMIC_H
#include <stdint.h>

typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* CAS的compare/new输入或observed输出；16字节用lo/hi，小宽度只用lo。 */
} runtime_atomic_value_t;
/** @brief 在 HOST 用处理器原子指令执行一次比较交换。
 * @param address 实际目标地址。
 * @param size 本次访问的字节宽度。
 * @param compare 期望旧值。
 * @param value 匹配时写入的新值。
 * @param observed 接收实际观察到的旧值。
 * @note 由 cputlb 在本承载线程调用，无项目锁、分配或等待，且不在 VEH 中。实际 TLB 语义提供 R/W 和对齐条件。
 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value, runtime_atomic_value_t * observed);
/** @brief 以 GUEST 的真实处理器现场执行一次比较交换。
 * @param address 实际目标地址。
 * @param size 本次访问的字节宽度。
 * @param compare 期望旧值。
 * @param value 匹配时写入的新值。
 * @param observed 正常交回时接收观察到的旧值。
 * @note 操作数借用至本线程实际往返结束。由 observed 与 compare 判断是否匹配，原生异常交 Windows。
 */
void runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);

/** @brief 在已安装的 GUEST 现场执行实际比较交换。
 * @param address 本次 GUEST 模式可寻址的目标。
 * @param size 访问的字节宽度。
 * @param compare 期望旧值。
 * @param value 匹配时写入的新值。
 * @param observed 正常路径写入真实旧值的缓冲区。
 * @note 正常完成后由 context_switch 恢复原 HOST 续行，原生异常交 Windows。
 */
__declspec(noreturn) void runtime_atomic_guest(uintptr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);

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

#endif
