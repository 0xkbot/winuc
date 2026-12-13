/* memory：保护转换、NX 结果消费与脚本 reservation 归属。
 * 契约见 memory.h、docs/region.md 与 docs/handlers/memory.md；同原型 HOOK 在 memory_hook.c。 */
#include "memory.h"
#include "region.h"

enum { BASE_MASK = 0xFF };

bool memory_has_x(DWORD p)
{
    DWORD base = p & BASE_MASK;
    return base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

DWORD memory_host_protection(DWORD p)
{
    DWORD flags = p & ~(DWORD)BASE_MASK;
    switch (p & BASE_MASK) {
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ:
        return flags | PAGE_READONLY;
    case PAGE_EXECUTE_READWRITE:
        return flags | PAGE_READWRITE;
    case PAGE_EXECUTE_WRITECOPY:
        return flags | PAGE_WRITECOPY;
    default:
        return p;
    }
}

DWORD memory_guest_protection(DWORD p, bool x)
{
    if (!x)
        return p;
    DWORD flags = p & ~(DWORD)BASE_MASK;
    switch (p & BASE_MASK) {
    case PAGE_READONLY:
        return flags | PAGE_EXECUTE_READ;
    case PAGE_READWRITE:
        return flags | PAGE_EXECUTE_READWRITE;
    case PAGE_WRITECOPY:
        return flags | PAGE_EXECUTE_WRITECOPY;
    default:
        return p;
    }
}

void memory_protect_host(gaddr_t p, size_t n, DWORD protection)
{
    PVOID base = (PVOID)(uintptr_t)p;
    SIZE_T size = n;
    ULONG previous = 0;
    NTSTATUS status = g_nt.protect_virtual_memory((HANDLE)-1, &base, &size, protection, &previous);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtProtectVirtualMemory", .status = (uint32_t)status,
                                                 .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                                                 .address = p, .size = n});
}

bool memory_commit_protection(gaddr_t base, size_t size, DWORD protection)
{
    bool x = memory_has_x(protection), removed = false;
    gaddr_t end = base + size;
    for (gaddr_t p = base; p < end;) {
        region_info_t region = {0};
        gaddr_t next = 0;
        if (region_lookup(p, &region)) {
            next = region.base + region.size;
            if (next > end)
                next = end;
            if (x && !region.host_x) {
                memory_protect_host(p, next - p, memory_host_protection(protection));
                removed = true;
            }
            region_protect(p, next - p, x);
        } else {
            next = p + g_page_size;
            while (next < end && !region_lookup(next, &region))
                next += g_page_size;
            if (next > end)
                next = end;
            if (x) {
                memory_track_code(p, next - p);
                removed = true;
            }
        }
        p = next;
    }
    return removed;
}

typedef struct script_reservation {
    gaddr_t base;                   /* 实际保留基址；map 写，close/release 消费。 */
    size_t size;                    /* 实际保留范围，不复制页提交或保护状态。 */
    struct runtime_instance *owner; /* map 调用方；close 按身份定位自有资源。 */
    struct script_reservation *next;
} script_reservation_t;

/* Sole reservation ownership list; region_lock protects metadata only. */
static script_reservation_t *script_reservations;

/* Find the owner's reservation containing address, or the next owned boundary.
 * Only the boundary escapes the metadata lock; nodes remain private. */
static bool script_reservation_segment(struct runtime_instance *owner, gaddr_t address,
                                       gaddr_t end, gaddr_t *next)
{
    bool found = false;
    *next = end;
    AcquireSRWLockShared(&region_lock);
    for (script_reservation_t *item = script_reservations; item != NULL; item = item->next) {
        if (item->owner != owner)
            continue;
        gaddr_t item_end = item->base + item->size;
        if (address >= item->base && address < item_end) {
            *next = item_end < end ? item_end : end;
            found = true;
            break;
        }
        if (item->base > address && item->base < *next)
            *next = item->base;
    }
    ReleaseSRWLockShared(&region_lock);
    return found;
}

void memory_script_released(gaddr_t base, size_t size)
{
    common_errors_t saved = common_errors_save();
    gaddr_t end = base + size;
    script_reservation_t *released = NULL;
    AcquireSRWLockExclusive(&region_lock);
    for (script_reservation_t **link = &script_reservations; *link != NULL;) {
        script_reservation_t *item = *link;
        if (item->base >= base && item->base < end) {
            *link = item->next;
            item->next = released;
            released = item;
        } else {
            link = &item->next;
        }
    }
    ReleaseSRWLockExclusive(&region_lock);
    while (released != NULL) {
        script_reservation_t *next = released->next;
        common_free(released);
        released = next;
    }
    common_errors_restore(saved);
}

DWORD memory_uc_protection(uint32_t perms)
{
    bool r = (perms & UC_PROT_READ) != 0, w = (perms & UC_PROT_WRITE) != 0;
    if ((perms & UC_PROT_EXEC) != 0)
        return w ? PAGE_EXECUTE_READWRITE : (r ? PAGE_EXECUTE_READ : PAGE_EXECUTE);
    return w ? PAGE_READWRITE : (r ? PAGE_READONLY : PAGE_NOACCESS);
}

uc_err memory_script_map(struct runtime_instance *owner, gaddr_t address, size_t size, uint32_t perms)
{
    common_errors_t saved = common_errors_save();
    uc_err result = UC_ERR_OK;
    gaddr_t end = address + size;
    DWORD guest = memory_uc_protection(perms);
    DWORD xseries = guest == PAGE_NOACCESS ? PAGE_EXECUTE_READ : memory_guest_protection(guest, true);
    for (gaddr_t p = address; p < end;) {
        gaddr_t next = end, reserved_base = 0;
        size_t reserved_size = 0;
        bool existing = script_reservation_segment(owner, p, end, &next);
        if (!existing) {
            gaddr_t mask = (gaddr_t)g_allocation_granularity - 1;
            gaddr_t start = p & ~mask;
            gaddr_t reserved_end = (next + mask) & ~mask;
            reserved_size = reserved_end - start;
            PVOID allocated = VirtualAlloc((PVOID)(uintptr_t)start, reserved_size, MEM_RESERVE, PAGE_NOACCESS);
            if (allocated == NULL) {
                result = UC_ERR_MAP;
                break;
            }
            reserved_base = (gaddr_t)(uintptr_t)allocated;
            script_reservation_t *record = common_alloc(sizeof(*record));
            record->base = reserved_base;
            record->size = reserved_size;
            record->owner = owner;
            AcquireSRWLockExclusive(&region_lock);
            record->next = script_reservations;
            script_reservations = record;
            ReleaseSRWLockExclusive(&region_lock);
        }
        PVOID committed = VirtualAlloc((PVOID)(uintptr_t)p, next - p, MEM_COMMIT, xseries);
        if (committed == NULL) {
            if (!existing) {
                if (!VirtualFree((PVOID)(uintptr_t)reserved_base, 0, MEM_RELEASE))
                    common_failure_fatal(&(common_failure_t){.operation = "VirtualFree", .status = GetLastError(),
                        .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                        .address = reserved_base, .size = reserved_size});
                memory_script_released(reserved_base, reserved_size);
            }
            result = UC_ERR_MAP;
            break;
        }
        memory_protect_host(p, next - p, memory_host_protection(guest));
        region_add(p, next - p, (perms & UC_PROT_EXEC) != 0);
        p = next;
    }
    common_errors_restore(saved);
    return result;
}

uc_err memory_script_unmap(gaddr_t address, size_t size)
{
    common_errors_t saved = common_errors_save();
    uc_err result = UC_ERR_OK;
    gaddr_t end = address + size;
    for (gaddr_t p = address; p < end;) {
        MEMORY_BASIC_INFORMATION info = {0};
        if (common_query_memory((const void *)(uintptr_t)p, &info) != 0) {
            result = UC_ERR_ARG;
            break;
        }
        gaddr_t next = (gaddr_t)(uintptr_t)info.BaseAddress + info.RegionSize;
        if (next > end)
            next = end;
        if (!VirtualFree((PVOID)(uintptr_t)p, next - p, MEM_DECOMMIT)) {
            result = UC_ERR_ARG;
            break;
        }
        region_remove(p, next - p);
        p = next;
    }
    common_errors_restore(saved);
    return result;
}

void memory_script_close(struct runtime_instance *owner)
{
    common_errors_t saved = common_errors_save();
    for (;;) {
        gaddr_t base = 0;
        size_t size = 0;
        bool found = false;
        AcquireSRWLockShared(&region_lock);
        for (script_reservation_t *item = script_reservations; item != NULL; item = item->next) {
            if (item->owner == owner) {
                base = item->base;
                size = item->size;
                found = true;
                break;
            }
        }
        ReleaseSRWLockShared(&region_lock);
        if (!found)
            break;
        if (!VirtualFree((PVOID)(uintptr_t)base, 0, MEM_RELEASE))
            common_failure_fatal(&(common_failure_t){.operation = "VirtualFree", .status = GetLastError(),
                .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE, .address = base, .size = size});
        memory_script_released(base, size);
        region_remove(base, size);
    }
    common_errors_restore(saved);
}


void memory_track_code(gaddr_t p, size_t n)
{
    gaddr_t page = p & ~(gaddr_t)(g_page_size - 1);
    gaddr_t end = (p + n + g_page_size - 1) & ~(gaddr_t)(g_page_size - 1);
    while (page < end) {
        MEMORY_BASIC_INFORMATION info = {0};
        NTSTATUS status = common_query_memory((const void *)page, &info);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status, .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED, .address = page, .size = g_page_size, .transferred = 0});
        gaddr_t run_end = (gaddr_t)info.BaseAddress + info.RegionSize;
        if (run_end > end)
            run_end = end;
        /* Windows 区段不含后端登记边界；逐个保留已登记块、提交连续缺口。 */
        while (page < run_end) {
            region_info_t existing = {0};
            if (region_lookup(page, &existing)) {
                gaddr_t block_end = existing.base + existing.size;
                page = block_end < run_end ? block_end : run_end;
                continue;
            }
            gaddr_t gap_end = page + g_page_size;
            while (gap_end < run_end && !region_lookup(gap_end, &existing))
                gap_end += g_page_size;
            if (info.State == MEM_COMMIT && memory_has_x(info.Protect)) {
                bool image = info.Type == MEM_IMAGE;
                if (!image)
                    memory_protect_host(page, gap_end - page, memory_host_protection(info.Protect));
                region_track(page, gap_end - page, image);
            }
            page = gap_end;
        }
    }
}
bool memory_add_mapped(uintptr_t base, size_t size)
{
    /* 视图各段按系统页实际保护登记：带 X 的页撤 X 后登记 current_x，其余页登记为不可执行 guest。 */
    bool removed = false;
    gaddr_t page = base;
    gaddr_t end = base + size;
    while (page < end) {
        MEMORY_BASIC_INFORMATION info;
        NTSTATUS status = common_query_memory((const void *)page, &info);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status, .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED, .address = page, .size = g_page_size, .transferred = 0});
        gaddr_t run_end = (gaddr_t)info.BaseAddress + info.RegionSize;
        if (run_end > end)
            run_end = end;
        bool x = info.State == MEM_COMMIT && memory_has_x(info.Protect);
        if (x) {
            memory_protect_host(page, run_end - page, memory_host_protection(info.Protect));
            removed = true;
        }
        region_add(page, run_end - page, x);
        page = run_end;
    }
    return removed;
}
