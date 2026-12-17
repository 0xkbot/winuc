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

/* ---------------------------------------------------------------- 代码一致性（docs/design/translation.md#代码一致性） */

bool runtime_code_matches(uint64_t pc,
    const uint8_t *source, size_t size)
{
    if (size == 0)
        return true;
    uint64_t page = pc & ~(uint64_t)(g_page_size - 1);
    uint64_t last = (pc + size - 1) & ~(uint64_t)(g_page_size - 1);
    for (;;) {
        if (!(page_permissions(page) & UC_PROT_EXEC))
            return false;
        if (page == last)
            break;
        page += g_page_size;
    }
#if !defined(_WIN64)
    if (pc + size - 1 > UINTPTR_MAX) {
        void *current = __builtin_alloca(size);
        common_copy_fault_t fault = {0};
        return common_copy_guest((uintptr_t)current, pc, size, &fault) &&
               memcmp(current, source, size) == 0;
    }
#endif
    __try {
        return memcmp((const void *)(uintptr_t)pc, source, size) == 0;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                    ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

/* ---------------------------------------------------------------- 原接口访存（docs/design/memory.md#接管内存接口） */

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
    common_errors_t saved = common_errors_save();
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
        }
        if (write && status == 0) {
#if defined(_WIN64)
            typedef NTSTATUS (NTAPI *flush_t)(HANDLE, PVOID, SIZE_T);
            status = ((flush_t)(uintptr_t)g_native_nt.flush)((HANDLE)-1, (PVOID)(uintptr_t)(address + done), part);
#else
            const uint64_t flush[] = {UINT64_MAX, address + done, part};
            common_native_call_frame_t bridge = {0};
            status = (NTSTATUS)common_native_call64(g_native_nt.flush, flush, 3, &bridge);
#endif
        }
        if (status != 0)
            break;
        done += part;
    }
    common_errors_restore(saved);
    if (status != 0 || done != size)
        return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
    return UC_ERR_OK;
}

/* ---------------------------------------------------------------- 定制内存接口（docs/design/memory.md#接管内存接口） */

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
    common_errors_t saved = common_errors_save();
    ULONG old = 0;
    gaddr_t requested = address;
    uint64_t length = size;
    NTSTATUS status = common_protect_guest(&requested, &length, guest, &old);
    common_errors_restore(saved);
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
