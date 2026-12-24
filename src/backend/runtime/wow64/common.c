#include "native.h"
#include "backend/common/trace_format.h"

extern const uint32_t wow64_tls_block_offset;

static bool trace_write_chunk(HANDLE file, const char *bytes, DWORD size, DWORD *written)
{
    IO_STATUS_BLOCK io = {0};
    NTSTATUS status = wow64_nt_write_file(file, NULL, NULL, NULL, &io, (void *)bytes, size, NULL, NULL);
    *written = (DWORD)io.Information;
    return NT_SUCCESS(status);
}

void wow64_native_trace(const char * format, ...)
{
    DWORD tid = (DWORD)__readgsqword(0x48); /* TEB64.ClientId.UniqueThread */
    LARGE_INTEGER counter = {0};
    wow64_rtl_query_performance_counter(&counter);
    uint64_t file = 0;
    __builtin_memcpy(&file, wow64_native_tls_module() + wow64_tls_block_offset, sizeof(file));
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)file, true, tid, (uint64_t)counter.QuadPart,
        format, args, trace_write_chunk);
    va_end(args);
}

__declspec(noreturn) void wow64_native_failure(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)trace_fault_file, false, 0, 0,
        format, args, trace_write_chunk);
    va_end(args);
    wow64_nt_terminate_process(WOW64_CURRENT_PROCESS, (NTSTATUS)0xc0000001u);
    __builtin_unreachable();
}

__declspec(noreturn) void wow64_native_failure_status(const char *operation, NTSTATUS status)
{
    wow64_native_failure("runtime_failure operation=%s status=0x%08x", operation, (unsigned)status);
}

void * wow64_native_alloc(uint64_t size)
{
    void * allocation = NULL;
    SIZE_T allocation_size = size;
    NTSTATUS status = wow64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        &allocation_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (status < 0) wow64_native_failure_status("NtAllocateVirtualMemory(AMD64 backend)", status);
    return allocation;
}

void wow64_native_free(void * allocation)
{
    SIZE_T size = 0;
    NTSTATUS status = wow64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, &size, MEM_RELEASE);
    if (status < 0) wow64_native_failure_status("NtFreeVirtualMemory(AMD64 backend)", status);
}
