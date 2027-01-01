#ifndef WINUC_MEMORY_COPY_H
#define WINUC_MEMORY_COPY_H

#ifdef MEMORY_COPY_AMD64
#define MEMORY_COPY_FUNCTION memory_copy_result_t wow64_amd64_memory_copy
#else
#define MEMORY_COPY_FUNCTION memory_copy_result_t uc_memory_copy_segment
#endif

/* 公开 UC 的单段复制在本机 SEH 帧内完成，temporary 为零时沿现有保护访问。 */
MEMORY_COPY_FUNCTION(gaddr_t address, void *buffer, uint64_t size, bool write, DWORD temporary)
{
#if !defined(MEMORY_COPY_AMD64) && !defined(_WIN64)
    if (memory_range_exceeds_pe32(address, size))
        return wow64_call_amd64_memory_copy(address, buffer, size, write, temporary);
#endif

    DWORD old = 0;
#ifdef MEMORY_COPY_AMD64
    gaddr_t protection_base = address;
    uint64_t protection_size = size;
    if (temporary && wow64_amd64_memory_protect(&protection_base, &protection_size, temporary, &old) < 0)
        return MEMORY_COPY_UNAVAILABLE;
#else
    if (temporary && !VirtualProtect((void *)(uintptr_t)address, (SIZE_T)size, temporary, &old))
        return MEMORY_COPY_UNAVAILABLE;
#endif

    memory_copy_result_t result = MEMORY_COPY_FAULT;
    __try {
        __try {
            if (write) memcpy((void *)(uintptr_t)address, buffer, (size_t)size);
            else memcpy(buffer, (const void *)(uintptr_t)address, (size_t)size);
            result = MEMORY_COPY_COMPLETE;
        } __except(EXCEPTION_EXECUTE_HANDLER) {
            result = MEMORY_COPY_FAULT;
        }
    } __finally {
        if (temporary) {
            DWORD ignored = 0;
            DWORD restore = old | ((old & 0xf0) ? PAGE_TARGETS_NO_UPDATE : 0);
#ifdef MEMORY_COPY_AMD64
            NTSTATUS status = wow64_amd64_memory_protect(&protection_base, &protection_size, restore, &ignored);
            if (status < 0) wow64_amd64_failure_status("NtProtectVirtualMemory(mem restore)", status);
#else
            if (!VirtualProtect((void *)(uintptr_t)address, (SIZE_T)size, restore, &ignored))
                trace_failure_fatal("runtime_failure operation=VirtualProtect(mem restore) error=%u", (unsigned)GetLastError());
#endif
        }
    }
    return result;
}

#undef MEMORY_COPY_FUNCTION
#undef MEMORY_COPY_AMD64
#endif
