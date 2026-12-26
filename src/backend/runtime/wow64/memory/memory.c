#include <string.h>
#include <intrin.h>
#include "backend/runtime/memory/atomic.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/memory/uc_memory.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/memory/region.h"
#include "backend/runtime/wow64/ntdll.h"

/**
 * @brief 调用 AMD64 NtQueryVirtualMemory 并将结果交付给 PE32 输出布局。
 * @param address 真实查询地址。
 * @param information 成功时接收页属性及完整 64 位范围。
 * @return 实际系统查询状态。
 */
NTSTATUS wow64_amd64_memory_query(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information)
{
    MEMORY_BASIC_INFORMATION result = {0};
    NTSTATUS status = wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)address,
        0, &result, sizeof(result), NULL);
    if (status >= 0) {
        *information = (MEMORY_BASIC_INFORMATION64){
            .BaseAddress = (uintptr_t)result.BaseAddress,
            .AllocationBase = (uintptr_t)result.AllocationBase,
            .AllocationProtect = result.AllocationProtect,
            .RegionSize = result.RegionSize,
            .State = result.State, .Protect = result.Protect, .Type = result.Type,
        };
    }
    return status;
}

/**
 * @brief 在 AMD64 一次取得系统页面视图和高表连续属性。
 * @param address 高地址查询起址。
 * @param information 成功时接收系统页面信息。
 * @param size 接收从起址开始的属性连续字节数。
 * @param managed 接收是否命中高表。
 * @param current_x 接收当前执行属性，未命中时为 REGION_EXECUTE_NONE。
 * @return 实际系统查询状态。
 */
NTSTATUS wow64_amd64_memory_query_segment(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information,
    uint64_t * size, bool * managed, region_execute_t * current_x)
{
    NTSTATUS status = wow64_amd64_memory_query(address, information);
    if (status >= 0) {
        uint64_t length = information->RegionSize - (address - information->BaseAddress);
        *size = wow64_amd64_region_access_segment(address, length, managed, current_x);
    }
    return status;
}

/**
 * @brief 通过 AMD64 NtAllocateVirtualMemory 分配当前进程真实内存。
 * @param base 输入请求地址，成功后接收完整实际基址。
 * @param size 输入请求字节数并供系统原位写回实际长度。
 * @param type MEM_* 分配标志。
 * @param protection 请求的 PAGE_* 保护。
 * @return 系统分配状态。
 */
NTSTATUS wow64_amd64_memory_allocate(gaddr_t * base, uint64_t * size, DWORD type, DWORD protection)
{
    PVOID allocation = (void *)*base;
    NTSTATUS status = wow64_amd64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        size, type, protection);
    if (status >= 0) *base = (uintptr_t)allocation;
    return status;
}

/**
 * @brief 通过 AMD64 NtProtectVirtualMemory 修改真实区域保护。
 * @param base 输入请求地址，成功后接收实际基址。
 * @param size 输入请求字节数并供系统写回实际长度。
 * @param protection 新的 PAGE_* 保护。
 * @param old 接收旧的页面保护。
 * @return 系统改权状态。
 */
NTSTATUS wow64_amd64_memory_protect(gaddr_t * base, uint64_t * size, DWORD protection, DWORD * old)
{
    PVOID allocation = (void *)*base;
    NTSTATUS status = wow64_amd64_nt_protect_vm(WOW64_CURRENT_PROCESS, &allocation, size,
        protection, old);
    if (status >= 0) *base = (uintptr_t)allocation;
    return status;
}

/**
 * @brief 通过 AMD64 NtFreeVirtualMemory 撤销提交或释放真实内存。
 * @param base 输入请求地址，成功后接收实际基址。
 * @param size 交给系统的区间长度，单位为字节。
 * @param type 系统 MEM_* 释放方式。
 * @return 系统释放状态。
 */
NTSTATUS wow64_amd64_memory_free(gaddr_t * base, uint64_t * size, DWORD type)
{
    PVOID allocation = (void *)*base;
    NTSTATUS status = wow64_amd64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, size, type);
    if (status >= 0) *base = (uintptr_t)allocation;
    return status;
}

/**
 * @brief 在 AMD64 HOST 请求系统刷新当前进程的指令缓存。
 * @param address 刷新范围起址。
 * @param size 刷新字节数。
 * @return 实际系统刷新状态。
 */
NTSTATUS wow64_amd64_memory_flush_instruction_cache(gaddr_t address, uint64_t size)
{
    return wow64_amd64_nt_flush_icache(WOW64_CURRENT_PROCESS, (void *)address, size);
}

/**
 * @brief 用 AMD64 原生指针从真实地址读取字节。
 * @param address 读取起址。
 * @param bytes 接收读取结果。
 * @param size 复制字节数。
 */
void wow64_amd64_memory_read(gaddr_t address, void * bytes, uint64_t size)
{
    memcpy(bytes, (const void *)address, size);
}

/**
 * @brief 用 AMD64 原生指针向真实地址写入字节。
 * @param address 写入起址。
 * @param bytes 待写字节的来源。
 * @param size 复制字节数。
 */
void wow64_amd64_memory_write(gaddr_t address, const void * bytes, uint64_t size)
{
    memcpy((void *)address, bytes, size);
}

/**
 * @brief 在 AMD64 SEH 帧内执行复制并在帧退出时恢复临时保护。
 * @param address 实际访问起址。
 * @param bytes 读取的目标缓冲或写入的来源缓冲。
 * @param size 复制字节数。
 * @param write 为真时写入地址，否则从地址读出。
 * @param temporary 临时保护，零表示沿现有保护复制。
 * @return 完成、复制期间发生异常或改权失败而尚未开始。
 */
memory_copy_result_t wow64_amd64_memory_copy(gaddr_t address, void * bytes, uint64_t size,
    bool write, DWORD temporary)
{
    gaddr_t protection_base = address;
    uint64_t protection_size = size;
    DWORD old = 0;
    if (temporary && wow64_amd64_memory_protect(&protection_base, &protection_size,
        temporary, &old) < 0) return MEMORY_COPY_UNAVAILABLE;

    memory_copy_result_t result = MEMORY_COPY_FAULT;
    __try {
        __try {
            if (write) memcpy((void *)address, bytes, size);
            else memcpy(bytes, (const void *)address, size);
            result = MEMORY_COPY_COMPLETE;
        } __except(EXCEPTION_EXECUTE_HANDLER) {
            result = MEMORY_COPY_FAULT;
        }
    } __finally {
        if (temporary) {
            DWORD ignored = 0;
            NTSTATUS status = wow64_amd64_memory_protect(&protection_base,
                &protection_size, old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0), &ignored);
            if (status < 0) wow64_amd64_failure_status("NtProtectVirtualMemory(mem restore)", status);
        }
    }
    return result;
}

/**
 * @brief 在真实 AMD64 地址以给定宽度执行一次原子比较交换。
 * @param address 原子对象的实际地址。
 * @param size 支持的字节宽度为 1、2、4、8、16。
 * @param compare 期望的旧值。
 * @param value 比较相等时写入的新值。
 * @param observed 接收原子操作读到的旧值。
 */
void wow64_amd64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed)
{
    *observed = (runtime_atomic_value_t){0};
    switch (size) {
    case 1:
        observed->lo = (uint8_t)_InterlockedCompareExchange8((char *)address,
            (char)value->lo, (char)compare->lo);
        return;
    case 2:
        observed->lo = (uint16_t)_InterlockedCompareExchange16((short *)address,
            (short)value->lo, (short)compare->lo);
        return;
    case 4:
        observed->lo = (uint32_t)_InterlockedCompareExchange((long *)address,
            (long)value->lo, (long)compare->lo);
        return;
    case 8:
        observed->lo = _InterlockedCompareExchange64((long long *)address,
            (long long)value->lo, (long long)compare->lo);
        return;
    case 16: {
        uint64_t lo = compare->lo, hi = compare->hi;
        __asm__ volatile ("lock cmpxchg16b %0"
            : "+m"(*(volatile runtime_atomic_value_t *)address), "+a"(lo), "+d"(hi)
            : "b"(value->lo), "c"(value->hi) : "cc", "memory");
        *observed = (runtime_atomic_value_t){lo, hi};
        return;
    }
    }
    __builtin_unreachable();
}
