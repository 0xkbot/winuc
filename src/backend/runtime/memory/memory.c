#include "memory.h"
#include <string.h>

#if defined(WINUC_WOW64_NATIVE)
static NTSTATUS (NTAPI *memory_query_nt)(HANDLE, PVOID, MEMORY_INFORMATION_CLASS, PVOID, SIZE_T, PSIZE_T);
static NTSTATUS (NTAPI *memory_allocate_nt)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
static NTSTATUS (NTAPI *memory_protect_nt)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
static NTSTATUS (NTAPI *memory_free_nt)(HANDLE, PVOID *, PSIZE_T, ULONG);
static NTSTATUS (NTAPI *memory_flush_nt)(HANDLE, PVOID, SIZE_T);
static ULONG (NTAPI *memory_dos_error_nt)(NTSTATUS);
static void memory_error_set(NTSTATUS status)
{ *(DWORD *)((BYTE *)NtCurrentTeb() + 0x68) = memory_dos_error_nt(status); }

NTSTATUS memory_bind_ntdll(gaddr_t ntdll)
{
    gaddr_t address = 0;
#define BIND_MEMORY(target, name) do { \
    if (!pe_export_lookup(ntdll, name, &address)) return (NTSTATUS)0xc0000139; \
    target = (__typeof__(target))(uintptr_t)address; \
} while (0)
    BIND_MEMORY(memory_query_nt, "NtQueryVirtualMemory");
    BIND_MEMORY(memory_allocate_nt, "NtAllocateVirtualMemory");
    BIND_MEMORY(memory_protect_nt, "NtProtectVirtualMemory");
    BIND_MEMORY(memory_free_nt, "NtFreeVirtualMemory");
    BIND_MEMORY(memory_flush_nt, "NtFlushInstructionCache");
    BIND_MEMORY(memory_dos_error_nt, "RtlNtStatusToDosError");
#undef BIND_MEMORY
    return 0;
}

NTSTATUS memory_query_system(gaddr_t address, MEMORY_BASIC_INFORMATION64 *information)
{
    MEMORY_BASIC_INFORMATION result = {0};
    NTSTATUS status = memory_query_nt((HANDLE)(intptr_t)-1, (void *)(uintptr_t)address,
        MemoryBasicInformation, &result, sizeof(result), NULL);
    if (status >= 0) {
        *information = (MEMORY_BASIC_INFORMATION64){0};
        information->BaseAddress = (uintptr_t)result.BaseAddress;
        information->AllocationBase = (uintptr_t)result.AllocationBase;
        information->AllocationProtect = result.AllocationProtect;
        information->RegionSize = result.RegionSize;
        information->State = result.State;
        information->Protect = result.Protect;
        information->Type = result.Type;
    }
    if (status < 0) memory_error_set(status);
    return status;
}
NTSTATUS memory_allocate_system(gaddr_t *base, uint64_t *size, DWORD type, DWORD protection)
{
    void *address = (void *)(uintptr_t)*base;
    SIZE_T length = (SIZE_T)*size;
    NTSTATUS status = memory_allocate_nt((HANDLE)(intptr_t)-1, &address, 0,
        &length, type, protection);
    *base = (uintptr_t)address; *size = length;
    return status;
}
NTSTATUS memory_protect_system(gaddr_t *base, uint64_t *size, DWORD protection, DWORD *old)
{
    void *address = (void *)(uintptr_t)*base;
    SIZE_T length = (SIZE_T)*size;
    NTSTATUS status = memory_protect_nt((HANDLE)(intptr_t)-1, &address,
        &length, protection, old);
    *base = (uintptr_t)address; *size = length;
    return status;
}
NTSTATUS memory_free_system(gaddr_t *base, uint64_t *size, DWORD type)
{
    void *address = (void *)(uintptr_t)*base;
    SIZE_T length = (SIZE_T)*size;
    NTSTATUS status = memory_free_nt((HANDLE)(intptr_t)-1, &address, &length, type);
    *base = (uintptr_t)address; *size = length;
    return status;
}
NTSTATUS memory_flush_system(gaddr_t base, uint64_t size)
{ return memory_flush_nt((HANDLE)(intptr_t)-1, (void *)(uintptr_t)base, (SIZE_T)size); }
void *memory_native_allocate(void *address, SIZE_T size, DWORD type, DWORD protection)
{
    NTSTATUS status = memory_allocate_nt((HANDLE)(intptr_t)-1, &address, 0, &size, type, protection);
    if (status < 0) { memory_error_set(status); return NULL; }
    return address;
}
BOOL memory_native_protect(void *address, SIZE_T size, DWORD protection, DWORD *old)
{
    NTSTATUS status = memory_protect_nt((HANDLE)(intptr_t)-1, &address, &size, protection, old);
    if (status < 0) { memory_error_set(status); return FALSE; }
    return TRUE;
}
BOOL memory_native_free(void *address, SIZE_T size, DWORD type)
{
    NTSTATUS status = memory_free_nt((HANDLE)(intptr_t)-1, &address, &size, type);
    if (status < 0) { memory_error_set(status); return FALSE; }
    return TRUE;
}
BOOL memory_native_flush(HANDLE process, const void *address, SIZE_T size)
{
    NTSTATUS status = memory_flush_nt(process, (void *)address, size);
    if (status < 0) { memory_error_set(status); return FALSE; }
    return TRUE;
}
void memory_read_system(gaddr_t address, void *bytes, uint64_t size)
{ memcpy(bytes, (const void *)(uintptr_t)address, (size_t)size); }
void memory_write_system(gaddr_t address, const void *bytes, uint64_t size)
{ memcpy((void *)(uintptr_t)address, bytes, (size_t)size); }
#endif

#include "platform.h"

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
#if !defined(WINUC_WOW64_NATIVE)
static common_leaf_lock_t reservation_lock = COMMON_LEAF_LOCK_INIT;
static script_reservation_t *reservations = NULL;
const void *const memory_reservations_address = &reservations;
const void *const memory_reservation_lock_address = &reservation_lock;
const uint32_t memory_reservation_size = sizeof(script_reservation_t);
const uint32_t memory_reservation_base_offset = offsetof(script_reservation_t, base);
const uint32_t memory_reservation_size_offset = offsetof(script_reservation_t, size);
const uint32_t memory_reservation_owner_offset = offsetof(script_reservation_t, owner);
const uint32_t memory_reservation_next_offset = offsetof(script_reservation_t, next);
const uint32_t memory_mapping_size = sizeof(memory_mapping_t);
const uint32_t memory_mapping_base_offset = offsetof(memory_mapping_t, base);
const uint32_t memory_mapping_size_offset = offsetof(memory_mapping_t, size);
const uint32_t memory_mapping_protection_offset = offsetof(memory_mapping_t, protection);
const uint32_t memory_mapping_next_offset = offsetof(memory_mapping_t, next);
typedef script_reservation_t *reservation_link_t;
#define RESERVATION_BASE(node) ((node)->base)
#define RESERVATION_SIZE(node) ((node)->size)
#define RESERVATION_OWNER(node) ((node)->owner)
#define RESERVATION_ROOT (&reservations)
#define MAPPING_BASE(node) ((node)->base)
#define MAPPING_SIZE(node) ((node)->size)
#define MAPPING_PROTECTION(node) ((node)->protection)
static reservation_link_t *reservation_next_slot(script_reservation_t *node) { return &node->next; }
static void reservation_set_owner(script_reservation_t *node, uc_engine *owner) { node->owner = owner; }
static memory_mapping_t *mapping_next(const memory_mapping_t *node) { return node->next; }
static void mapping_set_next(memory_mapping_t *node, memory_mapping_t *next) { node->next = next; }
#else
extern const uint32_t memory_reservations_address, memory_reservation_lock_address;
extern const uint32_t memory_reservation_size, memory_reservation_base_offset;
extern const uint32_t memory_reservation_size_offset, memory_reservation_owner_offset, memory_reservation_next_offset;
extern const uint32_t memory_mapping_size, memory_mapping_base_offset, memory_mapping_size_offset;
extern const uint32_t memory_mapping_protection_offset, memory_mapping_next_offset;
typedef uint32_t reservation_link_t;
#define reservation_lock (*(common_leaf_lock_t *)(uintptr_t)memory_reservation_lock_address)
#define RESERVATION_ROOT ((reservation_link_t *)(uintptr_t)memory_reservations_address)
#define RESERVATION_BASE(node) (*(gaddr_t *)((BYTE *)(node) + memory_reservation_base_offset))
#define RESERVATION_SIZE(node) (*(uint64_t *)((BYTE *)(node) + memory_reservation_size_offset))
#define RESERVATION_OWNER(node) ((uc_engine *)(uintptr_t)*(const uint32_t *)((const BYTE *)(node) + memory_reservation_owner_offset))
#define MAPPING_BASE(node) (*(gaddr_t *)((BYTE *)(node) + memory_mapping_base_offset))
#define MAPPING_SIZE(node) (*(uint64_t *)((BYTE *)(node) + memory_mapping_size_offset))
#define MAPPING_PROTECTION(node) (*(DWORD *)((BYTE *)(node) + memory_mapping_protection_offset))
static reservation_link_t *reservation_next_slot(script_reservation_t *node)
{ return (reservation_link_t *)((BYTE *)node + memory_reservation_next_offset); }
static void reservation_set_owner(script_reservation_t *node, uc_engine *owner)
{ *(uint32_t *)((BYTE *)node + memory_reservation_owner_offset) = (uint32_t)(uintptr_t)owner; }
static memory_mapping_t *mapping_next(const memory_mapping_t *node)
{ return (memory_mapping_t *)(uintptr_t)*(const uint32_t *)((const BYTE *)node + memory_mapping_next_offset); }
static void mapping_set_next(memory_mapping_t *node, memory_mapping_t *next)
{ *(uint32_t *)((BYTE *)node + memory_mapping_next_offset) = (uint32_t)(uintptr_t)next; }
#endif
static script_reservation_t *reservation_load(const reservation_link_t *slot)
{ return (script_reservation_t *)(uintptr_t)*slot; }
static void reservation_store(reservation_link_t *slot, script_reservation_t *node)
{ *slot = (reservation_link_t)(uintptr_t)node; }
static script_reservation_t *reservation_next(script_reservation_t *node)
{ return reservation_load(reservation_next_slot(node)); }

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
    MEMORY_BASIC_INFORMATION64 info = {0};
    if (!memory_query_information(page, &info))
        common_failure_fatal("runtime_failure operation=VirtualQuery(memory) error=%u", (unsigned)GetLastError());
    *protection = info.State == MEM_COMMIT ? info.Protect : PAGE_NOACCESS;
    uint64_t stop = info.BaseAddress + info.RegionSize;
    return stop < end ? stop : end;
}

static void script_reservation_add(uc_engine * owner, gaddr_t base, uint64_t size)
{
    script_reservation_t * node = common_shared_alloc(memory_reservation_size);
    RESERVATION_BASE(node) = base;
    RESERVATION_SIZE(node) = size;
    reservation_set_owner(node, owner);
    common_leaf_acquire(&reservation_lock);
    reservation_store(reservation_next_slot(node), reservation_load(RESERVATION_ROOT));
    reservation_store(RESERVATION_ROOT, node);
    common_leaf_release(&reservation_lock);
}

static bool script_reservation_segment(uc_engine * owner, gaddr_t address,
    gaddr_t end, gaddr_t * next)
{
    bool found = false;
    *next = end;
    common_leaf_acquire(&reservation_lock);
    for (script_reservation_t * node = reservation_load(RESERVATION_ROOT); node; node = reservation_next(node)) {
        if (address >= RESERVATION_BASE(node) && address - RESERVATION_BASE(node) < RESERVATION_SIZE(node)) {
            if (RESERVATION_OWNER(node) == owner) {
                *next = RESERVATION_BASE(node) + RESERVATION_SIZE(node) < end ? RESERVATION_BASE(node) + RESERVATION_SIZE(node) : end;
                found = true;
            }
            break;
        }
        if (RESERVATION_BASE(node) > address && RESERVATION_BASE(node) < *next) *next = RESERVATION_BASE(node);
    }
    common_leaf_release(&reservation_lock);
    return found;
}

bool memory_track_code(gaddr_t p, uint64_t n)
{
    bool removed = false;
    gaddr_t end = (p + n + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    p &= ~(uint64_t)(g_page_size - 1);
    while (p < end) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        if (!memory_query_information(p, &info))
            common_failure_fatal("runtime_failure operation=VirtualQuery(track) error=%u", (unsigned)GetLastError());
        gaddr_t stop = info.BaseAddress + info.RegionSize;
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
                    if (!memory_protect_address(p, gap - p,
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
                    if (!memory_protect_address(p, stop - p, plain, &old))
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
    memory_mapping_t * tail = NULL;
    for (gaddr_t p = base, end = base + size; p < end;) {
        DWORD protection = 0;
        gaddr_t stop = mapped_segment(p, end, &protection);
        memory_mapping_t * node = common_shared_alloc(memory_mapping_size);
        MAPPING_BASE(node) = p;
        MAPPING_SIZE(node) = stop - p;
        MAPPING_PROTECTION(node) = protection;
        mapping_set_next(node, NULL);
        if (tail) mapping_set_next(tail, node); else head = node;
        tail = node;
        if (protection & 0xf0) {
            DWORD old = 0;
            DWORD plain = ((protection & BASE_MASK) == PAGE_EXECUTE ? PAGE_READONLY : (protection & BASE_MASK) >> 4)
                | (protection & ~BASE_MASK & ~PAGE_TARGETS_NO_UPDATE);
            if (!memory_protect_address(p, stop - p, plain, &old))
                common_failure_fatal("runtime_failure operation=VirtualProtect(mapping NX) error=%u", (unsigned)GetLastError());
        }
        p = stop;
    }
    return head;
}

void memory_mapping_publish(memory_mapping_t * mapping)
{
    while (mapping) {
        memory_mapping_t * next = mapping_next(mapping);
        region_add(MAPPING_BASE(mapping), MAPPING_SIZE(mapping), (MAPPING_PROTECTION(mapping) & 0xf0) != 0);
        runtime_cache_invalidate(MAPPING_BASE(mapping), MAPPING_SIZE(mapping));
        common_shared_free(mapping); mapping = next;
    }
}

void memory_mapping_discard(memory_mapping_t * mapping)
{
    while (mapping) {
        memory_mapping_t * next = mapping_next(mapping);
        if (MAPPING_PROTECTION(mapping) & 0xf0) {
            DWORD old = 0;
            if (!memory_protect_address(MAPPING_BASE(mapping), MAPPING_SIZE(mapping),
                MAPPING_PROTECTION(mapping) | PAGE_TARGETS_NO_UPDATE, &old))
                common_failure_fatal("runtime_failure operation=VirtualProtect(mapping restore) error=%u", (unsigned)GetLastError());
        }
        common_shared_free(mapping); mapping = next;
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
            gaddr_t allocation = memory_allocate_address(base, reserved_end - base, MEM_RESERVE, PAGE_NOACCESS);
            if (!allocation) return UC_ERR_MAP;
            base = allocation;
        }
        gaddr_t committed = memory_allocate_address(address, stop - address, MEM_COMMIT, protection);
        if (!committed) {
            if (!owned && !memory_free_address(base, 0, MEM_RELEASE))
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
    gaddr_t allocation = memory_allocate_address(*base, reserved, MEM_RESERVE, PAGE_NOACCESS);
    if (!allocation && *base)
        allocation = memory_allocate_address(0, reserved, MEM_RESERVE, PAGE_NOACCESS);
    if (!allocation) return UC_ERR_MAP;
    if (!memory_allocate_address(allocation, size, MEM_COMMIT, protection)) {
        if (!memory_free_address(allocation, 0, MEM_RELEASE))
            common_failure_fatal("runtime_failure operation=VirtualFree(allocate failure) error=%u", (unsigned)GetLastError());
        return UC_ERR_MAP;
    }
    *base = allocation;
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
        if (!memory_free_address(address, stop - address, MEM_DECOMMIT)) return UC_ERR_ARG;
        region_remove(address, stop - address);
        runtime_cache_invalidate(address, stop - address);
        address = stop;
    }
    return UC_ERR_OK;
}

void memory_release(gaddr_t base, uint64_t size)
{
    script_reservation_t * removed = NULL;
    common_leaf_acquire(&reservation_lock);
    reservation_link_t * link = RESERVATION_ROOT;
    while (reservation_load(link)) {
        script_reservation_t * node = reservation_load(link);
        if (RESERVATION_BASE(node) >= base && RESERVATION_BASE(node) - base < size) {
            reservation_store(link, reservation_next(node));
            reservation_store(reservation_next_slot(node), removed); removed = node;
        } else link = reservation_next_slot(node);
    }
    common_leaf_release(&reservation_lock);
    while (removed) { script_reservation_t * next = reservation_next(removed); common_shared_free(removed); removed = next; }
    region_remove(base, size);
    runtime_cache_invalidate(base, size);
}

void memory_script_close(uc_engine * owner)
{
    script_reservation_t * removed = NULL;
    common_leaf_acquire(&reservation_lock);
    reservation_link_t * link = RESERVATION_ROOT;
    while (reservation_load(link)) {
        script_reservation_t * node = reservation_load(link);
        if (RESERVATION_OWNER(node) == owner) {
            reservation_store(link, reservation_next(node));
            reservation_store(reservation_next_slot(node), removed); removed = node;
        }
        else link = reservation_next_slot(node);
    }
    common_leaf_release(&reservation_lock);
    while (removed) {
        script_reservation_t * next = reservation_next(removed);
        if (!memory_free_address(RESERVATION_BASE(removed), 0, MEM_RELEASE))
            common_failure_fatal("runtime_failure operation=VirtualFree(close) error=%u", (unsigned)GetLastError());
        region_remove(RESERVATION_BASE(removed), RESERVATION_SIZE(removed));
        runtime_cache_invalidate(RESERVATION_BASE(removed), RESERVATION_SIZE(removed));
        common_shared_free(removed); removed = next;
    }
}
