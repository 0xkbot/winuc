/* trace：见 trace.h 与 docs/trace.md。 */
#include "trace.h"

const wchar_t *g_trace_dir;
bool g_log_calls;
static HANDLE trace_fault_file;
HANDLE trace_runtime_fault_handle(void) { return trace_fault_file; }

/* trace_init 的失败发生在最小通道可用之前：没有记录目的地，经私有 NT 入口直接终止。 */
__declspec(noreturn) static void trace_init_failed(DWORD error)
{
    g_nt.terminate_process((HANDLE)-1, (NTSTATUS)error);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}

void trace_init(void)
{
    DWORD length = GetCurrentDirectoryW(0, NULL);
    if (length == 0)
        trace_init_failed(GetLastError());
    wchar_t *path = __builtin_alloca(((size_t)length + 32) * sizeof(wchar_t));
    DWORD written = GetCurrentDirectoryW(length, path);
    if (written == 0)
        trace_init_failed(GetLastError());
    size_t directory_length = written;
    if (path[directory_length - 1] == L'\\')
        directory_length--;
    memcpy(path + directory_length, L"\\trace", 7 * sizeof(wchar_t));
    directory_length += 6;
    if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        trace_init_failed(GetLastError());
    memcpy(path + directory_length, L"\\runtime-fault.log", 19 * sizeof(wchar_t));
    trace_fault_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, NULL);
    if (trace_fault_file == INVALID_HANDLE_VALUE)
        trace_init_failed(GetLastError());
    path[directory_length] = 0;
    wchar_t *directory = common_alloc((directory_length + 1) * sizeof(wchar_t));
    memcpy(directory, path, (directory_length + 1) * sizeof(wchar_t));
    g_trace_dir = directory;

    /* UNICORN_WIN_LOG_CALLS 为 "0" 时关闭参数日志；其余（含未设置）开启。 */
    wchar_t value[2] = {0};
    DWORD value_length = GetEnvironmentVariableW(L"UNICORN_WIN_LOG_CALLS", value, 2);
    g_log_calls = !(value_length == 1 && value[0] == L'0');
}

void trace_runtime_fault(const void *bytes, size_t size)
{
    IO_STATUS_BLOCK io = {0};
    NTSTATUS status = g_nt.write_file(trace_fault_file, NULL, NULL, NULL, &io,
        (void *)bytes, (ULONG)size, NULL, NULL);
    if (status != 0 || io.Information != size) {
        g_nt.terminate_process((HANDLE)-1, (NTSTATUS)0xC0000001L);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
}
