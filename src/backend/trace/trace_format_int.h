/* Same UTF-8 formatting algorithm for HOST and native AMD64 logs. The sink
 * owns only this call's storage; native code counts then fills its stack line. */
#ifndef UC_WIN_TRACE_FORMAT_INT_H
#define UC_WIN_TRACE_FORMAT_INT_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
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
#endif
