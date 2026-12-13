/* trace：线程日志写入与 SDK 签名查找（docs/trace.md）。通过 runtime 的窄接口借用日志目的地；
 * trace.c 的目录与最小故障通道不依赖线程记录和生成签名表。 */
#include "trace.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
#include <stdarg.h>

/* ---------------------------------------------------------------- SDK 生成签名 */

/* 生成源文件 sigdb_<arch>.c（scripts/gen-sigdb.ps1）定义；按 name 字节序排序。 */
extern const api_signature_t sigdb_table[];
extern const size_t sigdb_count;

const api_signature_t *sigdb_find(const char *name)
{
    size_t low = 0, high = sigdb_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int order = strcmp(sigdb_table[middle].name, name);
        if (order == 0)
            return &sigdb_table[middle];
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

static void line_put(line_t *l, const char *s, size_t n)
{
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

static void line_number(line_t *l, uint64_t value, unsigned base)
{
    char digits[24];
    size_t n = 0;
    do {
        digits[sizeof(digits) - 1 - n++] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value != 0);
    line_put(l, digits + sizeof(digits) - n, n);
}

/* 支持 %s %c %d %u %x 与长度修饰 l / ll / z，以及 %%。 */
static void line_format(line_t *l, const char *format, va_list ap)
{
    for (const char *p = format; *p != 0; p++) {
        if (*p != '%') {
            const char *run = p;
            while (p[1] != 0 && p[1] != '%')
                p++;
            line_put(l, run, (size_t)(p - run + 1));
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
            line_put(l, s, strlen(s));
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            line_put(l, &c, 1);
            break;
        }
        case 'd': {
            int64_t v = width == 0 ? va_arg(ap, int) : width == 1 ? va_arg(ap, long) : width == 2 ? va_arg(ap, long long)
                                                                                                    : (int64_t)va_arg(ap, ptrdiff_t);
            if (v < 0) {
                line_put(l, "-", 1);
                line_number(l, 0 - (uint64_t)v, 10);
            } else {
                line_number(l, (uint64_t)v, 10);
            }
            break;
        }
        case 'u':
        case 'x': {
            uint64_t v = width == 0   ? va_arg(ap, unsigned)
                         : width == 1 ? va_arg(ap, unsigned long)
                         : width == 2 ? va_arg(ap, unsigned long long)
                                      : va_arg(ap, size_t);
            line_number(l, v, *p == 'u' ? 10 : 16);
            break;
        }
        case '%':
            line_put(l, "%", 1);
            break;
        }
    }
}

void trace_vlog(const char *format, va_list ap)
{
    common_errors_t saved = common_errors_save();
    runtime_log_target_t target = runtime_log_target();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    line_t l = {0};
    line_put(&l, "[tid=", 5);
    line_number(&l, target.tid, 10);
    line_put(&l, " t=", 3);
    line_number(&l, (uint64_t)now.QuadPart, 10);
    line_put(&l, "] ", 2);
    line_format(&l, format, ap);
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
