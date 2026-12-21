#include "memory.h"
#include <string.h>

/* 节点及 next 由 memory 的 `reservation_lock` 叶锁保护；Windows 保留状态不复制到节点，节点摘除后锁外释放。
 * GUEST 地址与范围保留数值宽度，owner 和链使用普通原生指针，按其真实成员确定对齐。 */
typedef struct script_reservation {
    gaddr_t base;       /* 实际保留基址；map 写，close/release 消费。 */
    uint64_t size;                  /* 实际保留范围，不复制页提交或保护状态。 */
    uc_engine * owner;     /* map/allocate记录取得分配的Uc；close按它定位并释放，记录须在Uc销毁前清理。 */
    struct script_reservation * next; /* memory 在 `reservation_lock` 内维护的链；close/release 摘除，节点由 memory 锁外释放。 */
} script_reservation_t;
/* loader构造帧持有整链：成功publish后释放；失败discard恢复本次原保护再释放。 */
struct memory_mapping {
    gaddr_t base; /* prepare 记录本次改权区段首址；publish/discard 消费。 */
    uint64_t size; /* 真实系统区段长度，记录只属于本次映像构造。 */
    DWORD protection; /* prepare 读取原保护；publish 提取 X，discard 恢复保护。 */
    memory_mapping_t * next; /* memory 串联构造记录；loader 持链，publish/discard 消费并释放整链。 */
};


enum { BASE_MASK = 0xff };
static SRWLOCK reservation_lock = SRWLOCK_INIT;
static script_reservation_t * reservations = NULL;

DWORD memory_uc_protection(uint32_t perms)
{
    if (perms & UC_PROT_EXEC)
        return perms & UC_PROT_WRITE ? PAGE_EXECUTE_READWRITE
            : perms & UC_PROT_READ ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    return perms & UC_PROT_WRITE ? PAGE_READWRITE
        : perms & UC_PROT_READ ? PAGE_READONLY : PAGE_NOACCESS;
}

static uint64_t mapped_segment(gaddr_t page, gaddr_t end, DWORD * protection)
{
    MEMORY_BASIC_INFORMATION info = {0};
    if (!VirtualQuery((const void *)(uintptr_t)page, &info, sizeof(info)))
        common_failure_fatal("runtime_failure operation=VirtualQuery(memory) error=%u", (unsigned)GetLastError());
    *protection = info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS;
    uint64_t stop = (uintptr_t)info.BaseAddress + info.RegionSize;
    return stop < end ? stop : end;
}

static void script_reservation_add(uc_engine * owner, gaddr_t base, uint64_t size)
{
    script_reservation_t * node = common_alloc(sizeof(*node));
    *node = (script_reservation_t){base, size, owner, NULL};
    AcquireSRWLockExclusive(&reservation_lock);
    node->next = reservations; reservations = node;
    ReleaseSRWLockExclusive(&reservation_lock);
}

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

bool memory_track_code(gaddr_t p, uint64_t n)
{
    bool removed = false;
    gaddr_t end = (p + n + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    p &= ~(uint64_t)(g_page_size - 1);
    while (p < end) {
        MEMORY_BASIC_INFORMATION info = {0};
        if (!VirtualQuery((const void *)(uintptr_t)p, &info, sizeof(info)))
            common_failure_fatal("runtime_failure operation=VirtualQuery(track) error=%u", (unsigned)GetLastError());
        gaddr_t stop = (uintptr_t)info.BaseAddress + info.RegionSize;
        if (stop > end) stop = end;
        while (p < stop) {
            region_info_t region = {0};
            if (region_lookup(p, &region)) {
                gaddr_t finish = region.base + region.size;
                p = finish < stop ? finish : stop;
                continue;
            }
            gaddr_t gap = p + g_page_size;
            while (gap < stop && !region_lookup(gap, &region)) gap += g_page_size;
            DWORD protection = info.Protect;
            if (info.State == MEM_COMMIT && (protection & 0xf0)) {
                bool host_x = info.Type == MEM_IMAGE;
                if (!host_x) {
                    DWORD plain = (protection & BASE_MASK) == PAGE_EXECUTE ? PAGE_READONLY : (protection & BASE_MASK) >> 4;
                    DWORD old = 0;
                    if (!VirtualProtect((void *)(uintptr_t)p, (SIZE_T)(gap - p),
                        plain | (protection & ~BASE_MASK & ~PAGE_TARGETS_NO_UPDATE), &old))
                        common_failure_fatal("runtime_failure operation=VirtualProtect(NX) error=%u", (unsigned)GetLastError());
                    removed = true;
                }
                region_track(p, gap - p, host_x);
            }
            p = gap;
        }
    }
    return removed;
}

bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection)
{
    bool x = (protection & 0xf0) != 0;
    bool removed = false;
    region_protect(base, size, x);
    if (x) {
        gaddr_t p = base, end = base + size;
        while (p < end) {
            DWORD actual = 0;
            gaddr_t stop = mapped_segment(p, end, &actual);
            region_info_t region = {0};
            if (region_lookup(p, &region)) {
                if (region.base + region.size < stop) stop = region.base + region.size;
                if (!region.host_x && (actual & 0xf0)) {
                    DWORD old = 0;
                    DWORD plain = ((actual & BASE_MASK) == PAGE_EXECUTE ? PAGE_READONLY : (actual & BASE_MASK) >> 4)
                        | (actual & ~BASE_MASK & ~PAGE_TARGETS_NO_UPDATE);
                    if (!VirtualProtect((void *)(uintptr_t)p, (SIZE_T)(stop - p), plain, &old))
                        common_failure_fatal("runtime_failure operation=VirtualProtect(NX) error=%u", (unsigned)GetLastError());
                    removed = true;
                }
            } else {
                /* A native VirtualQuery segment may contain later managed blocks. */
                gaddr_t gap = p + g_page_size;
                while (gap < stop && !region_lookup(gap, &region)) gap += g_page_size;
                stop = gap;
                removed |= memory_track_code(p, stop - p);
            }
            p = stop;
        }
    }
    runtime_cache_invalidate(base, size);
    return removed;
}

memory_mapping_t * memory_mapping_prepare(gaddr_t base, uint64_t size)
{
    memory_mapping_t * head = NULL;
    memory_mapping_t ** tail = &head;
    for (gaddr_t p = base, end = base + size; p < end;) {
        DWORD protection = 0;
        gaddr_t stop = mapped_segment(p, end, &protection);
        memory_mapping_t * node = common_alloc(sizeof(*node));
        *node = (memory_mapping_t){p, stop - p, protection, NULL};
        *tail = node; tail = &node->next;
        if (protection & 0xf0) {
            DWORD old = 0;
            DWORD plain = ((protection & BASE_MASK) == PAGE_EXECUTE ? PAGE_READONLY : (protection & BASE_MASK) >> 4)
                | (protection & ~BASE_MASK & ~PAGE_TARGETS_NO_UPDATE);
            if (!VirtualProtect((void *)(uintptr_t)p, (SIZE_T)(stop - p), plain, &old))
                common_failure_fatal("runtime_failure operation=VirtualProtect(mapping NX) error=%u", (unsigned)GetLastError());
        }
        p = stop;
    }
    return head;
}

void memory_mapping_publish(memory_mapping_t * mapping)
{
    while (mapping) {
        memory_mapping_t * next = mapping->next;
        region_add(mapping->base, mapping->size, (mapping->protection & 0xf0) != 0);
        runtime_cache_invalidate(mapping->base, mapping->size);
        common_free(mapping); mapping = next;
    }
}

void memory_mapping_discard(memory_mapping_t * mapping)
{
    while (mapping) {
        memory_mapping_t * next = mapping->next;
        if (mapping->protection & 0xf0) {
            DWORD old = 0;
            if (!VirtualProtect((void *)(uintptr_t)mapping->base, (SIZE_T)mapping->size,
                mapping->protection | PAGE_TARGETS_NO_UPDATE, &old))
                common_failure_fatal("runtime_failure operation=VirtualProtect(mapping restore) error=%u", (unsigned)GetLastError());
        }
        common_free(mapping); mapping = next;
    }
}

uc_err memory_script_map(uc_engine * owner, gaddr_t address, uint64_t size, uint32_t perms)
{
    gaddr_t end = address + size;
    DWORD protection = memory_uc_protection(perms);
    while (address < end) {
        gaddr_t stop = end;
        bool owned = script_reservation_segment(owner, address, end, &stop);
        gaddr_t base = address & ~(uint64_t)(g_allocation_granularity - 1);
        gaddr_t reserved_end = (stop + g_allocation_granularity - 1)
            & ~(uint64_t)(g_allocation_granularity - 1);
        if (!owned) {
            void * allocation = VirtualAlloc((void *)(uintptr_t)base, (SIZE_T)(reserved_end - base), MEM_RESERVE, PAGE_NOACCESS);
            if (!allocation) return UC_ERR_MAP;
            base = (uintptr_t)allocation;
        }
        void * committed = VirtualAlloc((void *)(uintptr_t)address, (SIZE_T)(stop - address), MEM_COMMIT, protection);
        if (!committed) {
            if (!owned && !VirtualFree((void *)(uintptr_t)base, 0, MEM_RELEASE))
                common_failure_fatal("runtime_failure operation=VirtualFree(map failure) error=%u", (unsigned)GetLastError());
            return UC_ERR_MAP;
        }
        if (!owned) script_reservation_add(owner, base, reserved_end - base);
        region_add(address, stop - address, (perms & UC_PROT_EXEC) != 0);
        memory_commit_protection(address, stop - address, protection);
        address = stop;
    }
    return UC_ERR_OK;
}

uc_err memory_script_allocate(uc_engine * owner, gaddr_t * base, uint64_t size, uint32_t perms)
{
    DWORD protection = memory_uc_protection(perms);
    uint64_t reserved = (size + g_allocation_granularity - 1)
        & ~(uint64_t)(g_allocation_granularity - 1);
    void * allocation = VirtualAlloc((void *)(uintptr_t)*base, (SIZE_T)reserved, MEM_RESERVE, PAGE_NOACCESS);
    if (!allocation && *base)
        allocation = VirtualAlloc(NULL, (SIZE_T)reserved, MEM_RESERVE, PAGE_NOACCESS);
    if (!allocation) return UC_ERR_MAP;
    if (!VirtualAlloc(allocation, (SIZE_T)size, MEM_COMMIT, protection)) {
        if (!VirtualFree(allocation, 0, MEM_RELEASE))
            common_failure_fatal("runtime_failure operation=VirtualFree(allocate failure) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    *base = (uintptr_t)allocation;
    uint64_t rounded = (size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    script_reservation_add(owner, *base, reserved);
    region_add(*base, rounded, (perms & UC_PROT_EXEC) != 0);
    memory_commit_protection(*base, rounded, protection);
    return UC_ERR_OK;
}

uc_err memory_script_unmap(gaddr_t address, uint64_t size)
{
    for (gaddr_t end = address + size; address < end;) {
        DWORD protection = 0;
        gaddr_t stop = mapped_segment(address, end, &protection);
        if (!VirtualFree((void *)(uintptr_t)address, (SIZE_T)(stop - address), MEM_DECOMMIT)) return UC_ERR_ARG;
        region_remove(address, stop - address);
        runtime_cache_invalidate(address, stop - address);
        address = stop;
    }
    return UC_ERR_OK;
}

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
        if (!VirtualFree((void *)(uintptr_t)removed->base, 0, MEM_RELEASE))
            common_failure_fatal("runtime_failure operation=VirtualFree(close) error=%u", (unsigned)GetLastError());
        region_remove(removed->base, removed->size);
        runtime_cache_invalidate(removed->base, removed->size);
        common_free(removed); removed = next;
    }
}
