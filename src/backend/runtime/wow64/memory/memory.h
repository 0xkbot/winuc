#ifndef WINUC_WOW64_MEMORY_H
#define WINUC_WOW64_MEMORY_H
#include "backend/common/common.h"
#include "backend/runtime/memory/atomic.h"
#include "backend/runtime/memory/uc_memory.h"

#if !defined(_WIN64)
/* PE32 HOST calls on its existing stack. The AMD64 functions borrow outputs
 * only for this call; VM operations report the actual NT status. */
/**
 * @brief 从 AMD64 HOST 查询本进程真实页面。
 * @param address 查询所在的真实地址。
 * @param information 成功时接收 MEMORY_BASIC_INFORMATION64。
 * @return 系统查询状态。
 */
NTSTATUS wow64_call_amd64_memory_query(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information);
/**
 * @brief 查询系统页面并取得起址处权限连续的高表视图。
 * @param address 高地址区间的查询起址。
 * @param information 成功时接收系统页面信息。
 * @param size 接收受该系统区间限制的连续字节数。
 * @param managed 接收起址是否归受管 region。
 * @param current_x 接收当前执行属性，未命中时为 REGION_EXECUTE_NONE。
 * @return 系统查询状态。
 */
NTSTATUS wow64_call_amd64_memory_query_segment(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information,
    uint64_t * size, bool * managed, region_execute_t * current_x);
/**
 * @brief 从 AMD64 HOST 在本进程申请真实虚拟内存。
 * @param base 输入请求地址，成功后交付实际基址。
 * @param size 输入请求字节数并交付系统处理后的长度。
 * @param type 系统 MEM_* 分配标志。
 * @param protection 请求的 PAGE_* 保护。
 * @return 系统分配状态。
 */
NTSTATUS wow64_call_amd64_memory_allocate(gaddr_t * base, uint64_t * size, DWORD type, DWORD protection);
/**
 * @brief 从 AMD64 HOST 修改本进程真实页面保护。
 * @param base 输入范围起址并交付系统对齐后的基址。
 * @param size 输入范围字节数并交付系统对齐后的长度。
 * @param protection 新的 PAGE_* 保护。
 * @param old 接收原保护。
 * @return 系统改权状态。
 */
NTSTATUS wow64_call_amd64_memory_protect(gaddr_t * base, uint64_t * size, DWORD protection, DWORD * old);
/**
 * @brief 从 AMD64 HOST 在本进程撤销提交或释放虚拟内存。
 * @param base 输入范围起址，成功时接收系统处理后的基址。
 * @param size 交给系统的范围字节数，完整释放时按 MEM_RELEASE 约定。
 * @param type 系统 MEM_* 释放方式。
 * @return 系统释放状态。
 */
NTSTATUS wow64_call_amd64_memory_free(gaddr_t * base, uint64_t * size, DWORD type);
/**
 * @brief 向 Windows 请求刷新本进程指令缓存。
 * @param address 刷新起址，零按系统约定。
 * @param size 刷新字节数。
 * @return 系统刷新状态。
 */
NTSTATUS wow64_call_amd64_memory_flush_instruction_cache(gaddr_t address, uint64_t size);
/**
 * @brief 在 AMD64 HOST 直接读取真实地址上的字节。
 * @param address 真实读取起址。
 * @param bytes 接收读出字节的缓冲。
 * @param size 复制字节数。
 */
void wow64_call_amd64_memory_read(gaddr_t address, void * bytes, uint64_t size);
/**
 * @brief 在 AMD64 HOST 直接写入真实地址。
 * @param address 真实写入起址。
 * @param bytes 提供待写字节的缓冲。
 * @param size 复制字节数。
 */
void wow64_call_amd64_memory_write(gaddr_t address, const void * bytes, uint64_t size);
/* Fixed AMD64 GUEST entry addresses installed by the next context_switch. */
extern const uint8_t wow64_amd64_guest_cmpxchg[];
/**
 * @brief 通过 AMD64 固定入口在真实地址上执行一次原子比较交换。
 * @param address 原子对象的真实地址。
 * @param size 操作宽度，单位为字节。
 * @param compare 比较值。
 * @param value 相等时写入的替换值。
 * @param observed 接收实际读取的旧值。
 */
void wow64_call_amd64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
/**
 * @brief 在 AMD64 HOST 的 SEH 调用帧中完成真实内存复制。
 * @param address 实际访问起址。
 * @param bytes 读出或写入缓冲，方向由 write 决定。
 * @param size 复制字节数。
 * @param write 为真时从 bytes 写入地址，否则从地址读出。
 * @param temporary 复制时临时使用的保护，零表示原保护。
 * @return 复制完成、复制中故障或因临时改权失败尚未开始。
 */
memory_copy_result_t wow64_call_amd64_memory_copy(gaddr_t address, void * bytes, uint64_t size,
    bool write, DWORD temporary);
#elif defined(WINUC_WOW64_NATIVE)
extern NTSTATUS (NTAPI *wow64_amd64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
extern NTSTATUS (NTAPI *wow64_amd64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
/** @brief 为 AMD64 内存干预和归档绑定本机系统入口。 */
void wow64_amd64_memory_handler_init(void);

/**
 * @brief 通知 PE32 内存所有者处理已经实际释放的范围。
 * @param address 已释放范围的真实起址。
 * @param size 已释放的字节数。
 */
void wow64_call_x86_memory_release(gaddr_t address, uint64_t size);
/**
 * @brief 向 PE32 缓存所有者发布指定地址范围的失效。
 * @param address 变更起址。
 * @param size 变更字节数。
 */
void wow64_call_x86_cache_invalidate(gaddr_t address, uint64_t size);
/** @brief 向 PE32 缓存所有者发布全量失效。 */
void wow64_call_x86_cache_flush(void);
#endif

#endif
