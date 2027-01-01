#include "memory.h"
#include <string.h>
#include "backend/common/common.h"
#include "backend/common/trace.h"
#include "backend/runtime/context/context_teb.h"
#include "backend/runtime/handler/memory_api.h"
#include "backend/runtime/memory/access.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/wow64/memory/memory.h"

/* 节点及 next 由 memory 的 `reservation_lock` 叶锁保护；Windows 保留状态不复制到节点，节点摘除后锁外释放。
 * GUEST 地址与范围保留数值宽度，owner 和链使用普通原生指针，按其真实成员确定对齐。 */
typedef struct script_reservation {
    gaddr_t base;       /* 实际保留基址；map 写，close/release 消费。 */
    uint64_t size;                  /* 实际保留范围，不复制页提交或保护状态。 */
    uc_engine * owner;     /* map/allocate记录取得分配的Uc；close按它定位并释放，记录须在Uc销毁前清理。 */
    struct script_reservation * next; /* memory 在 `reservation_lock` 内维护的链；close/release 摘除，节点由 memory 锁外释放。 */
} script_reservation_t;
/* 构造或装载通知帧持有整链，publish 后释放；构造失败可由 discard 恢复原保护。 */
struct memory_mapping {
    gaddr_t base; /* prepare 记录本次改权区段首址；publish/discard 消费。 */
    uint64_t size; /* 本次映像的真实系统区段长度。 */
    DWORD protection; /* prepare 读取原保护；publish 提取 X，discard 恢复保护。 */
    memory_mapping_t * next; /* memory 串联构造记录；loader 持链，publish/discard 消费并释放整链。 */
};


static SRWLOCK reservation_lock = SRWLOCK_INIT;
static script_reservation_t * reservations = NULL;

NTSTATUS memory_query_information(gaddr_t address, MEMORY_BASIC_INFORMATION64 * result)
{
#if !defined(_WIN64)
    if (address > UINTPTR_MAX) return wow64_call_amd64_memory_query(address, result);
#endif
    MEMORY_BASIC_INFORMATION info = {0};
    NTSTATUS status = NtQueryVirtualMemory(GetCurrentProcess(), (void *)(uintptr_t)address,
        MemoryBasicInformation, &info, sizeof(info), NULL);
    if (status >= 0) {
        *result = (MEMORY_BASIC_INFORMATION64){
            .BaseAddress = (uintptr_t)info.BaseAddress, .AllocationBase = (uintptr_t)info.AllocationBase,
            .AllocationProtect = info.AllocationProtect, .RegionSize = info.RegionSize,
            .State = info.State, .Protect = info.Protect, .Type = info.Type,
        };
    }
    return status;
}

void memory_require_query(NTSTATUS status)
{
    if (status < 0)
        trace_failure_fatal("runtime_failure operation=NtQueryVirtualMemory status=0x%08x", (unsigned)status);
}

/** @brief 按实际目标范围选择 Windows 改权入口。
 * @param address 起始地址。
 * @param size 要改权的字节数。
 * @param protection Windows 请求保护。
 * @param old 接收 Windows 报告的首段旧保护。
 * @return 系统改权成功时为 true。
 */
bool memory_protect_range(gaddr_t address, uint64_t size, DWORD protection, DWORD * old)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, size)) {
        NTSTATUS status = wow64_call_amd64_memory_protect(&address, &size, protection, old);
        if (status < 0) SetLastError(RtlNtStatusToDosError(status));
        return status >= 0;
    }
#endif
    return VirtualProtect((void *)(uintptr_t)address, (SIZE_T)size, protection, old) != 0;
}

/** @brief 为本进程调用能够覆盖实际范围的 Windows 分配入口。
 * @param base 调用方请求的基址，零表示交系统选址。
 * @param size 申请的字节数。
 * @param type Windows 分配类型。
 * @param protection 请求的页面保护。
 * @return 系统交付的实际基址，失败为零。
 */
static gaddr_t memory_allocate_range(gaddr_t base, uint64_t size, DWORD type, DWORD protection)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(base, size))
        return wow64_call_amd64_memory_allocate(&base, &size, type, protection) >= 0 ? base : 0;
#endif
    return (uintptr_t)VirtualAlloc((void *)(uintptr_t)base, (SIZE_T)size, type, protection);
}

/** @brief 为本进程调用能够覆盖实际范围的 Windows 内存释放入口。
 * @param base 请求释放或取消提交的起始地址。
 * @param size MEM_DECOMMIT 的字节数，MEM_RELEASE 时按 Windows 约定为零。
 * @param type MEM_RELEASE 或 MEM_DECOMMIT。
 * @return 系统操作成功时为 true，失败由调用方消费系统错误。
 */
static bool memory_free_range(gaddr_t base, uint64_t size, DWORD type)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(base, size)) {
        NTSTATUS status = wow64_call_amd64_memory_free(&base, &size, type);
        if (status < 0) SetLastError(RtlNtStatusToDosError(status));
        return status >= 0;
    }
#endif
    return VirtualFree((void *)(uintptr_t)base, (SIZE_T)size, type) != 0;
}

/** @brief 在相应寻址宽度的 HOST 复制已授权的真实内存。
 * @param address 源地址。
 * @param bytes 接收数据的 HOST 缓冲区。
 * @param size 读取的字节数。
 */
void memory_read(gaddr_t address, void * bytes, uint64_t size)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, size)) {
        wow64_call_amd64_memory_read(address, bytes, size);
        return;
    }
#endif
    memcpy(bytes, (const void *)(uintptr_t)address, (size_t)size);
}

/** @brief 在相应寻址宽度的 HOST 向已授权的真实内存写入字节。
 * @param address 目标地址。
 * @param bytes 提供数据的 HOST 缓冲区。
 * @param size 写入的字节数。
 */
void memory_write(gaddr_t address, const void * bytes, uint64_t size)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, size)) {
        wow64_call_amd64_memory_write(address, bytes, size);
        return;
    }
#endif
    memcpy((void *)(uintptr_t)address, bytes, (size_t)size);
}

/** @brief 根据读写执行位选择 Windows 的基本页保护。
 * @param perms Unicorn 的 UC_PROT_* 位。
 * @return 用于 Windows 内存操作的 PAGE_* 基本保护。
 */
DWORD memory_uc_protection(uint32_t perms)
{
    if (perms & UC_PROT_EXEC)
        return perms & UC_PROT_WRITE ? PAGE_EXECUTE_READWRITE
            : perms & UC_PROT_READ ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    return perms & UC_PROT_WRITE ? PAGE_READWRITE
        : perms & UC_PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
}

/** @brief 将新取得的真实保留范围登记到脚本 Uc。
 * @param owner 将在关闭时释放 reservation 的 Uc。
 * @param base 实际保留范围起始地址。
 * @param size 实际保留的字节数。
 */
static void script_reservation_add(uc_engine * owner, gaddr_t base, uint64_t size)
{
    script_reservation_t * node = common_alloc(sizeof(*node));
    *node = (script_reservation_t){base, size, owner, NULL};
    AcquireSRWLockExclusive(&reservation_lock);
    node->next = reservations; reservations = node;
    ReleaseSRWLockExclusive(&reservation_lock);
}

/** @brief 按现有 reservation 为脚本提交确定下一段边界。
 * @param owner 发起提交请求的 Uc。
 * @param address 本轮提交的起始地址。
 * @param end 请求范围的排他终点。
 * @param next 接收本次扫描得到的排他边界。
 * @return 起始地址位于 owner 已持有的 reservation 时为 true。
 */
static bool script_reservation_segment(uc_engine * owner, gaddr_t address,
    gaddr_t end, gaddr_t * next)
{
    bool found = false;
    *next = end;
    AcquireSRWLockShared(&reservation_lock);
    for (const script_reservation_t * node = reservations; node; node = node->next) {
        if (address >= node->base && address - node->base < node->size) {
            if (node->owner == owner) {
                *next = node->base + node->size < end ? node->base + node->size : end;
                found = true;
            }
            break;
        }
        if (node->base > address && node->base < *next) *next = node->base;
    }
    ReleaseSRWLockShared(&reservation_lock);
    return found;
}

/** @brief 安装后端撤 X 所需保护，实际失败沿内部致命边界。
 * @param base 待改权区段的起始地址。
 * @param size 改权字节数。
 * @param protection 已换算为去 X 形式的 Windows 保护。
 */
static void memory_remove_x(gaddr_t base, uint64_t size, DWORD protection)
{
    DWORD old = 0;
    if (!memory_protect_range(base, size, protection, &old))
        trace_failure_fatal("runtime_failure operation=VirtualProtect(NX) error=%u address=0x%llx size=0x%llx",
            (unsigned)GetLastError(), (unsigned long long)base, (unsigned long long)size);
}

typedef MEMORY_BASIC_INFORMATION64 memory_commit_info_t;
#define MEMORY_COMMIT_LINKAGE
#define MEMORY_COMMIT_FN(name) memory_commit_##name
#define MEMORY_COMMIT_REGION(name) region_##name
#define MEMORY_COMMIT_QUERY(address, info) memory_require_query(memory_query_information(address, info))
#define MEMORY_COMMIT_INVALIDATE runtime_cache_invalidate
#define MEMORY_COMMIT_TRACE trace_log
/** @brief 以承载 ABI 的内存系统操作实例化分配、改权、映射的完成函数。
 * @note 生成 memory_commit_allocation、memory_commit_protection、memory_commit_protection_result 和 memory_commit_mapping。
 */
#include "memory_commit.h"

void memory_commit_mapped_view(gaddr_t address)
{
    BYTE *teb = (BYTE *)NtCurrentTeb();
    const bool amd64 = sizeof(void *) == 8;
    context_teb_values_t errors = {0};
    context_teb_save_errors(&errors, teb, amd64);

    MEMORY_BASIC_INFORMATION64 info = {0};
    memory_require_query(memory_query_information(address, &info));
    gaddr_t base = info.AllocationBase;
    if (info.BaseAddress != base) memory_require_query(memory_query_information(base, &info));
    if (info.Type == MEM_IMAGE) {
        memory_commit_mapping_range(base, memory_mapping_image_size(base), &info);
    } else {
        gaddr_t cursor = base;
        do {
            gaddr_t stop = info.BaseAddress + info.RegionSize;
            memory_commit_mapping_segment(cursor, stop, &info);
            cursor = stop;
            memory_require_query(memory_query_information(cursor, &info));
        } while (info.AllocationBase == base);
        runtime_cache_invalidate(base, cursor - base);
    }

    context_teb_install_errors(&errors, teb, amd64);
}

/** @brief 按当前真实区段建立原保护记录链，并对含 X 的段施加 NX。
 * @param base 映像范围起始地址。
 * @param size 待准备的字节数。
 * @return 待交给发布或丢弃入口的记录链首。
 */
memory_mapping_t * memory_mapping_prepare(gaddr_t base, uint64_t size)
{
    memory_mapping_t * head = NULL;
    memory_mapping_t ** tail = &head;
    for (gaddr_t p = base, end = base + size; p < end;) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        memory_require_query(memory_query_information(p, &info));
        gaddr_t stop = info.BaseAddress + info.RegionSize;
        if (stop > end) stop = end;
        DWORD protection = info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS;
        memory_mapping_t * node = common_alloc(sizeof(*node));
        *node = (memory_mapping_t){p, stop - p, protection, NULL};
        *tail = node; tail = &node->next;
        if (memory_region_execute(protection) != REGION_EXECUTE_NONE)
            memory_remove_x(p, stop - p, memory_nx_protection(protection));
        p = stop;
    }
    return head;
}

/** @brief 逐段用原保护登记样本执行分类，发布缓存失效并消费映像记录。
 * @param mapping 待发布及释放的记录链。
 */
void memory_mapping_publish(memory_mapping_t * mapping)
{
    while (mapping) {
        memory_mapping_t * next = mapping->next;
        region_add(mapping->base, mapping->size, memory_region_execute(mapping->protection));
        runtime_cache_invalidate(mapping->base, mapping->size);
        common_free(mapping); mapping = next;
    }
}

/** @brief 逐段恢复本次准备前的保护并释放记录链。
 * @param mapping 保存每段原保护的自有记录链。
 */
void memory_mapping_discard(memory_mapping_t * mapping)
{
    while (mapping) {
        memory_mapping_t * next = mapping->next;
        if (memory_region_execute(mapping->protection) != REGION_EXECUTE_NONE) {
            DWORD old = 0;
            if (!memory_protect_range(mapping->base, mapping->size,
                mapping->protection | PAGE_TARGETS_NO_UPDATE, &old))
                trace_failure_fatal("runtime_failure operation=VirtualProtect(mapping restore) error=%u", (unsigned)GetLastError());
        }
        common_free(mapping); mapping = next;
    }
}

/** @brief 逐段消费固定地址映射请求，复用同实例的保留范围或取得新的 reservation。
 * @param owner 领取保留范围的脚本 Uc。
 * @param address 本次请求的实际映射首址。
 * @param size 要提交的字节数。
 * @param perms 请求的 UC 读写执行权限。
 * @return 完成为 UC_ERR_OK，Windows 分配失败为 UC_ERR_MAP。
 */
uc_err memory_script_map(uc_engine * owner, gaddr_t address, uint64_t size, uint32_t perms)
{
    if (!address) return UC_ERR_MAP;

    gaddr_t end = address + size;
    DWORD protection = memory_uc_protection(perms);
    while (address < end) {
        gaddr_t stop = end;
        bool owned = script_reservation_segment(owner, address, end, &stop);
        gaddr_t base = address & ~(uint64_t)(common_allocation_granularity - 1);
        gaddr_t reserved_end = (stop + common_allocation_granularity - 1)
            & ~(uint64_t)(common_allocation_granularity - 1);
        if (!owned) {
            gaddr_t allocation = memory_allocate_range(base, reserved_end - base, MEM_RESERVE, PAGE_NOACCESS);
            if (!allocation) return UC_ERR_MAP;
            base = allocation;
        }
        gaddr_t committed = memory_allocate_range(address, stop - address, MEM_COMMIT, protection);
        if (!committed) {
            if (!owned && !memory_free_range(base, 0, MEM_RELEASE))
                trace_failure_fatal("runtime_failure operation=VirtualFree(map failure) error=%u", (unsigned)GetLastError());
            return UC_ERR_MAP;
        }
        if (!owned) script_reservation_add(owner, base, reserved_end - base);
        memory_commit_allocation(address, stop - address, MEM_RESERVE | MEM_COMMIT, protection);
        address = stop;
    }
    return UC_ERR_OK;
}

/** @brief 先按首选范围申请真实保留区，再提交请求页并登记实际边界。
 * @param owner 持有所分配真实范围的 Uc。
 * @param base 输入可选的首址请求，成功时更新为所得系统地址。
 * @param size 请求提交的字节数。
 * @param perms 用于计算实际保护的 UC 权限。
 * @return 成功为 UC_ERR_OK，无法保留或提交为 UC_ERR_MAP。
 */
uc_err memory_script_allocate(uc_engine * owner, gaddr_t * base, uint64_t size, uint32_t perms)
{
    DWORD protection = memory_uc_protection(perms);
    uint64_t reserved = (size + common_allocation_granularity - 1)
        & ~(uint64_t)(common_allocation_granularity - 1);
    gaddr_t allocation = *base ? memory_allocate_range(*base, reserved, MEM_RESERVE, PAGE_NOACCESS) : 0;
    if (!allocation && size <= SIZE_MAX)
        allocation = (uintptr_t)VirtualAlloc(NULL, (SIZE_T)(reserved <= SIZE_MAX ? reserved : size),
            MEM_RESERVE, PAGE_NOACCESS);
    if (!allocation) return UC_ERR_MAP;
    MEMORY_BASIC_INFORMATION64 info = {0};
    memory_require_query(memory_query_information(allocation, &info));
    if (!memory_allocate_range(allocation, size, MEM_COMMIT, protection)) {
        if (!memory_free_range(allocation, 0, MEM_RELEASE))
            trace_failure_fatal("runtime_failure operation=VirtualFree(allocate failure) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    *base = allocation;
    uint64_t rounded = (size + common_page_size - 1) & ~(uint64_t)(common_page_size - 1);
    script_reservation_add(owner, allocation, info.RegionSize);
    memory_commit_allocation(allocation, rounded, MEM_RESERVE | MEM_COMMIT, protection);
    return UC_ERR_OK;
}

/** @brief 按系统区段逐段取消提交，并为每个实际成功段移除归属。
 * @param address 请求的起始地址。
 * @param size 请求取消提交的字节数。
 * @return 全部成功为 UC_ERR_OK，系统操作失败为 UC_ERR_ARG。
 */
uc_err memory_script_unmap(gaddr_t address, uint64_t size)
{
    while (size) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        NTSTATUS status = memory_query_information(address, &info);
        if (status == (NTSTATUS)STATUS_INVALID_PARAMETER) return UC_ERR_ARG;
        memory_require_query(status);
        uint64_t length = info.RegionSize - (address - info.BaseAddress);
        if (length > size) length = size;
        if (!memory_free_range(address, length, MEM_DECOMMIT)) return UC_ERR_ARG;
        region_remove(address, length);
        runtime_cache_invalidate(address, length);
        address += length;
        size -= length;
    }
    return UC_ERR_OK;
}

/** @brief 处理 Windows 已释放的范围，摘除相交的脚本归属并发布 region 与缓存变更。
 * @param base 已释放范围首址。
 * @param size 实际释放的字节数。
 */
void memory_release(gaddr_t base, uint64_t size)
{
    script_reservation_t * removed = NULL;
    AcquireSRWLockExclusive(&reservation_lock);
    script_reservation_t ** link = &reservations;
    while (*link) {
        script_reservation_t * node = *link;
        if (node->base >= base && node->base - base < size) {
            *link = node->next; node->next = removed; removed = node;
        } else link = &node->next;
    }
    ReleaseSRWLockExclusive(&reservation_lock);
    while (removed) { script_reservation_t * next = removed->next; common_free(removed); removed = next; }
    region_remove(base, size);
    runtime_cache_invalidate(base, size);
}

/** @brief 按 Uc 摘除归属记录，在锁外释放对应保留区及其元数据。
 * @param owner 正在关闭的脚本 Uc。
 */
void memory_script_close(uc_engine * owner)
{
    script_reservation_t * removed = NULL;
    AcquireSRWLockExclusive(&reservation_lock);
    script_reservation_t ** link = &reservations;
    while (*link) {
        script_reservation_t * node = *link;
        if (node->owner == owner) { *link = node->next; node->next = removed; removed = node; }
        else link = &node->next;
    }
    ReleaseSRWLockExclusive(&reservation_lock);
    while (removed) {
        script_reservation_t * next = removed->next;
        if (!memory_free_range(removed->base, 0, MEM_RELEASE))
            trace_failure_fatal("runtime_failure operation=VirtualFree(close) error=%u", (unsigned)GetLastError());
        region_remove(removed->base, removed->size);
        runtime_cache_invalidate(removed->base, removed->size);
        common_free(removed); removed = next;
    }
}
