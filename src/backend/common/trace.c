#include "common.h"
#include "trace_format.h"

const wchar_t * g_trace_dir = NULL;
uint64_t trace_fault_file = 0;

void trace_init(void)
{
    DWORD required = GetCurrentDirectoryW(0, NULL);
    const wchar_t directory_suffix[] = L"\\trace";
    wchar_t * directory = common_alloc(((uint64_t)required
        + sizeof(directory_suffix) / sizeof(wchar_t) - 1) * sizeof(wchar_t));
    DWORD length = GetCurrentDirectoryW(required, directory);
    for (unsigned i = 0; i < sizeof(directory_suffix) / sizeof(wchar_t); ++i) {
        directory[length + i] = directory_suffix[i];
    }
    CreateDirectoryW(directory, NULL);

    const wchar_t fault_suffix[] = L"\\runtime-fault.log";
    uint64_t directory_length = length + sizeof(directory_suffix) / sizeof(wchar_t) - 1;
    wchar_t * path = (wchar_t *)_alloca((size_t)(directory_length * sizeof(wchar_t)
        + sizeof(fault_suffix)));
    for (uint64_t i = 0; i < directory_length; ++i) path[i] = directory[i];
    for (unsigned i = 0; i < sizeof(fault_suffix) / sizeof(wchar_t); ++i) {
        path[directory_length + i] = fault_suffix[i];
    }
    trace_fault_file = (uint64_t)(uintptr_t)CreateFileW(path, GENERIC_WRITE,
        FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    g_trace_dir = directory;
}

void trace_vlog(const char * format, va_list args)
{
    DWORD tid = GetCurrentThreadId();
    LARGE_INTEGER counter = {0};
    QueryPerformanceCounter(&counter);
    uint64_t prefix_size = trace_format_prefix(NULL, tid, (uint64_t)counter.QuadPart);
    va_list copy;
    va_copy(copy, args);
    uint64_t body_size = trace_format_body(NULL, format, copy);
    va_end(copy);
    char * text = (char *)_alloca((size_t)(prefix_size + body_size + 1));
    trace_format_prefix(text, tid, (uint64_t)counter.QuadPart);
    va_copy(copy, args);
    trace_format_body(text + prefix_size, format, copy);
    va_end(copy);
    uint64_t size = prefix_size + body_size;
    text[size++] = '\n';
    const uint64_t * thread_log_file = common_thread_tls();
    HANDLE file = (HANDLE)(uintptr_t)*thread_log_file;
    uint64_t offset = 0;
    while (offset < size) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
        WriteFile(file, text + offset, requested, &written, NULL);
        offset += written;
    }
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
    uint64_t size = trace_format_body(NULL, format, args);
    va_end(args);
    char * text = (char *)_alloca((size_t)(size + 1));
    va_start(args, format);
    trace_format_body(text, format, args);
    va_end(args);
    text[size++] = '\n';
    uint64_t offset = 0;
    while (offset < size) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
        WriteFile((HANDLE)(uintptr_t)trace_fault_file, text + offset,
            requested, &written, NULL);
        offset += written;
    }
}

__declspec(noreturn) void common_failure_fatal(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    uint64_t size = trace_format_body(NULL, format, args);
    va_end(args);
    char * text = (char *)_alloca((size_t)(size + 1));
    va_start(args, format);
    trace_format_body(text, format, args);
    va_end(args);
    text[size++] = '\n';
    uint64_t offset = 0;
    while (offset < size) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
        WriteFile((HANDLE)(uintptr_t)trace_fault_file, text + offset,
            requested, &written, NULL);
        offset += written;
    }
    TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
    __builtin_unreachable();
}
