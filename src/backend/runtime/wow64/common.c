#include "backend/common/trace_format.h"
#include "backend/common/trace.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/context/native.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/ntdll.h"

extern const uint32_t wow64_tls_block_offset;

/**
 * @brief 按 AMD64 NT ABI 写入一段 trace 数据。
 * @param file 诊断或线程 trace 文件句柄。
 * @param bytes 待写字节。
 * @param size 请求写入的字节数。
 * @param written 接收系统报告的写入字节数。
 * @return 系统写入成功时为真。
 */
static bool trace_write_chunk(HANDLE file, const char *bytes, DWORD size, DWORD *written)
{
    IO_STATUS_BLOCK io = {0};
    NTSTATUS status = wow64_amd64_nt_write_file(file, NULL, NULL, NULL, &io, (void *)bytes, size, NULL, NULL);
    *written = (DWORD)io.Information;
    return NT_SUCCESS(status);
}

/**
 * @brief 将带线程标识和计数器的文本写入当前线程 trace。
 * @param format UTF-8 格式串。
 * @param ... 与格式串对应的可变参数。
 */
void wow64_amd64_trace(const char * format, ...)
{
    DWORD tid = (DWORD)__readgsqword(0x48); /* TEB64.ClientId.UniqueThread */
    LARGE_INTEGER counter = {0};
    wow64_amd64_rtl_query_performance_counter(&counter);
    uint64_t file = 0;
    __builtin_memcpy(&file, wow64_amd64_tls_module() + wow64_tls_block_offset, sizeof(file));
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)file, true, tid, (uint64_t)counter.QuadPart,
        format, args, trace_write_chunk);
    va_end(args);
}

/**
 * @brief 将 AMD64 后端故障写入进程诊断文件并终止进程。
 * @param format UTF-8 格式串。
 * @param ... 与格式串对应的可变参数。
 */
__declspec(noreturn) void wow64_amd64_failure(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_write_line((HANDLE)(uintptr_t)trace_fault_file, false, 0, 0,
        format, args, trace_write_chunk);
    va_end(args);
    wow64_amd64_nt_terminate_process(WOW64_CURRENT_PROCESS, (NTSTATUS)0xc0000001u);
    __builtin_unreachable();
}

/**
 * @brief 记录失败的 AMD64 系统操作及 NTSTATUS 后终止进程。
 * @param operation 失败操作的名称。
 * @param status 原系统状态码。
 */
__declspec(noreturn) void wow64_amd64_failure_status(const char *operation, NTSTATUS status)
{
    wow64_amd64_failure("runtime_failure operation=%s status=0x%08x", operation, (unsigned)status);
}

/**
 * @brief 通过 AMD64 ntdll 取得供后端使用的读写虚拟内存。
 * @param size 要分配的字节数。
 * @return 由调用方通过 wow64_amd64_free 释放的分配基址。
 */
void * wow64_amd64_alloc(uint64_t size)
{
    void * allocation = NULL;
    SIZE_T allocation_size = size;
    NTSTATUS status = wow64_amd64_nt_allocate_vm(WOW64_CURRENT_PROCESS, &allocation, 0,
        &allocation_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (status < 0) wow64_amd64_failure_status("NtAllocateVirtualMemory(AMD64 backend)", status);
    return allocation;
}

/**
 * @brief 通过 AMD64 ntdll 释放自有虚拟内存。
 * @param allocation wow64_amd64_alloc 返回的原分配基址。
 */
void wow64_amd64_free(void * allocation)
{
    SIZE_T size = 0;
    NTSTATUS status = wow64_amd64_nt_free_vm(WOW64_CURRENT_PROCESS, &allocation, &size, MEM_RELEASE);
    if (status < 0) wow64_amd64_failure_status("NtFreeVirtualMemory(AMD64 backend)", status);
}
