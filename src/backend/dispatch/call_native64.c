/* AMD64 intervention result: the same scope and log destination, no C32 call. */
#include "call_int.h"
#include "backend/trace/trace.h"
#include "backend/runtime/context_native.h"

void call_log_result64(const char *format, ...)
{
    runtime_native_frame_t *frame = context_native_current_frame();
    call_mark_reported((call_scope_t *)(uintptr_t)frame->call_scope);
    va_list args;
    va_start(args, format);
    trace_vlog64(frame->log_tid, frame->log_file, format, args);
    va_end(args);
}
