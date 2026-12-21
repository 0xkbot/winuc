#include "../runtime_int.h"
#include <stdlib.h>

static int page_permissions(uint64_t page)
{
    MEMORY_BASIC_INFORMATION info = {0};
    if (!VirtualQuery((const void *)(uintptr_t)page, &info, sizeof(info)))
        common_failure_fatal("runtime_failure operation=VirtualQuery(page) error=%u", (unsigned)GetLastError());
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return 0;
    DWORD protection = info.Protect & 0xff;
    int perms = 0;
    if (protection & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
        | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_READ;
    if (protection & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_WRITE;
    region_info_t region = {0};
    if (region_lookup(page, &region) && region.current_x) perms |= UC_PROT_EXEC;
    return perms;
}

bool runtime_teb_page(gaddr_t page)
{
    gaddr_t teb = (uintptr_t)NtCurrentTeb();
    gaddr_t mask = ~(uint64_t)(g_page_size - 1);
#if defined(_WIN64)
    return page == (teb & mask) || page == ((teb + 0x1748) & mask);
#else
    return page == (teb & mask);
#endif
}

int runtime_tlb_page(uint64_t page, bool * redirect)
{
    *redirect = page == TIME_SHARED_PAGE || runtime_teb_page(page);
    return page_permissions(page);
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
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    gaddr_t offset = address - (uintptr_t)NtCurrentTeb();
#if defined(_WIN64)
    const unsigned offsets[] = {0x8, 0x10, 0x68, 0x1250, 0x1478, 0x1748};
    const unsigned widths[] = {8, 8, 4, 4, 8, 4};
    const void * fields[] = {&env->guest_stack_base, &env->guest_stack_limit,
        &env->guest_last_error, &env->guest_last_status, &env->guest_deallocation_stack, &env->guest_guaranteed_stack};
    unsigned root_offset = 0x58;
#else
    const unsigned offsets[] = {0x4, 0x8, 0x34, 0xbf4, 0xe0c, 0xf78, 0};
    const unsigned widths[] = {4, 4, 4, 4, 4, 4, 4};
    const void * fields[] = {&env->guest_stack_base, &env->guest_stack_limit,
        &env->guest_last_error, &env->guest_last_status, &env->guest_deallocation_stack,
        &env->guest_guaranteed_stack, &env->guest_exception_list};
    unsigned root_offset = 0x2c;
#endif
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i)
        if (offset >= offsets[i] && offset - offsets[i] < widths[i]) {
            memcpy(&value, (const BYTE *)fields[i] + (size_t)(offset - offsets[i]), 1);
            return value;
        }
    if (offset >= root_offset && offset - root_offset < sizeof(void *)
        && (tls->runtime_tls_view.allocation || tls->runtime_tls_view.root_written))
        memcpy(&value, (const BYTE *)&tls->runtime_tls_view.root + (size_t)(offset - root_offset), 1);
    else memcpy(&value, (const void *)(uintptr_t)address, 1);
    return value;
}

void runtime_redirect_write(uint64_t address, unsigned size, uint64_t value)
{
    if (size != 1) {
        for (unsigned i = 0; i < size; ++i) runtime_redirect_write(address + i, 1, value >> (i * 8));
        return;
    }
    runtime_host_tls_t * tls = common_thread_tls();
    context_thread_env_t * env = &tls->context;
    gaddr_t offset = address - (uintptr_t)NtCurrentTeb();
#if defined(_WIN64)
    const unsigned offsets[] = {0x8, 0x10, 0x68, 0x1250, 0x1478, 0x1748};
    const unsigned widths[] = {8, 8, 4, 4, 8, 4};
    void * fields[] = {&env->guest_stack_base, &env->guest_stack_limit,
        &env->guest_last_error, &env->guest_last_status, &env->guest_deallocation_stack, &env->guest_guaranteed_stack};
    unsigned root_offset = 0x58;
#else
    const unsigned offsets[] = {0x4, 0x8, 0x34, 0xbf4, 0xe0c, 0xf78, 0};
    const unsigned widths[] = {4, 4, 4, 4, 4, 4, 4};
    void * fields[] = {&env->guest_stack_base, &env->guest_stack_limit,
        &env->guest_last_error, &env->guest_last_status, &env->guest_deallocation_stack,
        &env->guest_guaranteed_stack, &env->guest_exception_list};
    unsigned root_offset = 0x2c;
#endif
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i)
        if (offset >= offsets[i] && offset - offsets[i] < widths[i]) {
            memcpy((BYTE *)fields[i] + (size_t)(offset - offsets[i]), &value, 1);
            return;
        }
    if (offset >= root_offset && offset - root_offset < sizeof(void *)) {
        if (!tls->runtime_tls_view.allocation && !tls->runtime_tls_view.root_written) {
            uintptr_t root = 0;
            memcpy(&root, (const BYTE *)NtCurrentTeb() + root_offset, sizeof(root));
            tls->runtime_tls_view.root = root;
        }
        memcpy((BYTE *)&tls->runtime_tls_view.root + (size_t)(offset - root_offset), &value, 1);
        tls->runtime_tls_view.root_written = true;
    } else memcpy((void *)(uintptr_t)address, &value, 1);
}

static uint32_t view_perms(const MEMORY_BASIC_INFORMATION64 * info, bool executable)
{
    if (info->State != MEM_COMMIT || (info->Protect & (PAGE_GUARD | PAGE_NOACCESS))) return 0;
    DWORD protection = info->Protect & 0xff;
    uint32_t perms = executable ? UC_PROT_EXEC : 0;
    if (protection & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY
        | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_READ;
    if (protection & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) perms |= UC_PROT_WRITE;
    return perms;
}

static uc_err view_check(uint64_t address, uint64_t size, uint32_t prot)
{
    for (uint64_t end = address + size; address < end;) {
        int perms = page_permissions(address);
        if ((perms & prot) != prot)
            return prot == UC_PROT_WRITE ? UC_ERR_WRITE_PROT
                : prot == UC_PROT_EXEC ? UC_ERR_FETCH_PROT : UC_ERR_READ_PROT;
        uint64_t step = g_page_size - (address & (g_page_size - 1));
        address += step < end - address ? step : end - address;
    }
    return UC_ERR_OK;
}

uc_err runtime_mem_access(uc_engine * uc, uint64_t address, uint32_t prot,
    void * bytes, uint64_t size, bool write)
{
    BYTE * buffer = bytes;
    for (uint64_t end = address + size; address < end;) {
        MEMORY_BASIC_INFORMATION info = {0};
        if (!VirtualQuery((const void *)(uintptr_t)address, &info, sizeof(info)))
            common_failure_fatal("runtime_failure operation=VirtualQuery(mem access) error=%u", (unsigned)GetLastError());
        uint64_t length = (uintptr_t)info.BaseAddress + info.RegionSize - address;
        if (length > end - address) length = end - address;
        if (prot) {
            uc_err error = view_check(address, length, prot);
            if (error != UC_ERR_OK) return error;
        }
        if (info.State != MEM_COMMIT) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
        DWORD required = write ? UC_PROT_WRITE : UC_PROT_READ;
        bool changed = !prot && (page_permissions(address) & required) != required;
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
            runtime_cache_invalidate(address, length);
            runtime_cache_sync(uc);
            if (!FlushInstructionCache(GetCurrentProcess(), (const void *)(uintptr_t)address, (SIZE_T)length)) return UC_ERR_WRITE_UNMAPPED;
        }
        if (!copied) return write ? UC_ERR_WRITE_UNMAPPED : UC_ERR_READ_UNMAPPED;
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
    if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)size, protection, &old)) return UC_ERR_ARG;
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
    if (!result) { common_free(snapshot); return UC_ERR_NOMEM; }
    for (uint64_t i = 0; i < blocks; ++i) {
        const region_info_t * block = &snapshot[i];
        for (gaddr_t p = block->base, end = p + block->size; p < end;) {
            MEMORY_BASIC_INFORMATION info = {0};
            if (!VirtualQuery((const void *)(uintptr_t)p, &info, sizeof(info)))
                common_failure_fatal("runtime_failure operation=VirtualQuery(regions) error=%u", (unsigned)GetLastError());
            gaddr_t stop = (uintptr_t)info.BaseAddress + info.RegionSize;
            if (stop > end) stop = end;
            MEMORY_BASIC_INFORMATION64 wide = {0};
            wide.State = info.State; wide.Protect = info.Protect;
            if (used == capacity) {
                capacity *= 2;
                uc_mem_region * grown = realloc(result, capacity * sizeof(*result));
                if (!grown) { free(result); common_free(snapshot); return UC_ERR_NOMEM; }
                result = grown;
            }
            result[used++] = (uc_mem_region){p, stop - 1, view_perms(&wide, block->current_x)};
            p = stop;
        }
    }
    common_free(snapshot);
    *regions = result; *count = used;
    return UC_ERR_OK;
}
