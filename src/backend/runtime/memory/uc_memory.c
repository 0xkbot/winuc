#include "../runtime.h"
#include <stdlib.h>
#include "platform.h"
#if !defined(_WIN64)
#include "../wow64/wow64.h"
#endif
#if defined(WINUC_WOW64_NATIVE)
/* 只在公开内存HOST低栈帧使用；GUEST元数据发布调用原native函数。 */
void runtime_cache_invalidate_host(uint64_t address, uint64_t size);
#endif

static uint32_t view_perms(DWORD state, DWORD protection, bool executable)
{
    if (state != MEM_COMMIT || (protection & (PAGE_GUARD | PAGE_NOACCESS))) return 0;
    uint32_t perms = executable ? UC_PROT_EXEC : 0;
    if (protection & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
        | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_READ;
    if (protection & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_WRITE;
    return perms;
}

static void teb_addresses(gaddr_t *teb32, gaddr_t *teb64)
{
#if defined(WINUC_WOW64_NATIVE)
    *teb64 = (uintptr_t)NtCurrentTeb();
    int32_t displacement = 0;
    memcpy(&displacement, (const BYTE *)(uintptr_t)*teb64 + 0x180c, 4);
    *teb32 = *teb64 + displacement;
#elif defined(WINUC_WOW64)
    *teb32 = (uintptr_t)NtCurrentTeb();
    int32_t displacement = 0;
    memcpy(&displacement, (const BYTE *)(uintptr_t)*teb32 + 0xfdc, 4);
    *teb64 = *teb32 + displacement;
#elif defined(_WIN64)
    *teb32 = 0; *teb64 = (uintptr_t)NtCurrentTeb();
#else
    *teb32 = (uintptr_t)NtCurrentTeb(); *teb64 = 0;
#endif
}

bool runtime_teb_page(gaddr_t page)
{
    gaddr_t teb32 = 0, teb64 = 0;
    teb_addresses(&teb32, &teb64);
    gaddr_t mask = ~(uint64_t)(g_page_size - 1);
    return (teb32 && page == (teb32 & mask))
        || (teb64 && (page == (teb64 & mask) || page == ((teb64 + 0x1748) & mask)));
}

static uint64_t redirect_segment(gaddr_t address, uint64_t size, bool * redirect)
{
    gaddr_t mask = ~(uint64_t)(g_page_size - 1);
    gaddr_t teb32 = 0, teb64 = 0;
    teb_addresses(&teb32, &teb64);
    const gaddr_t pages[] = {TIME_SHARED_PAGE, teb32 & mask, teb64 & mask,
        teb64 ? (teb64 + 0x1748) & mask : 0};
    gaddr_t page = address & mask;
    *redirect = page == TIME_SHARED_PAGE || runtime_teb_page(page);
    uint64_t length = size;
    if (*redirect) {
        length = g_page_size - (address - page);
        for (unsigned i = 0; i < sizeof(pages) / sizeof(pages[0]); ++i)
            if (pages[i] == address + length) length += g_page_size;
        if (length > size) length = size;
    } else {
        for (unsigned i = 0; i < sizeof(pages) / sizeof(pages[0]); ++i)
            if (pages[i] > address && pages[i] - address < length) length = pages[i] - address;
    }
    return length;
}

static runtime_memory_view_t memory_view(gaddr_t address,
    const MEMORY_BASIC_INFORMATION64 * info)
{
    bool managed = false, current_x = false;
    uint64_t length = info->RegionSize - (address - (gaddr_t)info->BaseAddress);
    length = region_access_segment(address, length, &managed, &current_x);
    runtime_memory_view_t view = {.base = address,
        .rw = view_perms(info->State, info->Protect, false)};
    view.size = redirect_segment(address, length, &view.redirect);
    if (!managed) view.fetch = RUNTIME_FETCH_NATIVE;
    else if (info->State != MEM_COMMIT || (info->Protect & (PAGE_GUARD | PAGE_NOACCESS)))
        view.fetch = RUNTIME_FETCH_WINDOWS;
    else view.fetch = current_x ? RUNTIME_FETCH_EMULATE : RUNTIME_FETCH_FAULT;
    return view;
}

runtime_memory_view_t runtime_memory_query(gaddr_t address)
{
    MEMORY_BASIC_INFORMATION64 info = {0};
    if (!memory_query_information(address, &info))
        common_failure_fatal("runtime_failure operation=VirtualQuery(memory view) error=%u", (unsigned)GetLastError());
    return memory_view(address, &info);
}

#if !defined(WINUC_WOW64_NATIVE)
/* The address selects the actual TEB view; CS does not select a whole environment. */
static BYTE *redirect_field(runtime_host_tls_t *tls, gaddr_t address)
{
    context_thread_env_t *env = tls->context;
    gaddr_t teb32 = 0, teb64 = 0;
    teb_addresses(&teb32, &teb64);
#if !defined(_WIN64)
    const unsigned offsets32[] = {0x4, 0x8, 0x34, 0xbf4, 0xe0c, 0xf78, 0};
    for (unsigned i = 0; i < 7; ++i)
        if (address >= teb32 + offsets32[i] && address - teb32 - offsets32[i] < 4)
            return (BYTE *)env + context_guest_teb32_fields[i] + (address - teb32 - offsets32[i]);
#endif
#if defined(_WIN64) || defined(WINUC_WOW64)
    const unsigned offsets64[] = {0x8, 0x10, 0x68, 0x1250, 0x1478, 0x1748};
    const unsigned widths64[] = {8, 8, 4, 4, 8, 4};
    for (unsigned i = 0; i < 6; ++i)
        if (address >= teb64 + offsets64[i] && address - teb64 - offsets64[i] < widths64[i])
            return (BYTE *)env + context_guest_teb64_fields[i] + (address - teb64 - offsets64[i]);
#endif
    return NULL;
}

uint64_t runtime_redirect_read(uint64_t address, unsigned size)
{
    if (address >= TIME_SHARED_PAGE && address - TIME_SHARED_PAGE < g_page_size)
        return time_shared_read(address - TIME_SHARED_PAGE, size);
    uint64_t value = 0;
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) value |= runtime_redirect_read(address + i, 1) << (i * 8);
        return value;
    }
    runtime_host_tls_t *tls = common_thread_tls();
    BYTE *field = redirect_field(tls, address);
    if (field) {
        memcpy(&value, field, 1);
        return value;
    }
    gaddr_t offset = address - (uintptr_t)NtCurrentTeb();
#if defined(_WIN64)
    unsigned root_offset = 0x58;
#else
    unsigned root_offset = 0x2c;
#endif
    if (offset >= root_offset && offset - root_offset < sizeof(void *)
        && (tls->runtime_tls_view.allocation || tls->runtime_tls_view.root_written))
        memcpy(&value, (const BYTE *)&tls->runtime_tls_view.root + (size_t)(offset - root_offset), 1);
    else {
#if defined(WINUC_WOW64)
        wow64_memory_read(address, &value, 1);
#else
        memcpy(&value, (const void *)(uintptr_t)address, 1);
#endif
    }
    return value;
}

void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) runtime_redirect_write(address + i, 1, value >> (i * 8));
        return;
    }
    runtime_host_tls_t *tls = common_thread_tls();
    BYTE *field = redirect_field(tls, address);
    if (field) {
        memcpy(field, &value, 1);
        return;
    }
    gaddr_t offset = address - (uintptr_t)NtCurrentTeb();
#if defined(_WIN64)
    unsigned root_offset = 0x58;
#else
    unsigned root_offset = 0x2c;
#endif
    if (offset >= root_offset && offset - root_offset < sizeof(void *)) {
        if (!tls->runtime_tls_view.allocation && !tls->runtime_tls_view.root_written) {
            uintptr_t root = 0;
            memcpy(&root, (const BYTE *)NtCurrentTeb() + root_offset, sizeof(root));
            tls->runtime_tls_view.root = root;
        }
        memcpy((BYTE *)&tls->runtime_tls_view.root + (size_t)(offset - root_offset), &value, 1);
        tls->runtime_tls_view.root_written = true;
    } else {
#if defined(WINUC_WOW64)
        wow64_memory_write(address, &value, 1);
#else
        memcpy((void *)(uintptr_t)address, &value, 1);
#endif
    }
}
#endif

uc_err runtime_mem_access(uc_engine * uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write)
{
#if !defined(_WIN64) && !defined(WINUC_WOW64_NATIVE)
    return wow64_mem_access(uc, address, prot, bytes, size, write);
#else
    BYTE * buffer = bytes;
    for (uint64_t end = address + size; address < end;) {
        MEMORY_BASIC_INFORMATION64 info = {0};
        if (!memory_query_information(address, &info))
            common_failure_fatal("runtime_failure operation=VirtualQuery(mem access) error=%u", (unsigned)GetLastError());
        runtime_memory_view_t view = memory_view(address, &info);
        uint64_t length = view.size < end - address ? view.size : end - address;
        uint32_t perms = view.rw | (view.fetch == RUNTIME_FETCH_EMULATE ? UC_PROT_EXEC : 0);
        if (prot && (perms & prot) != prot)
            return prot == UC_PROT_WRITE ? UC_ERR_WRITE_PROT
                : prot == UC_PROT_EXEC ? UC_ERR_FETCH_PROT : UC_ERR_READ_PROT;
        if (info.State != MEM_COMMIT) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        DWORD required = write ? UC_PROT_WRITE : UC_PROT_READ;
        bool changed = !prot && (view.rw & required) != required;
        DWORD old = 0;
        if (changed) {
            DWORD temporary = write ? (info.Type == MEM_MAPPED || info.Type == MEM_IMAGE)
                && !(info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) ? PAGE_WRITECOPY : PAGE_READWRITE : PAGE_READONLY;
            if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)length, temporary, &old))
                return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        }
        bool copied = false;
        __try {
            __try {
                if (write) memcpy((void *)(uintptr_t)address, buffer, (size_t)length);
                else memcpy(buffer, (const void *)(uintptr_t)address, (size_t)length);
                copied = true;
            } __except(EXCEPTION_EXECUTE_HANDLER) { copied = false; }
        } __finally {
            if (changed) {
                DWORD ignored = 0;
                if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)length,
                    old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0), &ignored))
                    common_failure_fatal("runtime_failure operation=VirtualProtect(mem restore) error=%u", (unsigned)GetLastError());
            }
        }
        if (write) {
#if defined(WINUC_WOW64_NATIVE)
            runtime_cache_invalidate_host(address, length);
#else
            runtime_cache_invalidate(address, length);
#endif
            runtime_cache_sync(uc);
            if (!FlushInstructionCache(GetCurrentProcess(), (const void *)(uintptr_t)address, (SIZE_T)length)) return UC_ERR_WRITE_UNMAPPED;
        }
        if (!copied) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        address += length; buffer += (size_t)length;
    }
    return UC_ERR_OK;
#endif
}

#if !defined(WINUC_WOW64_NATIVE)
uc_err runtime_mem_map(uc_engine * uc, uint64_t address, uint64_t size, uint32_t perms)
{ return memory_script_map(uc, address, size, perms); }
uc_err runtime_mem_protect(uc_engine * uc, uint64_t address, uint64_t size, uint32_t perms)
{
    (void)uc;
    DWORD old = 0, protection = memory_uc_protection(perms);
#if !defined(_WIN64)
    gaddr_t system_base = address;
    uint64_t system_size = size;
    if (wow64_protect_memory(&system_base, &system_size, protection, &old) < 0) return UC_ERR_ARG;
#else
    if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)size, protection, &old)) return UC_ERR_ARG;
#endif
    uint64_t begin = address & ~(uint64_t)(g_page_size - 1);
    uint64_t end = (address + size + g_page_size - 1) & ~(uint64_t)(g_page_size - 1);
    memory_commit_protection(begin, end - begin, protection);
    return UC_ERR_OK;
}
uc_err runtime_mem_unmap(uc_engine * uc, uint64_t address, uint64_t size)
{ (void)uc; return memory_script_unmap(address, size); }

uc_err runtime_mem_regions(uc_engine * uc, uc_mem_region ** regions, uint32_t * count)
{
    (void)uc;
    uint64_t blocks = 0;
    region_info_t * snapshot = region_snapshot(&blocks);
    uint32_t used = 0, capacity = 16;
    uc_mem_region * result = malloc(capacity * sizeof(*result));
    if (!result) { common_shared_free(snapshot); return UC_ERR_NOMEM; }
    for (uint64_t i = 0; i < blocks; ++i) {
        const region_info_t * block = &snapshot[i];
        for (gaddr_t p = block->base, end = p + block->size; p < end;) {
            MEMORY_BASIC_INFORMATION64 info = {0};
            if (!memory_query_information(p, &info))
                common_failure_fatal("runtime_failure operation=VirtualQuery(regions) error=%u", (unsigned)GetLastError());
            gaddr_t stop = (gaddr_t)info.BaseAddress + info.RegionSize;
            if (stop > end) stop = end;
            if (used == capacity) {
                capacity *= 2;
                uc_mem_region * grown = realloc(result, capacity * sizeof(*result));
                if (!grown) { free(result); common_shared_free(snapshot); return UC_ERR_NOMEM; }
                result = grown;
            }
            result[used++] = (uc_mem_region){p, stop - 1, view_perms(info.State, info.Protect, block->current_x)};
            p = stop;
        }
    }
    common_shared_free(snapshot);
    *regions = result; *count = used;
    return UC_ERR_OK;
}

#endif
