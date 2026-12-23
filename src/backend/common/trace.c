#include "common.h"
#include <malloc.h>

#if !defined(WINUC_WOW64_NATIVE)
const wchar_t * g_trace_dir = NULL;
uint64_t trace_fault_file = 0;
#else
extern uint64_t trace_fault_file;
static NTSTATUS (NTAPI *trace_write)(HANDLE, HANDLE, PVOID, PVOID,
    PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
static NTSTATUS (NTAPI *trace_counter)(PLARGE_INTEGER, PLARGE_INTEGER);
static NTSTATUS (NTAPI *trace_terminate)(HANDLE, NTSTATUS);

NTSTATUS trace_bind_ntdll(gaddr_t ntdll)
{
    gaddr_t address = 0;
    if (!pe_export_lookup(ntdll, "NtWriteFile", &address))
        return (NTSTATUS)0xc0000139;
    trace_write = (__typeof__(trace_write))(uintptr_t)address;
    if (!pe_export_lookup(ntdll, "NtQueryPerformanceCounter", &address))
        return (NTSTATUS)0xc0000139;
    trace_counter = (__typeof__(trace_counter))(uintptr_t)address;
    if (!pe_export_lookup(ntdll, "NtTerminateProcess", &address))
        return (NTSTATUS)0xc0000139;
    trace_terminate = (__typeof__(trace_terminate))(uintptr_t)address;
    return 0;
}

static void trace_native_write(HANDLE file, const void *bytes,
    DWORD size, DWORD *written)
{
    IO_STATUS_BLOCK result = {0};
    trace_write(file, NULL, NULL, NULL, &result, (void *)bytes, size, NULL, NULL);
    *written = (DWORD)result.Information;
}
#endif

/* bytes == NULL 只计长；否则调用方提供计长所得空间，不追加 NUL。 */
static uint64_t trace_format_number(char * bytes, uint64_t value, unsigned base)
{
    char * reversed = (char *)_alloca(64);
    unsigned length = 0;
    do {
        /* 四个16位字的除法只需要32位运算，PE32 不调用 CRT 的64位除法。 */
        uint32_t high = (uint32_t)(value >> 32);
        uint32_t low = (uint32_t)value;
        uint32_t middle = ((high % base) << 16) | (low >> 16);
        uint32_t last = ((middle % base) << 16) | (low & 0xffff);
        unsigned digit = last % base;
        reversed[length++] = "0123456789abcdef"[digit];
        value = ((uint64_t)(high / base) << 32)
            | ((uint64_t)(middle / base) << 16) | (last / base);
    } while (value != 0);
    if (bytes != NULL) {
        for (unsigned i = 0; i < length; ++i) {
            bytes[i] = reversed[length - i - 1];
        }
    }
    return length;
}

/* 当前 ABI 的 printf 参数；计长不执行 %n，填写时才消费其写入语义。 */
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
                : trace_format_number(local, value, base);
            if (conversion == 'X' || conversion == 'p') {
                for (uint64_t i = 0; i < size; ++i) {
                    if (local[i] >= 'a' && local[i] <= 'f') {
                        local[i] -= 'a' - 'A';
                    }
                }
            }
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
                uint64_t units = 0;
                while (character ? units < 1 : source[units] != 0) {
                    ++units;
                }
                char * encoded = (char *)_alloca((size_t)(units * 6 + 1));
                for (uint64_t i = 0; i < units; ++i) {
                    uint32_t code = source[i];
                    char sequence[6] = {0};
                    unsigned used = 0;
                    if (code >= 0xd800 && code <= 0xdbff && i + 1 < units
                        && source[i + 1] >= 0xdc00 && source[i + 1] <= 0xdfff) {
                        code = 0x10000 + ((code - 0xd800) << 10)
                            + (source[++i] - 0xdc00);
                    }
                    if (code >= 0xd800 && code <= 0xdfff) {
                        sequence[0] = '\\';
                        sequence[1] = 'u';
                        for (unsigned j = 0; j < 4; ++j) {
                            sequence[j + 2] = "0123456789ABCDEF"[(code >> (12 - 4 * j)) & 15];
                        }
                        used = 6;
                    } else if (code < 0x80) {
                        sequence[0] = (char)code;
                        used = 1;
                    } else if (code < 0x800) {
                        sequence[0] = (char)(0xc0 | (code >> 6));
                        sequence[1] = (char)(0x80 | (code & 63));
                        used = 2;
                    } else if (code < 0x10000) {
                        sequence[0] = (char)(0xe0 | (code >> 12));
                        sequence[1] = (char)(0x80 | ((code >> 6) & 63));
                        sequence[2] = (char)(0x80 | (code & 63));
                        used = 3;
                    } else {
                        sequence[0] = (char)(0xf0 | (code >> 18));
                        sequence[1] = (char)(0x80 | ((code >> 12) & 63));
                        sequence[2] = (char)(0x80 | ((code >> 6) & 63));
                        sequence[3] = (char)(0x80 | (code & 63));
                        used = 4;
                    }
                    if (!character && precision >= 0 && size + used > (uint64_t)precision) {
                        break;
                    }
                    for (unsigned j = 0; j < used; ++j) {
                        encoded[size++] = sequence[j];
                    }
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
                size += trace_format_number(number + size,
                    (uint64_t)(exponent < 0 ? -exponent : exponent), 10);
                text = number;
            } else {
                /* binary64 的有限值是整数乘2的幂。负幂乘5后成为精确十进制，
                 * 最多1074个小数位；1100字节足够保存全部有效数字。 */
                int binary_exponent = exponent_bits == 0 ? -1074 : (int)exponent_bits - 1075;
                mantissa |= exponent_bits != 0 ? UINT64_C(0x0010000000000000) : 0;
                unsigned digits = (unsigned)trace_format_number(local, mantissa, 10);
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
                    size += trace_format_number(number + size, magnitude, 10);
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

static uint64_t trace_format_prefix(char * bytes, uint32_t tid, uint64_t counter)
{
    const char first[] = "[tid=";
    const char middle[] = " t=";
    uint64_t size = sizeof(first) - 1;
    if (bytes != NULL) {
        for (unsigned i = 0; i < sizeof(first) - 1; ++i) bytes[i] = first[i];
    }
    size += trace_format_number(bytes != NULL ? bytes + size : NULL, tid, 10);
    if (bytes != NULL) {
        for (unsigned i = 0; i < sizeof(middle) - 1; ++i) bytes[size + i] = middle[i];
    }
    size += sizeof(middle) - 1;
    size += trace_format_number(bytes != NULL ? bytes + size : NULL, counter, 10);
    if (bytes != NULL) {
        bytes[size] = ']';
        bytes[size + 1] = ' ';
    }
    return size + 2;
}

#if !defined(WINUC_WOW64_NATIVE)
void trace_init(void)
{
    DWORD required = GetCurrentDirectoryW(0, NULL);
    const wchar_t directory_suffix[] = L"\\trace";
    wchar_t * directory = common_alloc(((uint64_t)required
        + sizeof(directory_suffix) / sizeof(wchar_t) - 1) * sizeof(wchar_t));
    DWORD length = GetCurrentDirectoryW(required, directory);
    for (unsigned i = 0; i < sizeof(directory_suffix) / sizeof(wchar_t); ++i) {
        directory[length + i] = directory_suffix[i];
    }
    CreateDirectoryW(directory, NULL);

    const wchar_t fault_suffix[] = L"\\runtime-fault.log";
    uint64_t directory_length = length + sizeof(directory_suffix) / sizeof(wchar_t) - 1;
    wchar_t * path = (wchar_t *)_alloca((size_t)(directory_length * sizeof(wchar_t)
        + sizeof(fault_suffix)));
    for (uint64_t i = 0; i < directory_length; ++i) path[i] = directory[i];
    for (unsigned i = 0; i < sizeof(fault_suffix) / sizeof(wchar_t); ++i) {
        path[directory_length + i] = fault_suffix[i];
    }
    trace_fault_file = (uint64_t)(uintptr_t)CreateFileW(path, GENERIC_WRITE,
        FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    g_trace_dir = directory;
}

#endif

void trace_vlog(const char * format, va_list args)
{
    LARGE_INTEGER counter = {0};
#if defined(WINUC_WOW64_NATIVE)
    DWORD tid = *(const DWORD *)((const BYTE *)NtCurrentTeb() + 0x48);
    trace_counter(&counter, NULL);
#else
    DWORD tid = GetCurrentThreadId();
    QueryPerformanceCounter(&counter);
#endif
    uint64_t prefix_size = trace_format_prefix(NULL, tid, (uint64_t)counter.QuadPart);
    va_list copy;
    va_copy(copy, args);
    uint64_t body_size = trace_format_body(NULL, format, copy);
    va_end(copy);
    char * text = (char *)_alloca((size_t)(prefix_size + body_size + 1));
    trace_format_prefix(text, tid, (uint64_t)counter.QuadPart);
    va_copy(copy, args);
    trace_format_body(text + prefix_size, format, copy);
    va_end(copy);
    uint64_t size = prefix_size + body_size;
    text[size++] = '\n';
    const uint64_t * thread_log_file = common_thread_tls();
    HANDLE file = (HANDLE)(uintptr_t)*thread_log_file;
    uint64_t offset = 0;
    while (offset < size) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
#if defined(WINUC_WOW64_NATIVE)
        trace_native_write(file, text + offset, requested, &written);
#else
        WriteFile(file, text + offset, requested, &written, NULL);
#endif
        offset += written;
    }
}

void trace_log(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    trace_vlog(format, args);
    va_end(args);
}

void common_failure_record(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    uint64_t size = trace_format_body(NULL, format, args);
    va_end(args);
    char * text = (char *)_alloca((size_t)(size + 1));
    va_start(args, format);
    trace_format_body(text, format, args);
    va_end(args);
    text[size++] = '\n';
    uint64_t offset = 0;
    while (offset < size) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
#if defined(WINUC_WOW64_NATIVE)
        trace_native_write((HANDLE)(uintptr_t)trace_fault_file, text + offset,
            requested, &written);
#else
        WriteFile((HANDLE)(uintptr_t)trace_fault_file, text + offset,
            requested, &written, NULL);
#endif
        offset += written;
    }
}

__declspec(noreturn) void common_failure_fatal(const char * format, ...)
{
    va_list args;
    va_start(args, format);
    uint64_t size = trace_format_body(NULL, format, args);
    va_end(args);
    char * text = (char *)_alloca((size_t)(size + 1));
    va_start(args, format);
    trace_format_body(text, format, args);
    va_end(args);
    text[size++] = '\n';
    uint64_t offset = 0;
    while (offset < size) {
        DWORD requested = size - offset > MAXDWORD ? MAXDWORD : (DWORD)(size - offset);
        DWORD written = 0;
#if defined(WINUC_WOW64_NATIVE)
        trace_native_write((HANDLE)(uintptr_t)trace_fault_file, text + offset,
            requested, &written);
#else
        WriteFile((HANDLE)(uintptr_t)trace_fault_file, text + offset,
            requested, &written, NULL);
#endif
        offset += written;
    }
#if defined(WINUC_WOW64_NATIVE)
    trace_terminate((HANDLE)(intptr_t)-1, (NTSTATUS)0xc0000001);
#else
    TerminateProcess(GetCurrentProcess(), (UINT)0xc0000001);
#endif
    __builtin_unreachable();
}
