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

#endif
