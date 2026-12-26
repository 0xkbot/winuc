#include "backend/common/common.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/memory/access.h"
#include "backend/runtime/thread.h"


/* These entries encode the physical access width. Their only data inputs
 * are the target and a scalar belonging to the still-live HOST frame. */
/** @brief 登记同一访存操作的四个原生宽度入口。
 * @param name 汇编符号共同前缀，也是入口指针数组名。
 */
#define ACCESS_ENTRIES(name) \
    extern const BYTE name##_1[], name##_2[], name##_4[], name##_8[]; \
    static const BYTE *const name[] = {name##_1, name##_2, name##_4, name##_8}

ACCESS_ENTRIES(context_guest_read);
ACCESS_ENTRIES(context_guest_write);
#if !defined(_WIN64)
ACCESS_ENTRIES(wow64_amd64_guest_read);
ACCESS_ENTRIES(wow64_amd64_guest_write);
#endif
#undef ACCESS_ENTRIES

/** @brief 按当前 GUEST CS 选择原生访存入口并完成环境交接。
 * @param uc 提供当前样本 PC 与寄存器的 Uc。
 * @param address 样本访存目标。
 * @param size 实际访问的字节宽度，使用 1、2、4 或 8。
 * @param write 选择原生写或读入口。
 * @param value 存放待写值或接收读取值的当前 HOST 局部变量。
 */
static void guest_native_scalar_access(uc_engine *uc, gaddr_t address, unsigned size,
    bool write, uint64_t *value)
{
    runtime_host_tls_t *tls = common_thread_tls();
    runtime_cpu_state_t cpu = {0};
    uc_win_cpu_state_get(uc, &cpu);
    cpu.eflags &= ~(0x100u | 0x400u);
    unsigned width = __builtin_ctz(size);
    const BYTE *entry = (write ? context_guest_write : context_guest_read)[width];
#if !defined(_WIN64)
    bool amd64 = (cpu.segment[1].flags & CONTEXT_LONG_CODE) != 0;
    if (amd64)
        entry = (write ? wow64_amd64_guest_write : wow64_amd64_guest_read)[width];
#else
    const bool amd64 = true;
#endif

    if (amd64) {
        cpu.gpr[4] -= sizeof(uint64_t);
        cpu.gpr[1] = address;
        cpu.gpr[2] = (uintptr_t)value;
        cpu.gpr[11] = cpu.pc;
    } else {
        cpu.gpr[4] -= sizeof(uint32_t);
        cpu.gpr[0] = address;
        cpu.gpr[1] = cpu.pc;
        cpu.gpr[2] = (uintptr_t)value;
    }
    cpu.pc = (uintptr_t)entry;
    context_switch(&tls->record, &cpu);
}

/** @brief 准备读值缓冲区，在原 GUEST 现场触发一次真实读取。
 * @param uc 提供原样本指令的逻辑现场。
 * @param address 样本访问的真实地址。
 * @param size 原读取的字节宽度。
 * @return 真实读取正常完成后交回的值。
 */
uint64_t memory_access_guest_read(uc_engine *uc, gaddr_t address, unsigned size)
{
    uint64_t value = 0;
    guest_native_scalar_access(uc, address, size, false, &value);
    return value;
}

/** @brief 在原 GUEST 现场触发一次真实存储。
 * @param uc 提供原样本指令的逻辑现场。
 * @param address 样本访问的真实地址。
 * @param size 原写入的字节宽度。
 * @param value 低 size 字节为本次写入值。
 */
void memory_access_guest_write(uc_engine *uc, gaddr_t address, unsigned size, uint64_t value)
{
    guest_native_scalar_access(uc, address, size, true, &value);
}
