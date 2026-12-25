#include "../runtime.h"
#include "../context/context_teb.h"
#include "backend/runtime/wow64/runtime.h"
#include <stdlib.h>

static uint32_t view_perms(DWORD state, DWORD protection, region_execute_t executable)
{
    if (state != MEM_COMMIT || (protection & (PAGE_GUARD | PAGE_NOACCESS))) return 0;
    if (executable == REGION_EXECUTE_ONLY) return UC_PROT_EXEC;
    uint32_t perms = executable == REGION_EXECUTE_READABLE ? UC_PROT_EXEC : 0;
    if (memory_protection_readable(protection)) perms |= UC_PROT_READ;
    if (protection & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_WRITE;
    return perms;
}

enum {
#if defined(_WIN64)
    TEB_REDIRECT_PAGES = 2
#else
    TEB_REDIRECT_PAGES = 3
#endif
};

static void teb_redirect_pages(gaddr_t * pages)
{
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
    gaddr_t mask = ~(uint64_t)(g_page_size - 1);
    pages[0] = teb & mask;
#if defined(_WIN64)
    pages[1] = (teb + CONTEXT_TEB64_LAST_FIELD) & mask;
#else
    gaddr_t teb64 = wow64_teb64_address(teb);
    pages[1] = teb64 & mask;
    pages[2] = (teb64 + CONTEXT_TEB64_LAST_FIELD) & mask;
#endif
}

static bool includes_page(const gaddr_t * pages, unsigned count, gaddr_t page)
{
    for (unsigned i = 0; i < count; ++i)
        if (pages[i] == page) return true;
    return false;
}

bool runtime_teb_page(gaddr_t page)
{
    gaddr_t pages[TEB_REDIRECT_PAGES] = {0};
    teb_redirect_pages(pages);
    return includes_page(pages, ARRAYSIZE(pages), page);
}

static uint64_t redirect_segment(gaddr_t address, uint64_t size, bool * redirect)
{
    gaddr_t mask = ~(uint64_t)(g_page_size - 1);
    gaddr_t pages[1 + TEB_REDIRECT_PAGES] = {TIME_SHARED_PAGE};
    teb_redirect_pages(pages + 1);
    gaddr_t page = address & mask;
    *redirect = includes_page(pages, ARRAYSIZE(pages), page);
    uint64_t length = size;
    if (*redirect) {
        length = g_page_size - (address - page);
        while (length < size && includes_page(pages, ARRAYSIZE(pages), address + length))
            length += g_page_size;
        if (length > size) length = size;
    } else {
        for (unsigned i = 0; i < ARRAYSIZE(pages); ++i)
            if (pages[i] > address && pages[i] - address < length) length = pages[i] - address;
    }
    return length;
}

static runtime_memory_view_t memory_view_query(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 * info, region_execute_t * current_x)
{
    bool managed = false;
    uint64_t length = 0;
#if !defined(_WIN64)
    if (address > UINTPTR_MAX) {
        NTSTATUS status = wow64_query_memory_segment(address, info, &length, &managed, current_x);
        if (status < 0)
            common_failure_fatal("runtime_failure operation=NtQueryVirtualMemory status=0x%08x", (unsigned)status);
    } else
#endif
    {
        memory_query_information(address, info);
        length = info->RegionSize - (address - info->BaseAddress);
        length = region_access_segment(address, length, &managed, current_x);
    }
    runtime_memory_view_t view = {.base = address,
        .rw = view_perms(info->State, info->Protect, REGION_EXECUTE_NONE)};
    view.size = redirect_segment(address, length, &view.redirect);
    if (info->State != MEM_COMMIT) view.page = RUNTIME_PAGE_UNCOMMITTED;
    else if (info->Protect & PAGE_GUARD) view.page = RUNTIME_PAGE_GUARD;
    else if ((info->Protect & 0xffu) == PAGE_EXECUTE) view.page = RUNTIME_PAGE_EXECUTE_ONLY;

    if (!managed) view.fetch = RUNTIME_FETCH_NATIVE;
    else if (view.page == RUNTIME_PAGE_GUARD) view.fetch = RUNTIME_FETCH_WINDOWS;
    else if (view.page == RUNTIME_PAGE_UNCOMMITTED || (info->Protect & PAGE_NOACCESS)
             || *current_x == REGION_EXECUTE_NONE)
        view.fetch = RUNTIME_FETCH_FAULT;
    else view.fetch = RUNTIME_FETCH_EMULATE;
    return view;
}

runtime_memory_view_t runtime_memory_query(gaddr_t address)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    region_execute_t current_x = REGION_EXECUTE_NONE;
    return memory_view_query(address, &info, &current_x);
}

#if !defined(_WIN64)
static bool teb64_offset(gaddr_t address, unsigned size, gaddr_t teb64, unsigned * offset)
{
    gaddr_t last = (teb64 + CONTEXT_TEB64_LAST_FIELD) | (g_page_size - 1);
    if (address < teb64 || address > last || size - 1 > last - address) return false;
    *offset = (unsigned)(address - teb64);
    return true;
}
#endif

uint64_t runtime_redirect_read(uint64_t address, unsigned size)
{
    if (address >= TIME_SHARED_PAGE && address - TIME_SHARED_PAGE < g_page_size)
        return time_shared_read(address - TIME_SHARED_PAGE, size);
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
#if !defined(_WIN64)
    unsigned offset64 = 0;
    if (teb64_offset(address, size, wow64_teb64_address(teb), &offset64)) {
        runtime_host_tls_t * tls = common_thread_tls();
        context_thread_env_t * env = &tls->context;
        return wow64_context_teb_read(&env->views, &env->wow64, offset64, size);
    }
#endif
    uint64_t value = 0;
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) value |= runtime_redirect_read(address + i, 1) << (i * 8);
        return value;
    }
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    gaddr_t offset = address - teb;
#if defined(_WIN64)
    int saved = context_teb_saved_offset(offset, true);
    unsigned root_offset = 0x58;
#else
    if (offset < sizeof(uint32_t)) return ((const BYTE *)&env->views.guest_exception_list)[offset];
    int saved = context_teb_saved_offset(offset, false);
    unsigned root_offset = 0x2c;
#endif
    if (saved >= 0) return ((const BYTE *)&env->views.guest)[saved];
    if (offset >= root_offset && offset - root_offset < sizeof(void *)
        && (env->guest_tls.allocation || env->guest_tls.root_written))
        memcpy(&value, (const BYTE *)&env->guest_tls.root + (size_t)(offset - root_offset), 1);
    else runtime_memory_read(address, &value, 1);
    return value;
}

void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
#if !defined(_WIN64)
    unsigned offset64 = 0;
    if (teb64_offset(address, size, wow64_teb64_address(teb), &offset64)) {
        runtime_host_tls_t * tls = common_thread_tls();
        context_thread_env_t * env = &tls->context;
        wow64_context_teb_write(&env->views, &env->wow64, offset64, size, value);
        return;
    }
#endif
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) runtime_redirect_write(address + i, 1, value >> (i * 8));
        return;
    }
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    gaddr_t offset = address - teb;
#if defined(_WIN64)
    int saved = context_teb_saved_offset(offset, true);
    unsigned root_offset = 0x58;
#else
    if (offset < sizeof(uint32_t)) {
        ((BYTE *)&env->views.guest_exception_list)[offset] = (BYTE)value;
        return;
    }
    int saved = context_teb_saved_offset(offset, false);
    unsigned root_offset = 0x2c;
#endif
    if (saved >= 0) {
        ((BYTE *)&env->views.guest)[saved] = (BYTE)value;
        return;
    }
    if (offset >= root_offset && offset - root_offset < sizeof(void *)) {
        if (!env->guest_tls.allocation && !env->guest_tls.root_written) {
            uintptr_t root = 0;
            memcpy(&root, (const BYTE *)NtCurrentTeb() + root_offset, sizeof(root));
            env->guest_tls.root = root;
        }
        memcpy((BYTE *)&env->guest_tls.root + (size_t)(offset - root_offset), &value, 1);
        env->guest_tls.root_written = true;
    } else runtime_memory_write(address, &value, 1);
}

static memory_copy_result_t memory_copy(gaddr_t address, void * buffer, uint64_t length,
    bool write, DWORD temporary)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, length))
        return wow64_memory_copy(address, buffer, length, write, temporary);
#endif
    DWORD old = 0;
    if (temporary && !VirtualProtect((void *)(uintptr_t)address, (SIZE_T)length, temporary, &old))
        return MEMORY_COPY_UNAVAILABLE;
    memory_copy_result_t result = MEMORY_COPY_FAULT;
    __try {
        __try {
            if (write) memcpy((void *)(uintptr_t)address, buffer, (size_t)length);
            else memcpy(buffer, (const void *)(uintptr_t)address, (size_t)length);
            result = MEMORY_COPY_COMPLETE;
        } __except(EXCEPTION_EXECUTE_HANDLER) { result = MEMORY_COPY_FAULT; }
    } __finally {
        if (temporary) {
            DWORD ignored = 0;
            if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)length,
                old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0), &ignored))
                common_failure_fatal("runtime_failure operation=VirtualProtect(mem restore) error=%u", (unsigned)GetLastError());
        }
    }
    return result;
}

static bool memory_flush_written(gaddr_t address, uint64_t size)
{
#if !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, size)) return wow64_flush_instruction_cache(address, size) >= 0;
#endif
    return FlushInstructionCache(GetCurrentProcess(), (const void *)(uintptr_t)address, (SIZE_T)size) != 0;
}

uc_err runtime_mem_access(uc_engine * uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write)
{
    BYTE * buffer = bytes;
    for (uint64_t end = address + size; address < end;) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        region_execute_t current_x = REGION_EXECUTE_NONE;
        runtime_memory_view_t view = memory_view_query(address, &info, &current_x);
        uint64_t length = view.size < end - address ? view.size : end - address;
        uint32_t perms = view_perms(info.State, info.Protect, current_x);
        if (prot && (perms & prot) != prot)
            return prot == UC_PROT_WRITE ? UC_ERR_WRITE_PROT
                : prot == UC_PROT_EXEC ? UC_ERR_FETCH_PROT : UC_ERR_READ_PROT;
        if (info.State != MEM_COMMIT) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        DWORD required = write ? UC_PROT_WRITE : UC_PROT_READ;
        DWORD temporary = 0;
        if (!prot && (view.rw & required) != required) {
            temporary = write ? (info.Type == MEM_MAPPED || info.Type == MEM_IMAGE)
                && !(info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) ? PAGE_WRITECOPY : PAGE_READWRITE : PAGE_READONLY;
        }
        memory_copy_result_t copied = memory_copy(address, buffer, length, write, temporary);
        if (write && copied != MEMORY_COPY_UNAVAILABLE) {
            runtime_cache_invalidate(address, length);
            runtime_cache_sync(uc);
            if (!memory_flush_written(address, length)) return UC_ERR_WRITE_UNMAPPED;
        }
        if (copied != MEMORY_COPY_COMPLETE) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        address += length; buffer += (size_t)length;
    }
    return UC_ERR_OK;
}

uc_err runtime_mem_map(uc_engine * uc, uint64_t address, uint64_t size, uint32_t perms)
{ return memory_script_map(uc, address, size, perms); }
uc_err runtime_mem_protect(uc_engine * uc, uint64_t address, uint64_t size, uint32_t perms)
{
    (void)uc;
    DWORD old = 0, protection = memory_uc_protection(perms);
    if (!memory_protect_range(address, size, protection, &old)) return UC_ERR_ARG;
    uint64_t begin = address & ~(uint64_t)(g_page_size - 1);
    uint64_t end = (address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    memory_commit_protection(begin, end - begin, protection);
    return UC_ERR_OK;
}
uc_err runtime_mem_unmap(uc_engine * uc, uint64_t address, uint64_t size)
{ (void)uc; return memory_script_unmap(address, size); }

uc_err runtime_mem_regions(uc_engine * uc, uc_mem_region ** regions, uint32_t * count)
{
    uint64_t blocks = 0;
    region_info_t * snapshot = region_snapshot(uc_win_guest_is_amd64(uc), &blocks);
    uint32_t used = 0, capacity = 16;
    uc_mem_region * result = malloc(capacity * sizeof(*result));
    if (!result) { common_free(snapshot); return UC_ERR_NOMEM; }
    for (uint64_t i = 0; i < blocks; ++i) {
        const region_info_t * block = &snapshot[i];
        for (gaddr_t p = block->base, end = p + block->size; p < end;) {
            MEMORY_BASIC_INFORMATION64 info = {0};
            memory_query_information(p, &info);
            gaddr_t stop = info.BaseAddress + info.RegionSize;
            if (stop > end) stop = end;
            if (used == capacity) {
                capacity *= 2;
                uc_mem_region * grown = realloc(result, capacity * sizeof(*result));
                if (!grown) { free(result); common_free(snapshot); return UC_ERR_NOMEM; }
                result = grown;
            }
            result[used++] = (uc_mem_region){p, stop - 1, view_perms(info.State, info.Protect, block->current_x)};
            p = stop;
        }
    }
    common_free(snapshot);
    *regions = result; *count = used;
    return UC_ERR_OK;
}
