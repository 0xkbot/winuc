#include "common.h"
#include "trace_format.h"

const wchar_t * g_trace_dir = NULL;
uint64_t trace_fault_file = 0;

static __declspec(noreturn) void trace_terminate(void)
{
    TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
    __builtin_unreachable();
}

void trace_init(void)
{
    DWORD required = GetCurrentDirectoryW(0, NULL);
    if (required == 0) trace_terminate();
    const wchar_t directory_suffix[] = L"\\trace";
    const wchar_t fault_suffix[] = L"\\runtime-fault.log";
    size_t capacity = (size_t)required * sizeof(wchar_t) + sizeof(directory_suffix)
        + sizeof(fault_suffix) - 2 * sizeof(wchar_t);
    wchar_t *path = (wchar_t *)_alloca(capacity);
    DWORD length = GetCurrentDirectoryW(required, path);
    if (length == 0) trace_terminate();
    for (unsigned i = 0; i < sizeof(directory_suffix) / sizeof(wchar_t); ++i) {
        path[length + i] = directory_suffix[i];
    }
    CreateDirectoryW(path, NULL);

    size_t directory_length = length + sizeof(directory_suffix) / sizeof(wchar_t) - 1;
    for (unsigned i = 0; i < sizeof(fault_suffix) / sizeof(wchar_t); ++i) {
        path[directory_length + i] = fault_suffix[i];
    }
    HANDLE fault = CreateFileW(path, FILE_APPEND_DATA,
        FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fault == INVALID_HANDLE_VALUE) trace_terminate();
    trace_fault_file = (uintptr_t)fault;

    wchar_t *directory = common_alloc((directory_length + 1) * sizeof(wchar_t));
    for (size_t i = 0; i < directory_length; ++i) directory[i] = path[i];
    g_trace_dir = directory;
}

static bool trace_write_chunk(HANDLE file, const char *bytes, DWORD size, DWORD *written)
{
    return WriteFile(file, bytes, size, written, NULL) != FALSE;
}

#ifdef _WIN64
/* A guest handler can supply a misaligned stack. Align this frame before its calls. */
__attribute__((force_align_arg_pointer, noinline))
#endif
void trace_vlog(const char * format, va_list args)
{
    DWORD tid = GetCurrentThreadId();
    LARGE_INTEGER counter = {0};
    QueryPerformanceCounter(&counter);
    const uint64_t * thread_log_file = common_thread_tls();
    trace_write_line((HANDLE)(uintptr_t)*thread_log_file, true, tid, (uint64_t)counter.QuadPart,
        format, args, trace_write_chunk);
}

void trace_log(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_vlog(format, args);
    va_end(args);
}

void common_failure_record(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)trace_fault_file, false, 0, 0,
        format, args, trace_write_chunk);
    va_end(args);
}

__declspec(noreturn) void common_failure_fatal(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)trace_fault_file, false, 0, 0,
        format, args, trace_write_chunk);
    va_end(args);
    trace_terminate();
}
