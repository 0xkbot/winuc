/* trace：同一份日志格式化与同步写入实现，按实际调用 ABI 编译。契约见 docs/design/trace.md。 */
#include "trace.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include "backend/runtime/context/context_native.h"
#include "backend/handlers/time/h_time.h"
typedef void (*trace_format_put_t)(void *out, const char *bytes, size_t size);

static inline size_t trace_format_length(const char *text)
{
    size_t length = 0;
    while (text[length] != 0) length++;
    return length;
}

static inline void trace_format_number(void *out, trace_format_put_t put, uint64_t value, unsigned base)
{
    char digits[24];
    size_t n = 0;
    do {
        digits[sizeof(digits) - 1 - n++] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value != 0);
    put(out, digits + sizeof(digits) - n, n);
}

/* 支持 %s %c %d %u %x 与长度修饰 l / ll / z，以及 %%。 */
static inline void trace_format_body(void *out, trace_format_put_t put, const char *format, va_list ap)
{
    for (const char *p = format; *p != 0; p++) {
        if (*p != '%') {
            const char *run = p;
            while (p[1] != 0 && p[1] != '%')
                p++;
            put(out, run, (size_t)(p - run + 1));
            continue;
        }
        p++;
        int width = 0; /* 0：int；1：long；2：long long；3：size_t */
        if (*p == 'l') {
            width = 1;
            p++;
            if (*p == 'l') {
                width = 2;
                p++;
            }
        } else if (*p == 'z') {
            width = 3;
            p++;
        }
        switch (*p) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            put(out, s, trace_format_length(s));
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            put(out, &c, 1);
            break;
        }
        case 'd': {
            int64_t v = width == 0 ? va_arg(ap, int) : width == 1 ? va_arg(ap, long) : width == 2 ? va_arg(ap, long long)
                                                                                                    : (int64_t)va_arg(ap, ptrdiff_t);
            if (v < 0) {
                put(out, "-", 1);
                trace_format_number(out, put, 0 - (uint64_t)v, 10);
            } else {
                trace_format_number(out, put, (uint64_t)v, 10);
            }
            break;
        }
        case 'u':
        case 'x': {
            uint64_t v = width == 0   ? va_arg(ap, unsigned)
                         : width == 1 ? va_arg(ap, unsigned long)
                         : width == 2 ? va_arg(ap, unsigned long long)
                                      : va_arg(ap, size_t);
            trace_format_number(out, put, v, *p == 'u' ? 10 : 16);
            break;
        }
        case '%':
            put(out, "%", 1);
            break;
        }
    }
}

static inline void trace_format_prefix(void *out, trace_format_put_t put,
    uint32_t tid, uint64_t counter)
{
    put(out, "[tid=", 5);
    trace_format_number(out, put, tid, 10);
    put(out, " t=", 3);
    trace_format_number(out, put, counter, 10);
    put(out, "] ", 2);
}

#if !defined(UC_WIN_NATIVE64)
/* 生成签名图由承载后端唯一持有；参数展开不在原生 handler 中执行。 */
extern const api_signature_t sigdb_x86_table[], sigdb_x64_table[];
extern const size_t sigdb_x86_count, sigdb_x64_count;

const api_signature_t *sigdb_find(const char *name, bool code64)
{
    const api_signature_t *table = code64 ? sigdb_x64_table : sigdb_x86_table;
    size_t low = 0, high = code64 ? sigdb_x64_count : sigdb_x86_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int order = strcmp(table[middle].name, name);
        if (order == 0)
            return &table[middle];
        if (order < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return NULL;
}
#endif

/* bytes 为 NULL 时只计长；缓冲只属于本次真实 ABI 调用帧。 */
typedef struct line {
    char *bytes;
    size_t length;
} line_t;

static void line_put(void *output, const char *bytes, size_t size)
{
    line_t *line = output;
    if (line->bytes != NULL) {
        volatile char *destination = line->bytes + line->length;
        for (size_t i = 0; i < size; i++)
            destination[i] = bytes[i];
    }
    line->length += size;
}

void trace_vlog(const char *format, va_list args)
{
    common_errors_t saved = common_errors_save();
#if defined(UC_WIN_NATIVE64)
    const runtime_native_frame_t *frame = context_native_current_frame();
    runtime_log_target_t target = {.tid = frame->log_tid, .file = (HANDLE)(uintptr_t)frame->log_file};
#else
    runtime_log_target_t target = runtime_log_target();
#endif
    uint64_t counter = time_counter();
    line_t line = {0};
    trace_format_prefix(&line, line_put, target.tid, counter);
    va_list count_args;
    va_copy(count_args, args);
    trace_format_body(&line, line_put, format, count_args);
    va_end(count_args);
    line_put(&line, "\n", 1);
    line.bytes = __builtin_alloca(line.length);
    line.length = 0;
    trace_format_prefix(&line, line_put, target.tid, counter);
    va_list write_args;
    va_copy(write_args, args);
    trace_format_body(&line, line_put, format, write_args);
    va_end(write_args);
    line_put(&line, "\n", 1);

    typedef NTSTATUS (NTAPI *write_t)(HANDLE, HANDLE, common_io_apc_t, PVOID,
        PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
#if defined(UC_WIN_NATIVE64)
    write_t write = (write_t)(uintptr_t)g_native_nt.write_file;
#else
    write_t write = g_nt.write_file;
#endif
    for (size_t done = 0; done < line.length;) {
        size_t remaining = line.length - done;
        ULONG chunk = remaining > 0x40000000 ? 0x40000000 : (ULONG)remaining;
        IO_STATUS_BLOCK io = {0};
        NTSTATUS status = write(target.file, NULL, NULL, NULL, &io,
            line.bytes + done, chunk, NULL, NULL);
        if (status != 0)
            common_failure_fatal(&(common_failure_t){.operation = "NtWriteFile", .status = (uint32_t)status,
                .present = COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED,
                .size = chunk, .transferred = io.Information});
        done += io.Information;
    }
    common_errors_restore(saved);
}

void trace_log(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    trace_vlog(format, args);
    va_end(args);
}

/* 最小故障通道只借用既有完整行，不使用普通格式化、堆、锁或递归诊断。 */
void trace_runtime_fault(const void *bytes, size_t size)
{
    typedef NTSTATUS (NTAPI *write_t)(HANDLE, HANDLE, common_io_apc_t, PVOID,
        PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
    typedef NTSTATUS (NTAPI *terminate_t)(HANDLE, NTSTATUS);
#if defined(UC_WIN_NATIVE64)
    HANDLE file = (HANDLE)(uintptr_t)context_native_configuration()->fault_file;
    write_t write = (write_t)(uintptr_t)g_native_nt.write_file;
    terminate_t terminate = (terminate_t)(uintptr_t)g_native_nt.terminate_process;
#else
    HANDLE file = trace_runtime_fault_handle();
    write_t write = g_nt.write_file;
    terminate_t terminate = g_nt.terminate_process;
#endif
    IO_STATUS_BLOCK io = {0};
    NTSTATUS status = write(file, NULL, NULL, NULL, &io, (void *)bytes, (ULONG)size, NULL, NULL);
    if (status != 0 || io.Information != size) {
        terminate((HANDLE)-1, (NTSTATUS)0xC0000001L);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
}
