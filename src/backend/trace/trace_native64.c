/* Native intervention logging shares the formatter and actual thread file. */
#include "trace.h"
#include "trace_format_int.h"
#include "backend/handlers/h_time.h"

typedef struct native_line {
    char *bytes;
    size_t length;
} native_line_t;

static void line_put(void *output, const char *bytes, size_t size)
{
    native_line_t *line = output;
    if (line->bytes != NULL) {
        volatile char *destination = line->bytes + line->length;
        for (size_t i = 0; i < size; i++) destination[i] = bytes[i];
    }
    line->length += size;
}

void trace_vlog64(uint32_t tid, uint64_t file, const char *format, va_list args)
{
    common_native_errors_t saved;
    common_native_errors_save(&saved);
    uint64_t counter = time_counter64();
    native_line_t line = {0};
    trace_format_prefix(&line, line_put, tid, counter);
    va_list count_args;
    va_copy(count_args, args);
    trace_format_body(&line, line_put, format, count_args);
    va_end(count_args);
    line_put(&line, "\n", 1);
    line.bytes = __builtin_alloca(line.length);
    line.length = 0;
    trace_format_prefix(&line, line_put, tid, counter);
    va_list write_args;
    va_copy(write_args, args);
    trace_format_body(&line, line_put, format, write_args);
    va_end(write_args);
    line_put(&line, "\n", 1);

    typedef NTSTATUS (NTAPI *write_t)(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *,
        const void *, ULONG, LARGE_INTEGER *, ULONG *);
    for (size_t done = 0; done < line.length;) {
        size_t remaining = line.length - done;
        ULONG chunk = remaining > 0x40000000 ? 0x40000000 : (ULONG)remaining;
        IO_STATUS_BLOCK io = {0};
        NTSTATUS status = ((write_t)(uintptr_t)g_native_nt.write_file)(
            (HANDLE)(uintptr_t)file, NULL, NULL, NULL, &io, line.bytes + done, chunk, NULL, NULL);
        if (status != 0)
            common_failure_fatal64(&(common_failure_t){.operation = "NtWriteFile", .status = (uint32_t)status,
                .present = COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED,
                .size = chunk, .transferred = io.Information});
        done += io.Information;
    }
    common_native_errors_restore(&saved);
}
