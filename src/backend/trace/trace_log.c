/* trace：线程日志写入与 SDK 签名查找（docs/trace.md）。通过 runtime 的窄接口借用日志目的地；
 * trace.c 的目录与最小故障通道不依赖线程记录和生成签名表。 */
#include "trace.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include <stdarg.h>
#include "trace_format_int.h"

/* ---------------------------------------------------------------- SDK 生成签名 */

/* 生成源文件 sigdb_<arch>.c（scripts/gen-sigdb.ps1）定义；按 name 字节序排序。 */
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

/* ---------------------------------------------------------------- 行为日志 */

/* 私有堆上按需增长的行缓冲；只活在一次 trace_log 内。 */
typedef struct line {
    char *data;
    size_t length, capacity;
} line_t;

static void line_put(void *output, const char *s, size_t n)
{
    line_t *l = output;
    if (l->length + n > l->capacity) {
        size_t capacity = l->capacity == 0 ? 256 : l->capacity * 2;
        while (capacity < l->length + n)
            capacity *= 2;
        char *data = common_alloc(capacity);
        if (l->data != NULL) {
            memcpy(data, l->data, l->length);
            common_free(l->data);
        }
        l->data = data;
        l->capacity = capacity;
    }
    memcpy(l->data + l->length, s, n);
    l->length += n;
}

void trace_vlog(const char *format, va_list ap)
{
    common_errors_t saved = common_errors_save();
    runtime_log_target_t target = runtime_log_target();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    line_t l = {0};
    trace_format_prefix(&l, line_put, target.tid, (uint64_t)now.QuadPart);
    trace_format_body(&l, line_put, format, ap);
    line_put(&l, "\n", 1);
    for (size_t done = 0; done < l.length;) {
        size_t rest = l.length - done;
        DWORD chunk = rest > 0x40000000 ? 0x40000000 : (DWORD)rest;
        DWORD written = 0;
        if (!WriteFile(target.file, l.data + done, chunk, &written, NULL))
            common_failure_fatal(&(common_failure_t){.operation = "WriteFile", .status = GetLastError(),
                .present = COMMON_FAILURE_SIZE | COMMON_FAILURE_TRANSFERRED, .size = chunk, .transferred = written});
        done += written;
    }
    common_free(l.data);
    common_errors_restore(saved);
}

void trace_log(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    trace_vlog(format, ap);
    va_end(ap);
}
