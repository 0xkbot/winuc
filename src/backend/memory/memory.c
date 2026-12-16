/* memory：保护转换、NX 结果消费与脚本 reservation 归属。
 * 契约见 memory.h、docs/design/memory.md 与 docs/handlers.md#内存-api-与写入归档；同原型 HOOK 在 memory_hook.c。 */
#include "memory.h"
#include "region.h"
#if defined(UC_WIN_NATIVE64)
#include "backend/runtime/context/context_native.h"
#endif

enum { BASE_MASK = 0xFF };

bool memory_has_x(DWORD p)
{
    DWORD base = p & BASE_MASK;
    return base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

DWORD memory_host_protection(DWORD p)
{
    DWORD flags = p & ~((DWORD)BASE_MASK | PAGE_TARGETS_NO_UPDATE);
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

void memory_protect_host(gaddr_t p, uint64_t n, DWORD protection)
{
    gaddr_t base = p;
    uint64_t size = n;
    ULONG previous = 0;
    NTSTATUS status = common_protect_guest(&base, &size, protection, &previous);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtProtectVirtualMemory", .status = (uint32_t)status,
                                                 .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                                                 .address = p, .size = n});
}

bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection)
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
            if (x)
                removed |= memory_track_code(p, next - p);
        }
        p = next;
    }
    return removed;
}

#if !defined(UC_WIN_NATIVE64)
typedef struct script_reservation {
    gaddr_t base;                   /* 实际保留基址；map 写，close/release 消费。 */
    uint64_t size;                  /* 实际保留范围，不复制页提交或保护状态。 */
    struct runtime_instance *owner; /* map 调用方；close 按身份定位自有资源。 */
    struct script_reservation *next;
} script_reservation_t;

/* Sole reservation ownership list; region_lock protects metadata only. */
static script_reservation_t *script_reservations;

static void script_reservation_add(struct runtime_instance *owner, gaddr_t base, uint64_t size)
{
    script_reservation_t *record = common_alloc(sizeof(*record));
    record->base = base;
    record->size = size;
    record->owner = owner;
    AcquireSRWLockExclusive(&region_lock);
    record->next = script_reservations;
    script_reservations = record;
    ReleaseSRWLockExclusive(&region_lock);
}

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

void memory_script_released(gaddr_t base, uint64_t size)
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

uc_err memory_script_map(struct runtime_instance *owner, gaddr_t address, uint64_t size, uint32_t perms)
{
    common_errors_t saved = common_errors_save();
    uc_err result = UC_ERR_OK;
    gaddr_t end = address + size;
    DWORD guest = memory_uc_protection(perms);
    for (gaddr_t p = address; p < end;) {
        gaddr_t next = end, reserved_base = 0;
        uint64_t reserved_size = 0;
        bool existing = script_reservation_segment(owner, p, end, &next);
        if (!existing) {
            gaddr_t mask = (gaddr_t)g_allocation_granularity - 1;
            gaddr_t start = p & ~mask;
            gaddr_t reserved_end = (next + mask) & ~mask;
            reserved_size = reserved_end - start;
            gaddr_t allocated = start;
            uint64_t reserve = reserved_size;
            NTSTATUS status = common_allocate_guest(&allocated, &reserve, MEM_RESERVE, PAGE_NOACCESS);
            if (status != 0) {
                result = UC_ERR_MAP;
                break;
            }
            reserved_base = allocated;
            script_reservation_add(owner, reserved_base, reserved_size);
        }
        gaddr_t committed = p;
        uint64_t commit = next - p;
        NTSTATUS status = common_allocate_guest(&committed, &commit, MEM_COMMIT, guest);
        if (status != 0) {
            if (!existing) {
                gaddr_t released = reserved_base;
                uint64_t release_size = 0;
                NTSTATUS released_status = common_free_guest(&released, &release_size, MEM_RELEASE);
                if (released_status != 0)
                    common_failure_fatal(&(common_failure_t){.operation = "NtFreeVirtualMemory", .status = (uint32_t)released_status,
                        .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                        .address = reserved_base, .size = reserved_size});
                memory_script_released(reserved_base, reserved_size);
            }
            result = UC_ERR_MAP;
            break;
        }
        if (memory_has_x(guest))
            memory_protect_host(p, next - p, memory_host_protection(guest));
        region_add(p, next - p, (perms & UC_PROT_EXEC) != 0);
        p = next;
    }
    common_errors_restore(saved);
    return result;
}

uc_err memory_script_allocate(struct runtime_instance *owner, gaddr_t *address, uint64_t size, uint32_t perms)
{
    common_errors_t saved = common_errors_save();
    uint64_t allocated_size = size;
    DWORD guest = memory_uc_protection(perms);
    NTSTATUS status = common_allocate_guest(address, &allocated_size, MEM_RESERVE | MEM_COMMIT, guest);
    if (status != 0) {
        common_failure_record(&(common_failure_t){.operation = "NtAllocateVirtualMemory", .status = (uint32_t)status});
        common_errors_restore(saved);
        return UC_ERR_MAP;
    }
    script_reservation_add(owner, *address, allocated_size);
    if (memory_has_x(guest))
        memory_protect_host(*address, allocated_size, memory_host_protection(guest));
    region_add(*address, allocated_size, (perms & UC_PROT_EXEC) != 0);
    common_errors_restore(saved);
    return UC_ERR_OK;
}

uc_err memory_script_unmap(gaddr_t address, uint64_t size)
{
    common_errors_t saved = common_errors_save();
    uc_err result = UC_ERR_OK;
    gaddr_t end = address + size;
    for (gaddr_t p = address; p < end;) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        if (common_query_guest(p, &info) != 0) {
            result = UC_ERR_ARG;
            break;
        }
        gaddr_t next = info.BaseAddress + info.RegionSize;
        if (next > end)
            next = end;
        gaddr_t released = p;
        uint64_t release_size = next - p;
        if (common_free_guest(&released, &release_size, MEM_DECOMMIT) != 0) {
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
        uint64_t size = 0;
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
        gaddr_t released = base;
        uint64_t release_size = 0;
        NTSTATUS status = common_free_guest(&released, &release_size, MEM_RELEASE);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtFreeVirtualMemory", .status = (uint32_t)status,
                .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE, .address = base, .size = size});
        memory_script_released(base, size);
        region_remove(base, size);
    }
    common_errors_restore(saved);
}

#else
/* reservation 记录由 HOST 私有堆取得；原生路径只通知同一所有者撤销记录。 */
extern void memory_script_released_host(gaddr_t base, uint64_t size) __asm__("memory_script_released");

void memory_script_released(gaddr_t base, uint64_t size)
{
    const uint32_t arguments[] = {(uint32_t)base, (uint32_t)(base >> 32),
        (uint32_t)size, (uint32_t)(size >> 32)};
    context_native_call32((uint32_t)(uintptr_t)memory_script_released_host, arguments, sizeof(arguments));
}
#endif

bool memory_track_code(gaddr_t p, uint64_t n)
{
    bool removed = false;
    gaddr_t page = p & ~(gaddr_t)(g_page_size - 1);
    gaddr_t end = (p + n + g_page_size - 1) & ~(gaddr_t)(g_page_size - 1);
    while (page < end) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        NTSTATUS status = common_query_guest(page, &info);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status, .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED, .address = page, .size = g_page_size, .transferred = 0});
        gaddr_t run_end = info.BaseAddress + info.RegionSize;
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
                if (!image) {
                    memory_protect_host(page, gap_end - page, memory_host_protection(info.Protect));
                    removed = true;
                }
                region_track(page, gap_end - page, image);
            }
            page = gap_end;
        }
    }
    return removed;
}
/* 查询实际区段并仅撤该段的 X；调用者决定本次是否发布 region。 */
static uint64_t mapped_segment(gaddr_t page, gaddr_t end, DWORD *protection)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    NTSTATUS status = common_query_guest(page, &info);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory", .status = (uint32_t)status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE, .address = page, .size = g_page_size});
    gaddr_t run_end = info.BaseAddress + info.RegionSize;
    if (run_end > end)
        run_end = end;
    *protection = info.State == MEM_COMMIT ? info.Protect : 0;
    if (memory_has_x(*protection))
        memory_protect_host(page, run_end - page, memory_host_protection(info.Protect));
    return run_end - page;
}

bool memory_add_mapped(gaddr_t base, uint64_t size)
{
    bool removed = false;
    for (gaddr_t page = base; page < base + size;) {
        DWORD protection = 0;
        uint64_t length = mapped_segment(page, base + size, &protection);
        bool x = memory_has_x(protection);
        region_add(page, length, x);
        removed |= x;
        page += length;
    }
    return removed;
}

#if !defined(UC_WIN_NATIVE64)
/* 仅 loader 的本次构造拥有；实际原保护用于成功发布 X 或失败释放我方 NX。 */
struct memory_mapping {
    gaddr_t base;
    uint64_t size;
    DWORD protection;
    memory_mapping_t *next;
};

memory_mapping_t *memory_mapping_prepare(gaddr_t base, uint64_t size)
{
    memory_mapping_t *head = NULL;
    memory_mapping_t **tail = &head;
    for (gaddr_t page = base; page < base + size;) {
        memory_mapping_t *item = common_alloc(sizeof(*item));
        item->base = page;
        item->size = mapped_segment(page, base + size, &item->protection);
        *tail = item;
        tail = &item->next;
        page += item->size;
    }
    return head;
}

void memory_mapping_publish(memory_mapping_t *mapping)
{
    while (mapping != NULL) {
        memory_mapping_t *next = mapping->next;
        region_add(mapping->base, mapping->size, memory_has_x(mapping->protection));
        common_free(mapping);
        mapping = next;
    }
}

void memory_mapping_discard(memory_mapping_t *mapping)
{
    while (mapping != NULL) {
        memory_mapping_t *next = mapping->next;
        if (memory_has_x(mapping->protection))
            memory_protect_host(mapping->base, mapping->size, mapping->protection | PAGE_TARGETS_NO_UPDATE);
        common_free(mapping);
        mapping = next;
    }
}

#endif
