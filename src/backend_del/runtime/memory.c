/* Unicorn 内存接口、TLB 页权限与代码一致性适配；状态归实例和 memory/region。 */
#include "runtime_int.h"
#include "backend/memory/memory.h"
#include "backend/memory/region.h"
#include "backend/handlers/time/h_time.h"
#include <stdlib.h>
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "uc_priv.h"
#pragma clang diagnostic pop

/* ---------------------------------------------------------------- 真实地址访存 */

static int page_permissions(uint64_t page)
{
    MEMORY_BASIC_INFORMATION64 info;
    ZeroMemory(&info, sizeof(info));
    if (common_query_guest(page, &info) != 0)
        return 0;
    DWORD base = info.Protect & 0xFF;
    if (info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) || base == PAGE_NOACCESS)
        return 0;
    int prot = 1; /* PAGE_READ */
    if (base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
        base == PAGE_EXECUTE_WRITECOPY)
        prot |= 2; /* PAGE_WRITE */
    region_info_t region;
    if (region_lookup((gaddr_t)page, &region) && region.current_x)
        prot |= 4; /* PAGE_EXEC */
    return prot;
}

int runtime_tlb_page(uint64_t page, bool *redirect)
{
    *redirect = page == TIME_SHARED_PAGE || runtime_teb_page(page);
#if !defined(_WIN64)
    *redirect = *redirect || page > UINTPTR_MAX;
#endif
    return page_permissions(page);
}

/* ---------------------------------------------------------------- 实际变更通知（docs/design/runtime/translation.md#跨实例变更与所有权） */

typedef struct runtime_cache_event {
    struct runtime_cache_event *next;
    uint64_t begin, end;
    size_t readers;
    bool all;
} runtime_cache_event_t;

static SRWLOCK cache_lock = SRWLOCK_INIT;
static runtime_instance_t *cache_instances;
static runtime_cache_event_t *cache_head, *cache_tail;

/* The lock protects event links/cursors. Only the prefix consumed by every
 * registered Uc can be released; freeing happens after the leaf lock. */
static runtime_cache_event_t *cache_retire(void)
{
    runtime_cache_event_t *retired = cache_head;
    runtime_cache_event_t *last = NULL;
    while (cache_head != NULL && cache_head->readers == 0) {
        last = cache_head;
        cache_head = cache_head->next;
    }
    if (last == NULL)
        return NULL;
    last->next = NULL;
    if (cache_head == NULL)
        cache_tail = NULL;
    return retired;
}

static void cache_events_free(runtime_cache_event_t *events)
{
    while (events != NULL) {
        runtime_cache_event_t *next = events->next;
        common_free(events);
        events = next;
    }
}

void runtime_cache_attach(uc_engine *uc)
{
    runtime_instance_t *instance = uc->win;
    AcquireSRWLockExclusive(&cache_lock);
    instance->cache_uc = uc;
    instance->cache_next = cache_instances;
    cache_instances = instance;
    ReleaseSRWLockExclusive(&cache_lock);
}

uint32_t runtime_cache_set_thread(uc_engine *uc, uint32_t thread_id)
{
    AcquireSRWLockExclusive(&cache_lock);
    uint32_t previous = uc->win->cache_thread;
    uc->win->cache_thread = thread_id;
    ReleaseSRWLockExclusive(&cache_lock);
    return previous;
}

void runtime_cache_thread_detach(void)
{
    DWORD thread_id = GetCurrentThreadId();
    AcquireSRWLockExclusive(&cache_lock);
    for (runtime_instance_t *instance = cache_instances; instance != NULL; instance = instance->cache_next) {
        if (instance->cache_thread == thread_id)
            instance->cache_thread = 0;
    }
    ReleaseSRWLockExclusive(&cache_lock);
}

void runtime_cache_detach(runtime_instance_t *instance)
{
    AcquireSRWLockExclusive(&cache_lock);
    runtime_instance_t *previous = NULL;
    for (runtime_instance_t *current = cache_instances; current != NULL; current = current->cache_next) {
        if (current == instance) {
            if (previous != NULL)
                previous->cache_next = current->cache_next;
            else
                cache_instances = current->cache_next;
            for (runtime_cache_event_t *event = current->cache_pending; event != NULL; event = event->next)
                event->readers--;
            break;
        }
        previous = current;
    }
    runtime_cache_event_t *retired = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
    cache_events_free(retired);
}

void runtime_cache_sync(uc_engine *uc)
{
    runtime_instance_t *instance = uc->win;
    for (;;) {
        AcquireSRWLockExclusive(&cache_lock);
        runtime_cache_event_t *event = instance->cache_pending;
        if (event == NULL) {
            ReleaseSRWLockExclusive(&cache_lock);
            return;
        }
        uint64_t begin = event->begin;
        uint64_t end = event->end;
        bool all = event->all;
        instance->cache_pending = event->next;
        event->readers--;
        runtime_cache_event_t *retired = cache_retire();
        ReleaseSRWLockExclusive(&cache_lock);
        cache_events_free(retired);
        if (all)
            uc->tb_flush(uc);
        else
            uc->uc_invalidate_tb(uc, begin, end - begin);
        uc->tcg_flush_tlb(uc);
    }
}

static void cache_publish(uint64_t begin, uint64_t end, bool all)
{
    runtime_cache_event_t *event = common_alloc(sizeof(*event));
    *event = (runtime_cache_event_t){.begin = begin, .end = end, .all = all};
    DWORD thread_id = GetCurrentThreadId();
    AcquireSRWLockExclusive(&cache_lock);
    if (cache_tail != NULL)
        cache_tail->next = event;
    else
        cache_head = event;
    cache_tail = event;
    for (runtime_instance_t *instance = cache_instances; instance != NULL; instance = instance->cache_next) {
        if (instance->cache_pending == NULL)
            instance->cache_pending = event;
        event->readers++;
        /* This only sets UC's existing asynchronous exit flags. The owner
         * consumes the request after releasing this metadata lock. */
        if (instance->cache_thread != 0 && instance->cache_thread != thread_id)
            cpu_exit(instance->cache_uc->cpu);
    }
    runtime_cache_event_t *retired = cache_retire();
    ReleaseSRWLockExclusive(&cache_lock);
    cache_events_free(retired);
    runtime_execution_t *execution = runtime_current_execution;
    if (execution != NULL)
        runtime_cache_sync(execution->uc);
}

void runtime_cache_invalidate(uint64_t address, uint64_t size)
{
    if (size != 0)
        cache_publish(address, address + size, false);
}

void runtime_cache_flush(void)
{
    cache_publish(0, 0, true);
}

/* ---------------------------------------------------------------- 原接口访存（docs/design/memory/memory.md#接管内存接口） */

/* R/W and region X share one accessibility view for public memory APIs. */
static uint32_t view_perms(const MEMORY_BASIC_INFORMATION64 *info, bool executable)
{
    DWORD base = info->Protect & 0xFF;
    if (info->State != MEM_COMMIT || (info->Protect & PAGE_GUARD) || base == PAGE_NOACCESS)
        return 0;
    uint32_t perms = UC_PROT_READ;
    if (base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
        base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY)
        perms |= UC_PROT_WRITE;
    if (executable)
        perms |= UC_PROT_EXEC;
    return perms;
}

static uc_err view_check(uint64_t address, size_t size, uint32_t prot)
{
    for (gaddr_t page = address & ~(gaddr_t)(g_page_size - 1); page < address + size; page += g_page_size) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        region_info_t region = {0};
        bool executable = prot == UC_PROT_EXEC && region_lookup(page, &region) && region.current_x;
        uint32_t available = common_query_guest(page, &info) == 0 ? view_perms(&info, executable) : 0;
        if (available & prot)
            continue;
        switch (prot) {
        case UC_PROT_READ: return UC_ERR_READ_PROT;
        case UC_PROT_WRITE: return UC_ERR_WRITE_PROT;
        case UC_PROT_EXEC: return UC_ERR_FETCH_PROT;
        }
    }
    return UC_ERR_OK;
}

uc_err runtime_mem_access(uc_engine *uc, uint64_t address, uint32_t prot, void *bytes, size_t size, bool write)
{
    if (prot != 0) {
        uc_err err = view_check(address, size, prot);
        if (err != UC_ERR_OK)
            return err;
    }
    size_t done = 0;
    NTSTATUS status = 0;
    while (done < size) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        status = common_query_guest(address + done, &info);
        if (status != 0)
            break;
        uint64_t available = info.BaseAddress + info.RegionSize - (address + done);
        size_t part = available < size - done ? (size_t)available : size - done;
        DWORD base = info.Protect & 0xFF;
        bool writable = base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
            base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
        bool readable = base != PAGE_NOACCESS && base != PAGE_EXECUTE;
        bool changed = (info.Protect & PAGE_GUARD) != 0 || !(write ? writable : readable);
        gaddr_t changed_address = address + done;
        uint64_t changed_size = part;
        ULONG previous = 0;
        if (changed) {
            DWORD allocation = info.AllocationProtect & 0xFF;
            bool copy_on_write = info.Type == MEM_MAPPED && allocation != PAGE_READWRITE &&
                allocation != PAGE_EXECUTE_READWRITE;
            DWORD access = write ? (copy_on_write ? PAGE_WRITECOPY : PAGE_READWRITE) : PAGE_READONLY;
            status = common_protect_guest(&changed_address, &changed_size, access, &previous);
            if (status != 0)
                break;
        }
        gaddr_t guest = address + done;
        gaddr_t buffer = (uintptr_t)((uint8_t *)bytes + done);
        common_copy_fault_t fault = {0};
        __try {
            if (!common_copy_guest(write ? guest : buffer, write ? buffer : guest, part, &fault))
                status = fault.status;
        } __finally {
            if (changed) {
                ULONG discarded = 0;
                ULONG restore = previous;
                if (memory_has_x(restore))
                    restore |= PAGE_TARGETS_NO_UPDATE;
                NTSTATUS restored = common_protect_guest(&changed_address, &changed_size, restore, &discarded);
                if (restored != 0)
                    common_failure_fatal(&(common_failure_t){.operation = "script_restore_protection",
                        .status = (uint32_t)restored, .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
                        .address = changed_address, .size = changed_size});
            }
            if (write) {
                /* The copy may have changed a prefix even when it failed.
                 * Invalidation reads no guest bytes and survives a later flush failure. */
                if (info.Type == MEM_MAPPED)
                    runtime_cache_flush();
                else
                    runtime_cache_invalidate(guest, part);
                if (uc->init_done)
                    runtime_cache_sync(uc);
            }
        }
        if (write && status == 0) {
#if defined(_WIN64)
            typedef NTSTATUS (NTAPI *flush_t)(HANDLE, PVOID, SIZE_T);
            status = ((flush_t)(uintptr_t)g_native_nt.flush)((HANDLE)-1, (PVOID)(uintptr_t)(address + done), part);
#else
            const uint64_t flush[] = {UINT64_MAX, address + done, part};
            status = (NTSTATUS)common_native_call64(g_native_nt.flush, flush, 3);
#endif
        }
        if (status != 0)
            break;
        done += part;
    }
    if (status != 0 || done != size)
        return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
    return UC_ERR_OK;
}

/* ---------------------------------------------------------------- 定制内存接口（docs/design/memory/memory.md#接管内存接口） */

/* A lazy instance has no TLB yet; active instances consume the actual mutation now. */
static void memory_sync(uc_engine *uc)
{
    uint64_t version = atomic_load_explicit(&region_version, memory_order_acquire);
    if (uc->init_done)
        uc->tcg_flush_tlb(uc);
    uc->win->region_version = version;
}

uc_err runtime_mem_map(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms)
{
    uc_err error = memory_script_map(uc->win, (gaddr_t)address, size, perms);
    memory_sync(uc);
    return error;
}

uc_err runtime_mem_protect(uc_engine *uc, uint64_t address, uint64_t size, uint32_t perms)
{
    DWORD guest = memory_uc_protection(perms);
    ULONG old = 0;
    gaddr_t requested = address;
    uint64_t length = size;
    NTSTATUS status = common_protect_guest(&requested, &length, guest, &old);
    if (status != 0)
        return UC_ERR_ARG;
    memory_commit_protection((gaddr_t)address, size, guest);
    memory_sync(uc);
    return UC_ERR_OK;
}

uc_err runtime_mem_unmap(uc_engine *uc, uint64_t address, uint64_t size)
{
    uc_err error = memory_script_unmap((gaddr_t)address, size);
    memory_sync(uc);
    return error;
}

uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions, uint32_t *count)
{
    size_t n = 0;
    region_info_t *blocks = region_snapshot(&n);
    /* Caller releases this array through uc_free, using Unicorn's allocator. */
    size_t capacity = n ? n : 1, used = 0;
    uc_mem_region *out = calloc(capacity, sizeof(*out));
    if (out == NULL) {
        common_free(blocks);
        return UC_ERR_NOMEM;
    }
    for (size_t i = 0; i < n; i++) {
        gaddr_t end = blocks[i].base + blocks[i].size;
        for (gaddr_t p = blocks[i].base; p < end;) {
            MEMORY_BASIC_INFORMATION64 info = {0};
            NTSTATUS status = common_query_guest(p, &info);
            if (status != 0)
                common_failure_fatal(&(common_failure_t){.operation = "NtQueryVirtualMemory",
                    .status = (uint32_t)status, .present = COMMON_FAILURE_ADDRESS, .address = p});
            gaddr_t next = info.BaseAddress + info.RegionSize;
            if (next > end)
                next = end;
            uint32_t perms = view_perms(&info, blocks[i].current_x);
            if (used == capacity) {
                capacity *= 2;
                uc_mem_region *grown = realloc(out, capacity * sizeof(*out));
                if (grown == NULL) {
                    free(out);
                    common_free(blocks);
                    return UC_ERR_NOMEM;
                }
                out = grown;
            }
            out[used++] = (uc_mem_region){.begin = p, .end = next - 1, .perms = perms};
            p = next;
        }
    }
    common_free(blocks);
    *regions = out;
    *count = (uint32_t)used;
    return UC_ERR_OK;
}
