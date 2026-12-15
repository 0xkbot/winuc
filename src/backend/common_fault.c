/* common 的一次实际失败记录与终止：两个 ABI 使用同一故障格式和通道。 */
#include "common.h"
#include "common_int.h"
#include "backend/trace/trace.h"

void common_failure_record(const common_failure_t *failure)
{
    common_errors_t saved = common_errors_save();
    common_fault_line_t line;
    common_failure_format(&line, failure);
    trace_runtime_fault(line.text, line.length);
    common_errors_restore(saved);
}

__declspec(noreturn) void common_failure_fatal(const common_failure_t *failure)
{
    common_failure_record(failure);
#if defined(UC_WIN_NATIVE64)
    typedef NTSTATUS (NTAPI *terminate_t)(HANDLE, NTSTATUS);
    terminate_t terminate = (terminate_t)(uintptr_t)g_native_nt.terminate_process;
#else
    NTSTATUS (NTAPI *terminate)(HANDLE, NTSTATUS) = g_nt.terminate_process;
#endif
    terminate((HANDLE)-1, (NTSTATUS)0xc0000001L);
    __fastfail(FAST_FAIL_FATAL_APP_EXIT);
}
