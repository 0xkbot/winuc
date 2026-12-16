/* dispatch：实际报告点的结果标记与日志，按调用 ABI 共源编译。 */
#include "call_int.h"
#include "backend/trace/trace.h"
#include "backend/runtime/context/context_native.h"

void call_log_result(const char *format, ...)
{
#if defined(UC_WIN_NATIVE64)
    const runtime_native_frame_t *frame = context_native_current_frame();
    call_scope_t *scope = (call_scope_t *)(uintptr_t)frame->call_scope;
#else
    call_scope_t *scope = runtime_current_calls();
#endif
    call_mark_reported(scope);
    va_list args;
    va_start(args, format);
    trace_vlog(format, args);
    va_end(args);
}
