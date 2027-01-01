#include "common.h"
#include "trace_format.h"
#include "backend/common/trace.h"

const wchar_t * trace_directory = NULL;
uint64_t trace_fault_file = 0;

/** @brief 以 STATUS_UNSUCCESSFUL 直接终止当前进程。 */
static __declspec(noreturn) void trace_terminate(void)
{
    TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
    __builtin_unreachable();
}

/** @brief 在初始化时的工作目录下取得 trace 目录和 runtime-fault.log 写入句柄。 */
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
    trace_directory = directory;
}

/**
 * @brief 用本构建的 Windows WriteFile 同步提交一段已格式化的日志。
 * @param file 目标日志文件句柄。
 * @param bytes 已格式化的字节区。
 * @param size 本次请求写入的字节数。
 * @param[out] written 接收 WriteFile 报告的实际写入字节数。
 * @return WriteFile 是否成功。
 */
static bool trace_write_chunk(HANDLE file, const char *bytes, DWORD size, DWORD *written)
{
    return WriteFile(file, bytes, size, written, NULL) != FALSE;
}

#ifdef _WIN64
/* A guest handler can supply a misaligned stack. Align this frame before its calls. */
__attribute__((force_align_arg_pointer, noinline))
#endif
/**
 * @brief 读取真实线程 ID 和 QPC 计数，将格式化日志行写入本线程的 TLS 日志句柄。
 * @param format 正文的 UTF-8 格式串。
 * @param args 只在本次同 ABI 调用中借用的变参列表。
 */
static void trace_vlog(const char * format, va_list args)
{
    DWORD tid = GetCurrentThreadId();
    LARGE_INTEGER counter = {0};
    QueryPerformanceCounter(&counter);
    const uint64_t * thread_log_file = common_thread_tls();
    trace_write_line((HANDLE)(uintptr_t)*thread_log_file, true, tid, (uint64_t)counter.QuadPart,
        format, args, trace_write_chunk);
}

/**
 * @brief 在当前调用帧取得 printf 变参并同步写入线程日志。
 * @param format 正文的 UTF-8 格式串。
 * @param ... 与格式项匹配的值。
 */
void trace_log(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_vlog(format, args);
    va_end(args);
}

/**
 * @brief 将可由调用方继续处理的后端失败写入进程诊断文件。
 * @param format 静态 UTF-8 诊断格式串。
 * @param ... 已有的诊断标量和静态文本。
 */
void trace_failure_record(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)trace_fault_file, false, 0, 0,
        format, args, trace_write_chunk);
    va_end(args);
}

/**
 * @brief 将致命失败写入进程诊断文件，再以 STATUS_UNSUCCESSFUL 终止。
 * @param format 静态 UTF-8 诊断格式串。
 * @param ... 已有的诊断标量和静态文本。
 */
__declspec(noreturn) void trace_failure_fatal(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)trace_fault_file, false, 0, 0,
        format, args, trace_write_chunk);
    va_end(args);
    trace_terminate();
}
