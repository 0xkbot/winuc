#ifndef WINUC_TRACE_FORMAT_H
#define WINUC_TRACE_FORMAT_H
#include <malloc.h>
#include <stdarg.h>
#include <windows.h>
#include "text_format.h"

/**
 * @brief 按当前 ABI 的 printf 格式生成日志正文，宽字符按 UTF-8 输出。
 * @param[out] bytes 正文缓冲区，NULL 时只计长且不执行 `%n` 写入。
 * @param format UTF-8 格式串。
 * @param args 供本轮格式化遍历的当前 ABI 变参列表。
 * @return 正文长度，单位为字节，不含 NUL。
 */
static uint64_t trace_format_body(char * bytes, const char * format, va_list args)
{
    uint64_t count = 0;
    char * local = (char *)_alloca(1100);
    while (*format != '\0') {
        if (*format != '%') {
            if (bytes != NULL) {
                bytes[count] = *format;
            }
            ++count;
            ++format;
            continue;
        }
        ++format;
        bool left = false;
        bool plus = false;
        bool space = false;
        bool alternate = false;
        bool zero = false;
        while (*format == '-' || *format == '+' || *format == ' '
            || *format == '#' || *format == '0') {
            left |= *format == '-';
            plus |= *format == '+';
            space |= *format == ' ';
            alternate |= *format == '#';
            zero |= *format == '0';
            ++format;
        }
        uint64_t width = 0;
        if (*format == '*') {
            int requested = va_arg(args, int);
            left |= requested < 0;
            width = requested < 0 ? (uint64_t)-(int64_t)requested
                : (uint64_t)requested;
            ++format;
        } else {
            while (*format >= '0' && *format <= '9') {
                width = width * 10 + (unsigned)(*format++ - '0');
            }
        }
        int precision = -1;
        if (*format == '.') {
            ++format;
            precision = 0;
            if (*format == '*') {
                precision = va_arg(args, int);
                ++format;
            } else {
                while (*format >= '0' && *format <= '9') {
                    precision = precision * 10 + (*format++ - '0');
                }
            }
        }
        /* H=hh，q=ll/I64；Windows 的 long 与 int 同为32位。 */
        char length = '\0';
        if (*format == 'h' || *format == 'l') {
            length = *format++;
            if (*format == length) {
                ++format;
                length = length == 'h' ? 'H' : 'q';
            }
        } else if (*format == 'j' || *format == 'z' || *format == 't'
            || *format == 'L' || *format == 'w') {
            length = *format++;
        } else if (*format == 'I') {
            ++format;
            length = 'z';
            if (format[0] == '6' && format[1] == '4') {
                length = 'q';
                format += 2;
            } else if (format[0] == '3' && format[1] == '2') {
                length = '\0';
                format += 2;
            }
        }
        char conversion = *format++;
        const char * text = local;
        uint64_t size = 0;
        char sign = '\0';
        const char * prefix = "";
        unsigned prefix_size = 0;
        uint64_t zeros = 0;
        bool integer = conversion == 'd' || conversion == 'i' || conversion == 'u'
            || conversion == 'o' || conversion == 'x' || conversion == 'X'
            || conversion == 'p';

        if (integer) {
            uint64_t value = 0;
            unsigned base = conversion == 'o' ? 8
                : (conversion == 'x' || conversion == 'X' || conversion == 'p') ? 16 : 10;
            bool negative = false;
            if (conversion == 'p') {
                value = (uint64_t)(uintptr_t)va_arg(args, void *);
                precision = (int)(sizeof(void *) * 2);
            } else if (conversion == 'd' || conversion == 'i') {
                int64_t number = 0;
                if (length == 'q') {
                    number = va_arg(args, long long);
                } else if (length == 'j') {
                    number = va_arg(args, intmax_t);
                } else if (length == 'z' || length == 't') {
                    number = va_arg(args, ptrdiff_t);
                } else if (length == 'l') {
                    number = va_arg(args, long);
                } else {
                    number = va_arg(args, int);
                    if (length == 'h') {
                        number = (short)number;
                    } else if (length == 'H') {
                        number = (signed char)number;
                    }
                }
                negative = number < 0;
                value = negative ? 0 - (uint64_t)number : (uint64_t)number;
                sign = negative ? '-' : plus ? '+' : space ? ' ' : '\0';
            } else if (length == 'q') {
                value = va_arg(args, unsigned long long);
            } else if (length == 'j') {
                value = va_arg(args, uintmax_t);
            } else if (length == 'z' || length == 't') {
                value = va_arg(args, size_t);
            } else if (length == 'l') {
                value = va_arg(args, unsigned long);
            } else {
                value = va_arg(args, unsigned int);
                if (length == 'h') {
                    value = (unsigned short)value;
                } else if (length == 'H') {
                    value = (unsigned char)value;
                }
            }
            size = value == 0 && precision == 0 ? 0
                : text_format_uint(local, value, base, 0, conversion == 'X' || conversion == 'p');
            if (precision >= 0 && (uint64_t)precision > size) {
                zeros = (uint64_t)precision - size;
            }
            if (alternate && base == 16 && value != 0 && conversion != 'p') {
                prefix = conversion == 'X' ? "0X" : "0x";
                prefix_size = 2;
            } else if (alternate && base == 8 && zeros == 0
                && (value != 0 || size == 0)) {
                prefix = "0";
                prefix_size = 1;
            }
            zero &= precision < 0;
        } else if (conversion == 's' || conversion == 'c' || conversion == 'S'
            || conversion == 'C') {
            zero = false;
            bool character = conversion == 'c' || conversion == 'C';
            bool wide = length == 'l' || length == 'w'
                || ((conversion == 'S' || conversion == 'C') && length != 'h');
            if (wide) {
                wchar_t single[2] = {0};
                const wchar_t * source = NULL;
                if (character) {
                    single[0] = (wchar_t)va_arg(args, unsigned int);
                    source = single;
                } else {
                    source = va_arg(args, const wchar_t *);
                }
                uint64_t units = character ? 1 : 0;
                if (!character)
                    while (text_format_utf16_unit(source, units) != 0) ++units;
                char * encoded = (char *)_alloca((size_t)(units * 6 + 1));
                for (uint64_t i = 0; i < units;) {
                    uint32_t code = text_format_utf16_next(source, units, &i);
                    unsigned used = text_format_utf8(encoded + size, code, true);
                    if (!character && precision >= 0 && size + used > (uint64_t)precision) {
                        break;
                    }
                    size += used;
                }
                text = encoded;
            } else if (character) {
                local[0] = (char)va_arg(args, int);
                size = 1;
            } else {
                text = va_arg(args, const char *);
                while ((precision < 0 || size < (uint64_t)precision) && text[size] != '\0') {
                    ++size;
                }
            }
        } else if (conversion == 'f' || conversion == 'F' || conversion == 'e'
            || conversion == 'E' || conversion == 'g' || conversion == 'G'
            || conversion == 'a' || conversion == 'A') {
            double value = length == 'L' ? (double)va_arg(args, long double)
                : va_arg(args, double);
            uint64_t bits = 0;
            /* 位复制不安装浮点环境，也不调用 CRT。 */
            const unsigned char * raw = (const unsigned char *)&value;
            for (unsigned i = 0; i < sizeof(bits); ++i) {
                bits |= (uint64_t)raw[i] << (i * 8);
            }
            sign = (bits >> 63) != 0 ? '-' : plus ? '+' : space ? ' ' : '\0';
            unsigned exponent_bits = (unsigned)((bits >> 52) & 0x7ff);
            uint64_t mantissa = bits & UINT64_C(0x000fffffffffffff);
            bool upper = conversion == 'F' || conversion == 'E'
                || conversion == 'G' || conversion == 'A';
            if (exponent_bits == 0x7ff) {
                text = mantissa != 0 ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
                size = 3;
                zero = false;
            } else if (conversion == 'a' || conversion == 'A') {
                int exponent = exponent_bits == 0 ? (mantissa == 0 ? 0 : -1022)
                    : (int)exponent_bits - 1023;
                uint64_t significand = mantissa
                    | (exponent_bits != 0 ? UINT64_C(0x0010000000000000) : 0);
                if (precision < 0) {
                    precision = 13;
                    while (precision > 0 && ((significand >> (4 * (13 - precision))) & 15) == 0) {
                        --precision;
                    }
                } else if (precision < 13) {
                    unsigned shift = 52 - (unsigned)precision * 4;
                    uint64_t retained = significand >> shift;
                    uint64_t remainder = significand & ((UINT64_C(1) << shift) - 1);
                    uint64_t half = UINT64_C(1) << (shift - 1);
                    retained += remainder > half || (remainder == half && (retained & 1) != 0);
                    significand = retained << shift;
                }
                char * number = (char *)_alloca((size_t)precision + 32);
                const char * alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
                prefix = upper ? "0X" : "0x";
                prefix_size = 2;
                number[size++] = alphabet[significand >> 52];
                if (precision != 0 || alternate) {
                    number[size++] = '.';
                }
                for (int i = 0; i < precision; ++i) {
                    number[size++] = i < 13 ? alphabet[(significand >> (48 - i * 4)) & 15] : '0';
                }
                number[size++] = upper ? 'P' : 'p';
                number[size++] = exponent < 0 ? '-' : '+';
                size += text_format_uint(number + size,
                    (uint64_t)(exponent < 0 ? -exponent : exponent), 10, 0, false);
                text = number;
            } else {
                /* binary64 的有限值是整数乘2的幂。负幂乘5后成为精确十进制，
                 * 最多1074个小数位；1100字节足够保存全部有效数字。 */
                int binary_exponent = exponent_bits == 0 ? -1074 : (int)exponent_bits - 1075;
                mantissa |= exponent_bits != 0 ? UINT64_C(0x0010000000000000) : 0;
                unsigned digits = text_format_uint(local, mantissa, 10, 0, false);
                for (unsigned i = 0; i < digits / 2; ++i) {
                    char swap = local[i];
                    local[i] = local[digits - 1 - i];
                    local[digits - 1 - i] = swap;
                }
                for (unsigned i = 0; i < digits; ++i) {
                    local[i] -= '0';
                }
                unsigned factor = binary_exponent < 0 ? 5 : 2;
                unsigned steps = (unsigned)(binary_exponent < 0 ? -binary_exponent : binary_exponent);
                if (mantissa == 0) {
                    steps = 0;
                }
                for (unsigned step = 0; step < steps; ++step) {
                    unsigned carry = 0;
                    for (unsigned i = 0; i < digits; ++i) {
                        unsigned product = (unsigned)local[i] * factor + carry;
                        local[i] = (char)(product % 10);
                        carry = product / 10;
                    }
                    if (carry != 0) {
                        local[digits++] = (char)carry;
                    }
                }
                for (unsigned i = 0; i < digits / 2; ++i) {
                    char swap = local[i];
                    local[i] = local[digits - 1 - i];
                    local[digits - 1 - i] = swap;
                }
                for (unsigned i = 0; i < digits; ++i) {
                    local[i] += '0';
                }
                int exponent = mantissa == 0 ? 0 : (int)digits - 1
                    + (binary_exponent < 0 ? binary_exponent : 0);
                bool general = conversion == 'g' || conversion == 'G';
                bool scientific = conversion == 'e' || conversion == 'E';
                precision = precision < 0 ? 6 : general && precision == 0 ? 1 : precision;
                int64_t keep = general ? precision : scientific ? (int64_t)precision + 1
                    : (int64_t)exponent + 1 + precision;
                if (keep >= 0 && (uint64_t)keep < digits) {
                    bool round = local[keep] > '5';
                    if (local[keep] == '5') {
                        round = keep > 0 && ((local[keep - 1] - '0') & 1) != 0;
                        for (unsigned i = (unsigned)keep + 1; i < digits; ++i) {
                            round |= local[i] != '0';
                        }
                    }
                    if (keep == 0) {
                        local[0] = round ? '1' : '0';
                        digits = 1;
                        exponent = round ? exponent + 1 : 0;
                    } else {
                        digits = (unsigned)keep;
                        for (unsigned i = digits; round && i > 0;) {
                            --i;
                            if (local[i] != '9') {
                                ++local[i];
                                round = false;
                            } else {
                                local[i] = '0';
                            }
                        }
                        if (round) {
                            local[0] = '1';
                            ++exponent;
                        }
                    }
                } else if (keep < 0) {
                    digits = 1;
                    local[0] = '0';
                    exponent = 0;
                }
                if (general) {
                    scientific = exponent < -4 || exponent >= precision;
                    if (!alternate) {
                        while (digits > 1 && local[digits - 1] == '0') {
                            --digits;
                        }
                    }
                }
                int64_t fraction = precision;
                if (general) {
                    fraction = (alternate ? precision : (int64_t)digits)
                        - (scientific ? 1 : (int64_t)exponent + 1);
                    if (fraction < 0) {
                        fraction = 0;
                    }
                }
                uint64_t whole = scientific || exponent < 0 ? 1 : (uint64_t)exponent + 1;
                char * number = (char *)_alloca((size_t)(whole + fraction + 32));
                for (uint64_t i = 0; i < whole; ++i) {
                    number[size++] = exponent < 0 && !scientific ? '0'
                        : i < digits ? local[i] : '0';
                }
                if (fraction != 0 || alternate) {
                    number[size++] = '.';
                }
                for (int64_t i = 0; i < fraction; ++i) {
                    int64_t index = (scientific ? 1 : (int64_t)exponent + 1) + i;
                    number[size++] = index >= 0 && (uint64_t)index < digits ? local[index] : '0';
                }
                if (scientific) {
                    number[size++] = upper ? 'E' : 'e';
                    number[size++] = exponent < 0 ? '-' : '+';
                    unsigned magnitude = (unsigned)(exponent < 0 ? -exponent : exponent);
                    if (magnitude < 10) {
                        number[size++] = '0';
                    }
                    size += text_format_uint(number + size, magnitude, 10, 0, false);
                }
                text = number;
            }
        } else if (conversion == 'n') {
            if (length == 'q') {
                long long * target = va_arg(args, long long *);
                if (bytes != NULL) *target = (long long)count;
            } else if (length == 'j') {
                intmax_t * target = va_arg(args, intmax_t *);
                if (bytes != NULL) *target = (intmax_t)count;
            } else if (length == 'z' || length == 't') {
                ptrdiff_t * target = va_arg(args, ptrdiff_t *);
                if (bytes != NULL) *target = (ptrdiff_t)count;
            } else if (length == 'l') {
                long * target = va_arg(args, long *);
                if (bytes != NULL) *target = (long)count;
            } else if (length == 'h') {
                short * target = va_arg(args, short *);
                if (bytes != NULL) *target = (short)count;
            } else if (length == 'H') {
                signed char * target = va_arg(args, signed char *);
                if (bytes != NULL) *target = (signed char)count;
            } else {
                int * target = va_arg(args, int *);
                if (bytes != NULL) *target = (int)count;
            }
            continue;
        } else if (conversion == '%') {
            local[0] = '%';
            size = 1;
            zero = false;
        } else {
            /* 后端静态格式串遵守 printf 契约，非法格式不是可恢复的日志结果。 */
            __builtin_unreachable();
        }

        uint64_t occupied = size + zeros + prefix_size + (sign != '\0');
        uint64_t padding = width > occupied ? width - occupied : 0;
        if (zero && !left) {
            zeros += padding;
            padding = 0;
        }
        if (bytes == NULL) {
            count += size + zeros + prefix_size + (sign != '\0') + padding;
            continue;
        }
        if (!left) {
            for (uint64_t i = 0; i < padding; ++i) bytes[count++] = ' ';
        }
        if (sign != '\0') bytes[count++] = sign;
        for (unsigned i = 0; i < prefix_size; ++i) bytes[count++] = prefix[i];
        for (uint64_t i = 0; i < zeros; ++i) bytes[count++] = '0';
        for (uint64_t i = 0; i < size; ++i) bytes[count++] = text[i];
        if (left) {
            for (uint64_t i = 0; i < padding; ++i) bytes[count++] = ' ';
        }
    }
    return count;
}

/**
 * @brief 生成带真实线程 ID 和 QPC 计数的日志前缀。
 * @param[out] bytes 前缀缓冲区，NULL 时只计长。
 * @param tid Windows 线程 ID。
 * @param counter 原始 QPC 计数。
 * @return 前缀长度，单位为字节，不含 NUL。
 */
static uint64_t trace_format_prefix(char * bytes, uint32_t tid, uint64_t counter)
{
    const char first[] = "[tid=";
    const char middle[] = " t=";
    uint64_t size = sizeof(first) - 1;
    if (bytes != NULL) {
        for (unsigned i = 0; i < sizeof(first) - 1; ++i) bytes[i] = first[i];
    }
    size += text_format_uint(bytes != NULL ? bytes + size : NULL, tid, 10, 0, false);
    if (bytes != NULL) {
        for (unsigned i = 0; i < sizeof(middle) - 1; ++i) bytes[size + i] = middle[i];
    }
    size += sizeof(middle) - 1;
    size += text_format_uint(bytes != NULL ? bytes + size : NULL, counter, 10, 0, false);
    if (bytes != NULL) {
        bytes[size] = ']';
        bytes[size + 1] = ' ';
    }
    return size + 2;
}

/**
 * @brief 按实际 ABI 同步写入一段日志字节的回调。
 * @param file 目标文件句柄。
 * @param bytes 本次写入借用的字节区。
 * @param size 请求写入的字节数。
 * @param[out] written 接收实际写入的字节数。
 * @return 系统写入是否成功。
 */
typedef bool (*trace_write_chunk_t)(HANDLE file, const char *bytes, DWORD size, DWORD *written);

/**
 * @brief 组装完整日志行并同步写入，遇写入失败或零进度结束本次输出。
 * @param file 目标日志文件句柄。
 * @param with_prefix 是否包含线程 ID 和 QPC 前缀。
 * @param tid 前缀记录的 Windows 线程 ID。
 * @param counter 前缀记录的原始 QPC 计数。
 * @param format 正文的 UTF-8 格式串。
 * @param args 当前 ABI 的变参列表，计长与填写各遍历一份副本。
 * @param write_chunk 写入目标文件的本 ABI 回调。
 */
static void trace_write_line(HANDLE file, bool with_prefix, uint32_t tid, uint64_t counter,
    const char *format, va_list args, trace_write_chunk_t write_chunk)
{
    uint64_t prefix_size = with_prefix ? trace_format_prefix(NULL, tid, counter) : 0;
    va_list copy;
    va_copy(copy, args);
    uint64_t body_size = trace_format_body(NULL, format, copy);
    va_end(copy);

    char *text = (char *)_alloca((size_t)(prefix_size + body_size + 1));
    if (with_prefix) trace_format_prefix(text, tid, counter);
    va_copy(copy, args);
    trace_format_body(text + prefix_size, format, copy);
    va_end(copy);
    uint64_t size = prefix_size + body_size;
    text[size++] = '\n';

    for (uint64_t offset = 0; offset < size;) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
        if (!write_chunk(file, text + offset, requested, &written) || written == 0) break;
        offset += written;
    }
}

#endif
