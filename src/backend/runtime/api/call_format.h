#ifndef WINUC_CALL_FORMAT_H
#define WINUC_CALL_FORMAT_H

#include "backend/common/text_format.h"
#include <limits.h>
#if !defined(WINUC_WOW64_NATIVE)
#include <math.h>
#endif
#include "backend/common/common.h"
#include "backend/runtime/api/signature.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/memory/memory.h"

/* Each implementation supplies HOST allocation, formatting and the native memory query. */
#define CALL_FORMAT_POINTER_DEPTH 2

typedef struct abi_source {
    const runtime_cpu_state_t *cpu;
    gaddr_t stack;
    bool syscall;
} abi_source_t;

#if !defined(WINUC_WOW64_NATIVE)
/** @brief 将 x87 扩展浮点编码转换为日志使用的双精度值。
 * @param bytes 指向 10 字节扩展浮点值的小端编码。
 * @return 转换后的双精度值，包含无穷和 NaN。
 */
static double x87_to_double(const BYTE *bytes)
{
    uint64_t significand = 0;
    uint16_t exponent = 0;
    memcpy(&significand, bytes, 8);
    memcpy(&exponent, bytes + 8, 2);
    unsigned magnitude = exponent & 0x7fff;
    double value = 0;
    if (magnitude == 0x7fff) {
        value = (significand & UINT64_C(0x7fffffffffffffff)) ? NAN : INFINITY;
    } else {
        value = ldexp((double)significand, (int)(magnitude ? magnitude : 1) - 16383 - 63);
    }
    return (exponent & 0x8000) ? -value : value;
}
#endif

/** @brief 根据当前 ABI 的片段描述组装本次日志使用的逻辑值。
 * @param source 提供逻辑 CPU、原栈参数区及指令 ABI 标志。
 * @param location 生成签名提供的有效片段位置。
 * @param size 输出值的总字节数。
 * @param frame 容纳 size 字节的调用方缓冲区。
 */
static void value_fetch(const abi_source_t *source, const api_abi_location_t *location,
    uint64_t size, uint8_t *frame)
{
    const runtime_cpu_state_t *cpu = source->cpu;
    memset(frame, 0, (size_t)size);
    for (unsigned i = 0; i < location->count; ++i) {
        const api_abi_piece_t *piece = &location->pieces[i];
        uint8_t *output = frame + piece->value_offset;
        switch (piece->space) {
        case API_ABI_GPR: {
            unsigned index = piece->index;
#if defined(_WIN64)
            if (source->syscall && index == 1) index = 10;
#endif
            const uint8_t *value = (const uint8_t *)&cpu->gpr[index];
            memcpy(output, value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_VECTOR: {
            uint8_t value[32];
            memcpy(value, cpu->fx + 160 + piece->index * 16, 16);
            memcpy(value + 16, cpu->ymmh + piece->index * 16, 16);
            memcpy(output, value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_X87: {
#if defined(WINUC_WOW64_NATIVE)
            wow64_amd64_failure_status("AMD64 API signature x87 location", (NTSTATUS)0xc000007bu);
#else
            double value = x87_to_double(cpu->fx + 32 + piece->index * 16);
            if (piece->size == 4) {
                float narrow = (float)value;
                memcpy(output, &narrow, 4);
            } else memcpy(output, &value, 8);
            break;
#endif
        }
        case API_ABI_STACK:
            memcpy(output, (const void *)(uintptr_t)(source->stack + piece->source_offset),
                (size_t)piece->size);
            break;
        }
    }
}

typedef struct format_memory_range {
    gaddr_t base;
    uint64_t size;
    bool readable;
} format_memory_range_t;

typedef struct format_memory {
    format_memory_range_t ranges[4];
    unsigned recent;
    unsigned next;
} format_memory_t;

typedef struct text {
    char * data;
    uint64_t length, capacity;
} text_t;
typedef enum value_place_kind { VALUE_PLACE_FRAME, VALUE_PLACE_GUEST } value_place_kind_t;
typedef struct value_place {
    value_place_kind_t kind;
    const uint8_t * bytes;
    gaddr_t address;
} value_place_t;

/** @brief 向日志文本末尾追加字节，必要时扩容并保留终止符。
 * @param o 持有可扩容 UTF-8 文本缓冲区的对象。
 * @param s 本次借用的源字节。
 * @param n 要追加的字节数。
 */
static void put(text_t * o, const char * s, uint64_t n)
{
    uint64_t needed = o->length + n + 1;
    if (needed > o->capacity) {
        uint64_t capacity = o->capacity ? o->capacity * 2 : 128;
        if (capacity < needed) capacity = needed;
        char * data = CALL_FORMAT_ALLOC(capacity);
        if (o->length) memcpy(data, o->data, (size_t)o->length);
        if (o->data) CALL_FORMAT_FREE(o->data);
        o->data = data;
        o->capacity = capacity;
    }
    memcpy(o->data + o->length, s, (size_t)n);
    o->length += n;
    o->data[o->length] = 0;
}

/** @brief 追加带 0x 前缀的十六进制数值。
 * @param o 接收文本的累加器。
 * @param value 要显示的无符号数值。
 * @param digits 要填充的最小十六进制位数，零表示不填充。
 */
static void put_hex(text_t * o, uint64_t value, unsigned digits)
{
    char text[2 + 16] = {'0', 'x'};
    unsigned length = text_format_uint(text + 2, value, 16, digits, false);
    put(o, text, 2 + length);
}

/** @brief 直接打印空指针或全位为一的指针哨兵。
 * @param o 命中哨兵时接收文本的累加器。
 * @param address 当前 ABI 的指针数值。
 * @return 本次地址已作为哨兵输出时为 true。
 */
static bool put_pointer_sentinel(text_t * o, gaddr_t address)
{
    if (address == 0) put(o, "NULL", 4);
    else if (address == UINTPTR_MAX) put_hex(o, address, 0);
    else return false;
    return true;
}

/** @brief 追加带必要负号的十进制整数表示。
 * @param o 接收文本的累加器。
 * @param value 要打印的有符号数值。
 */
static void put_signed(text_t * o, int64_t value)
{
    char text[20];
    unsigned sign = value < 0;
    if (sign) text[0] = '-';
    uint64_t magnitude = sign ? 0 - (uint64_t)value : (uint64_t)value;
    unsigned length = text_format_uint(text + sign, magnitude, 10, 0, false);
    put(o, text, sign + length);
}

/** @brief 以日志格式追加双精度值、NaN 或无穷。
 * @param o 接收文本的累加器。
 * @param value 待打印的双精度数值。
 */
static void put_float(text_t * o, double value)
{
    if (__builtin_isnan(value)) { put(o, "NaN", 3); return; }
    if (__builtin_isinf(value)) {
        if (__builtin_signbit(value)) put(o, "-Infinity", 9);
        else put(o, "Infinity", 8);
        return;
    }
    char text[32] = {0};
    int length = CALL_FORMAT_SNPRINTF(text, sizeof(text), "%.17g", value);
    put(o, text, (uint64_t)length);
}

/** @brief 追加 Unicode 码点的 UTF-8 或日志转义表示。
 * @param o 接收文本的累加器。
 * @param code 待转义或编码的 Unicode 码点。
 */
static void put_codepoint(text_t * o, uint32_t code)
{
    switch (code) {
    case '"': put(o, "\\\"", 2); return;
    case '\\': put(o, "\\\\", 2); return;
    case '\n': put(o, "\\n", 2); return;
    case '\r': put(o, "\\r", 2); return;
    case '\t': put(o, "\\t", 2); return;
    case '\b': put(o, "\\b", 2); return;
    case '\f': put(o, "\\f", 2); return;
    }
    char encoded[6];
    unsigned length = code < 0x20 ? text_format_unicode_escape(encoded, (uint16_t)code, false)
        : text_format_utf8(encoded, code, false);
    put(o, encoded, length);
}

/** @brief 遍历计数 UTF-16 串并追加各码点的日志表示。
 * @param o 接收文本的累加器。
 * @param source 读取的 UTF-16 首址。
 * @param count 输入 UTF-16 代码单元数。
 */
static void put_wide(text_t * o, const wchar_t * source, uint64_t count)
{
    for (uint64_t i = 0; i < count;)
        put_codepoint(o, text_format_utf16_next(source, count, &i));
}

/** @brief 按输入字符宽度格式化计数字符串并添加引号。
 * @param o 接收文本的累加器。
 * @param address 已可读取的字符串首址。
 * @param unit 每个输入代码单元的字节数，ANSI 为 1，UTF-16 为 2。
 * @param count 输入代码单元数。
 */
static void put_text(text_t * o, gaddr_t address, uint64_t unit, uint64_t count)
{
    if (unit == 2) {
        put(o, "L\"", 2);
        put_wide(o, (const wchar_t *)(uintptr_t)address, count);
    } else {
        put(o, "\"", 1);
        if (count) {
            uint64_t length = 0;
            wchar_t * wide = ansi_to_wide((const char *)(uintptr_t)address, count, &length);
            put_wide(o, wide, length);
            CALL_FORMAT_FREE(wide);
        }
    }
    put(o, "\"", 1);
}

/** @brief 按真实系统区段取得格式化器可读取的连续长度。
 * @param memory 当前一条日志的近期查询区段缓存。
 * @param address 本次日志观察的起始地址。
 * @return 当前可读区段剩余字节数，无法展开时为零。
 */
static uint64_t format_readable_span(format_memory_t * memory, gaddr_t address)
{
    for (unsigned i = 0; i < ARRAYSIZE(memory->ranges); ++i) {
        unsigned index = (memory->recent + i) % ARRAYSIZE(memory->ranges);
        const format_memory_range_t * range = &memory->ranges[index];
        if (address >= range->base && address - range->base < range->size) {
            memory->recent = index;
            return range->readable ? range->size - (address - range->base) : 0;
        }
    }

    MEMORY_BASIC_INFORMATION info = {0};
    if (!format_query_memory(address, &info)) return 0;

    memory->recent = memory->next++ % ARRAYSIZE(memory->ranges);
    format_memory_range_t * range = &memory->ranges[memory->recent];
    *range = (format_memory_range_t){
        .base = (uintptr_t)info.BaseAddress,
        .size = info.RegionSize,
        .readable = info.State == MEM_COMMIT && memory_protection_readable(info.Protect),
    };
    return range->readable ? range->size - (address - range->base) : 0;
}

/** @brief 按系统区段推进，判定本次日志观察范围是否全可读。
 * @param memory 同一条日志使用的区段查询状态。
 * @param address 观察范围的起始地址。
 * @param size 要读取的字节数。
 * @return 完整范围可供格式化读取时为 true。
 */
static bool format_range_readable(format_memory_t * memory, gaddr_t address, uint64_t size)
{
    while (size) {
        uint64_t span = format_readable_span(memory, address);
        if (span >= size) return true;
        if (!span) return false;
        address += span;
        size -= span;
    }
    return true;
}

/** @brief 按网络字节序读取 16 位字段。
 * @param bytes 起始于高位字节的两字节输入。
 * @return 按主机整数表示的端口或 IPv6 字段值。
 */
static unsigned network_word(const uint8_t * bytes)
{
    return ((unsigned)bytes[0] << 8) | bytes[1];
}

/** @brief 追加带引号的 IPv4 或 IPv6 地址显示文本。
 * @param text 接收文本的累加器。
 * @param family AF_INET 或 AF_INET6。
 * @param ip 网络序地址字节，长度由 family 决定。
 */
static void put_ip(text_t * text, int family, const uint8_t * ip)
{
    char address[sizeof("ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff")] = {0};
    int length = family == AF_INET
        ? CALL_FORMAT_SNPRINTF(address, sizeof(address), "%u.%u.%u.%u",
            (unsigned)ip[0], (unsigned)ip[1], (unsigned)ip[2], (unsigned)ip[3])
        : CALL_FORMAT_SNPRINTF(address, sizeof(address), "%x:%x:%x:%x:%x:%x:%x:%x",
            network_word(ip), network_word(ip + 2), network_word(ip + 4), network_word(ip + 6),
            network_word(ip + 8), network_word(ip + 10), network_word(ip + 12), network_word(ip + 14));
    put(text, "\"", 1);
    put(text, address, (uint64_t)length);
    put(text, "\"", 1);
}

/** @brief 按实际返回时的可读性格式化 Windows IPv4 或 IPv6 套接字地址。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param address 入口保存的 SOCKADDR 指针值。
 * @param size 由实参给出的结构字节上界。
 */
static void format_sockaddr(text_t * text, format_memory_t * memory, gaddr_t address, uint64_t size)
{
    if (put_pointer_sentinel(text, address)) return;

    ADDRESS_FAMILY family = 0;
    if (size >= sizeof(family) && format_range_readable(memory, address, sizeof(family)))
        memcpy(&family, (const void *)(uintptr_t)address, sizeof(family));

    unsigned port = 0;
    ULONG scope_id = 0;
    if (family == AF_INET && size >= sizeof(SOCKADDR_IN) &&
        format_range_readable(memory, address, sizeof(SOCKADDR_IN))) {
        SOCKADDR_IN socket_address = {0};
        memcpy(&socket_address, (const void *)(uintptr_t)address, sizeof(socket_address));
        put(text, "{sa_family=AF_INET, address=", sizeof("{sa_family=AF_INET, address=") - 1);
        put_ip(text, family, (const uint8_t *)&socket_address.sin_addr);
        port = network_word((const uint8_t *)&socket_address.sin_port);
    } else if (family == AF_INET6 && size >= sizeof(SOCKADDR_IN6) &&
        format_range_readable(memory, address, sizeof(SOCKADDR_IN6))) {
        SOCKADDR_IN6 socket_address = {0};
        memcpy(&socket_address, (const void *)(uintptr_t)address, sizeof(socket_address));
        put(text, "{sa_family=AF_INET6, address=", sizeof("{sa_family=AF_INET6, address=") - 1);
        put_ip(text, family, (const uint8_t *)&socket_address.sin6_addr);
        port = network_word((const uint8_t *)&socket_address.sin6_port);
        scope_id = socket_address.sin6_scope_id;
    } else {
        put_hex(text, address, 0);
        return;
    }
    put(text, ", port=", sizeof(", port=") - 1);
    put_signed(text, port);
    if (scope_id) {
        put(text, ", scope_id=", sizeof(", scope_id=") - 1);
        put_signed(text, scope_id);
    }
    put(text, "}", 1);
}

/** @brief 在已可读范围内扫描首个零代码单元。
 * @param address 字符串片段首址。
 * @param unit 每个代码单元的字节数，使用 1 或 2。
 * @param limit 最多读取的代码单元数。
 * @return 首个零之前的代码单元数，范围内无零时为 limit。
 */
static uint64_t string_length(gaddr_t address, uint64_t unit, uint64_t limit)
{
    uint64_t count = 0;
    while (count < limit) {
        uint16_t value = 0;
        memcpy(&value, (const void *)(uintptr_t)(address + count * unit), (size_t)unit);
        if (value == 0) break;
        ++count;
    }
    return count;
}

/** @brief 从保存的目标地址格式化计数字符串，无法展开时显示地址。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param address 字符串起始地址。
 * @param unit 单个 ANSI 或 UTF-16 代码单元的字节数。
 * @param count 计数字符串的代码单元数。
 */
static void put_log_text(text_t * text, format_memory_t * memory, gaddr_t address,
    uint64_t unit, uint64_t count)
{
    if (count > (unit == 1 ? INT_MAX : UINT64_MAX / 2) ||
        !format_range_readable(memory, address, count * unit))
        put_hex(text, address, 0);
    else put_text(text, address, unit, count);
}

/** @brief 跨可读区段扫描零终止串，按原编码格式化完整文本。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param address 字符串起始地址。
 * @param unit 单个 ANSI 或 UTF-16 代码单元的字节数。
 */
static void put_log_string(text_t * text, format_memory_t * memory, gaddr_t address, uint64_t unit)
{
    gaddr_t cursor = address;
    for (;;) {
        uint64_t span = format_readable_span(memory, cursor);
        if (!span) break;
        uint64_t units = span / unit;
        if (!units) {
            /* A UTF-16 code unit may straddle two readable regions. */
            if (!format_range_readable(memory, cursor, unit)) break;
            units = 1;
        }
        uint64_t length = string_length(cursor, unit, units);
        cursor += length * unit;
        if (length < units) {
            uint64_t count = (cursor - address) / unit;
            if (unit == 1 && count > INT_MAX) break;
            put_text(text, address, unit, count);
            return;
        }
    }
    put_hex(text, address, 0);
}

/** @brief 从指定日志值载体的字节偏移处读取数据。
 * @param place 标识已捕获帧数据或可读 GUEST 值的位置。
 * @param offset 相对值起点的字节偏移。
 * @param out 接收数据的 HOST 缓冲区。
 * @param size 要复制的字节数。
 */
static void place_read(value_place_t place, uint64_t offset, void * out, uint64_t size)
{
    switch (place.kind) {
    case VALUE_PLACE_FRAME: memcpy(out, place.bytes + offset, (size_t)size); break;
    case VALUE_PLACE_GUEST:
        memcpy(out, (const void *)(uintptr_t)(place.address + offset), (size_t)size); break;
    }
}

/** @brief 在保持日志值载体种类的前提下定位成员或元素。
 * @param place 当前值的位置。
 * @param offset 相对该位置的字节偏移。
 * @return 移动到成员或元素的新位置。
 */
static value_place_t place_offset(value_place_t place, uint64_t offset)
{
    switch (place.kind) {
    case VALUE_PLACE_FRAME: place.bytes += offset; break;
    case VALUE_PLACE_GUEST: place.address += offset; break;
    }
    return place;
}

/** @brief 将既定范围的原始字节打印成十六进制序列。
 * @param text 接收文本的累加器。
 * @param place 已可读取的起始值位置。
 * @param size 要显示的字节数。
 */
static void format_bytes(text_t * text, value_place_t place, uint64_t size)
{
    put(text, "[", 1);
    for (uint64_t i = 0; i < size; ++i) {
        uint8_t byte = 0;
        char encoded[2];
        place_read(place, i, &byte, 1);
        text_format_uint(encoded, byte, 16, 2, false);
        if (i) put(text, " ", 1);
        put(text, encoded, 2);
    }
    put(text, "]", 1);
}

/** @brief 在返回日志中展开带实际大小的二进制缓冲区。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param address 入口保存的目标指针值。
 * @param size 本次要显示的缓冲区字节数。
 */
static void format_byte_buffer(text_t * text, format_memory_t * memory, gaddr_t address, uint64_t size)
{
    if (put_pointer_sentinel(text, address)) return;
    if (format_range_readable(memory, address, size))
        format_bytes(text, (value_place_t){VALUE_PLACE_GUEST, NULL, address}, size);
    else put_hex(text, address, 0);
}

/** @brief 按 HOSTENT 的实际 ABI 格式化由 NULL 终止的指针数组。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param address 指针数组的起始地址。
 * @param host 地址数组的地址族和元素宽度来源，别名字符串数组传 NULL。
 */
static void format_host_vector(text_t * text, format_memory_t * memory, uintptr_t address, const HOSTENT * host)
{
    if (put_pointer_sentinel(text, address)) return;
    put(text, "[", 1);
    bool separated = false;
    for (uintptr_t slot = address; ; slot += sizeof(uintptr_t)) {
        if (!format_range_readable(memory, slot, sizeof(uintptr_t))) {
            if (separated) put(text, ", ", 2);
            put_hex(text, slot, 0);
            break;
        }
        uintptr_t entry = 0;
        memcpy(&entry, (const void *)slot, sizeof(entry));
        if (!entry) break;
        if (separated) put(text, ", ", 2);
        separated = true;
        if (put_pointer_sentinel(text, entry)) continue;
        if (!host) put_log_string(text, memory, entry, 1);
        else if ((host->h_addrtype == AF_INET && host->h_length == (int)sizeof(IN_ADDR)) ||
                 (host->h_addrtype == AF_INET6 && host->h_length == (int)sizeof(IN6_ADDR))) {
            if (format_range_readable(memory, entry, (uint64_t)host->h_length))
                put_ip(text, host->h_addrtype, (const uint8_t *)entry);
            else put_hex(text, entry, 0);
        } else if (host->h_length > 0) format_byte_buffer(text, memory, entry, (uint64_t)host->h_length);
        else put_hex(text, entry, 0);
    }
    put(text, "]", 1);
}

/** @brief 读取当前 ABI 的 HOSTENT 并格式化名称、别名和地址列表。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param place 已可读的 HOSTENT 值位置。
 */
static void format_hostent(text_t * text, format_memory_t * memory, value_place_t place)
{
    HOSTENT host = {0};
    place_read(place, 0, &host, sizeof(host));
    put(text, "{h_name=", sizeof("{h_name=") - 1);
    uintptr_t name = (uintptr_t)host.h_name;
    if (!put_pointer_sentinel(text, name)) put_log_string(text, memory, name, 1);
    put(text, ", h_aliases=", sizeof(", h_aliases=") - 1);
    format_host_vector(text, memory, (uintptr_t)host.h_aliases, NULL);
    put(text, ", h_addrtype=", sizeof(", h_addrtype=") - 1);
    put_signed(text, host.h_addrtype);
    put(text, ", h_length=", sizeof(", h_length=") - 1);
    put_signed(text, host.h_length);
    put(text, ", h_addr_list=", sizeof(", h_addr_list=") - 1);
    format_host_vector(text, memory, (uintptr_t)host.h_addr_list, &host);
    put(text, "}", 1);
}

/** @brief 按类型或成员位域的声明宽度恢复有符号值。
 * @param value 低位保存原始字段的无符号数据。
 * @param bits 字段宽度，单位为位。
 * @return 扩展为 64 位的有符号数值。
 */
static int64_t sign_extend(uint64_t value, uint64_t bits)
{
    if (bits == 64) return (int64_t)value;
    uint64_t sign = UINT64_C(1) << (bits - 1);
    return (int64_t)((value ^ sign) - sign);
}

/** @brief 打印函数指针的数值以及能按地址查询到的名称。
 * @param text 接收文本的累加器。
 * @param address 要显示的实际地址值。
 */
static void put_function(text_t * text, gaddr_t address)
{
    if (put_pointer_sentinel(text, address)) return;
    put_hex(text, address, 0);
    const char * name = function_name(address);
    if (name) {
        put(text, "(", 1); put(text, name, CALL_FORMAT_STRLEN(name)); put(text, ")", 1);
    }
}

static void format_value(text_t *, format_memory_t *, value_place_t, const api_value_type_t *, unsigned);

/** @brief 在实际返回时按类型展开可读 GUEST 值，无可读范围时显示其地址。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param address 待显示对象的起始地址。
 * @param type 生成图提供的目标类型和长度。
 * @param depth 已有的指针展开深度。
 */
static void format_guest_value(text_t * text, format_memory_t * memory, gaddr_t address,
    const api_value_type_t * type, unsigned depth)
{
    if (format_range_readable(memory, address, type->size))
        format_value(text, memory, (value_place_t){VALUE_PLACE_GUEST, NULL, address}, type, depth);
    else put_hex(text, address, 0);
}

/** @brief 按 SDK 成员布局输出结构体、位域和计数字符串成员。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param place 当前结构体值的起始位置。
 * @param type 生成记录类型，给出成员类型和实际偏移。
 * @param depth 当前指针展开深度，传给成员格式化。
 */
static void format_record(text_t * text, format_memory_t * memory, value_place_t place,
    const api_value_type_t * type, unsigned depth)
{
    put(text, "{", 1);
    bool separated = false;
    uint16_t text_length = 0;
    if (type->kind == API_VALUE_ANSI_STRING || type->kind == API_VALUE_UNICODE_STRING) {
        for (uint64_t i = 0; i < type->count; ++i) {
            const api_value_field_t * field = &type->fields[i];
            if (field->name && CALL_FORMAT_STRCMP(field->name, "Length") == 0)
                place_read(place, field->bit_offset / 8, &text_length, sizeof(text_length));
        }
    }
    for (uint64_t i = 0; i < type->count; ++i) {
        const api_value_field_t * field = &type->fields[i];
        value_place_t member = place_offset(place, field->bit_offset / 8);
        if (!field->name && field->type->kind == API_VALUE_RECORD) {
            text_t nested = {0};
            format_record(&nested, memory, member, field->type, depth);
            if (nested.length > 2) {
                if (separated) put(text, ", ", 2);
                put(text, nested.data + 1, nested.length - 2);
                separated = true;
            }
            CALL_FORMAT_FREE(nested.data);
            continue;
        }
        if (separated) put(text, ", ", 2);
        separated = true;
        if (field->name) {
            put(text, field->name, CALL_FORMAT_STRLEN(field->name)); put(text, "=", 1);
        }
        if ((type->kind == API_VALUE_ANSI_STRING || type->kind == API_VALUE_UNICODE_STRING)
            && field->name && CALL_FORMAT_STRCMP(field->name, "Buffer") == 0) {
            uintptr_t pointer = 0;
            place_read(member, 0, &pointer, sizeof(pointer));
            if (!put_pointer_sentinel(text, pointer)) {
                uint64_t unit = type->kind == API_VALUE_UNICODE_STRING ? 2 : 1;
                put_log_text(text, memory, pointer, unit, text_length / unit);
            }
        } else if (field->bit_offset % 8 || field->bit_size != field->type->size * 8) {
            uint64_t value = 0;
            for (uint64_t bit = 0; bit < field->bit_size; ++bit) {
                uint8_t byte = 0;
                uint64_t position = field->bit_offset + bit;
                place_read(place, position / 8, &byte, 1);
                value |= (uint64_t)((byte >> (position % 8)) & 1) << bit;
            }
            if (field->type->kind == API_VALUE_SIGNED)
                put_signed(text, sign_extend(value, field->bit_size));
            else put_hex(text, value, 0);
        } else format_value(text, memory, member, field->type, depth);
    }
    put(text, "}", 1);
}

/** @brief 依据生成签名的类型类别格式化一个当前可读的日志值。
 * @param text 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param place 当前值所在的捕获帧或 GUEST 地址。
 * @param type 目标类型、字节宽度及可用布局。
 * @param depth 已有的指针展开深度，用于限制递归读取。
 */
static void format_value(text_t * text, format_memory_t * memory, value_place_t place,
    const api_value_type_t * type, unsigned depth)
{
    uint64_t value = 0;
    switch (type->kind) {
    case API_VALUE_SIGNED:
        place_read(place, 0, &value, type->size);
        put_signed(text, sign_extend(value, type->size * 8)); break;
    case API_VALUE_UNSIGNED:
        place_read(place, 0, &value, type->size); put_hex(text, value, 0); break;
    case API_VALUE_STATUS: {
        uint32_t status = 0;
        place_read(place, 0, &status, 4);
        put_hex(text, status, 8); break;
    }
    case API_VALUE_FLOAT: {
        double number = 0;
        if (type->size == 4) {
            float narrow = 0;
            place_read(place, 0, &narrow, 4); number = narrow;
        } else place_read(place, 0, &number, 8);
        put_float(text, number); break;
    }
    case API_VALUE_POINTER:
        place_read(place, 0, &value, type->size);
        if (put_pointer_sentinel(text, value)) break;
        if (depth >= CALL_FORMAT_POINTER_DEPTH || !type->element || !type->element->size)
            put_hex(text, value, 0);
        else format_guest_value(text, memory, value, type->element, depth + 1);
        break;
    case API_VALUE_FUNCTION_POINTER:
        place_read(place, 0, &value, type->size); put_function(text, value); break;
    case API_VALUE_SOCKADDR_POINTER:
    case API_VALUE_BYTES_POINTER:
        place_read(place, 0, &value, type->size);
        if (!put_pointer_sentinel(text, value)) put_hex(text, value, 0);
        break;
    case API_VALUE_ANSI:
    case API_VALUE_UTF16:
        place_read(place, 0, &value, type->size);
        if (put_pointer_sentinel(text, value)) break;
        if (value < 0x10000) { put(text, "#", 1); put_signed(text, (int64_t)value); }
        else put_log_string(text, memory, value, type->kind == API_VALUE_UTF16 ? 2 : 1);
        break;
    case API_VALUE_RECORD:
    case API_VALUE_ANSI_STRING:
    case API_VALUE_UNICODE_STRING:
        format_record(text, memory, place, type, depth); break;
    case API_VALUE_HOSTENT:
        format_hostent(text, memory, place); break;
    case API_VALUE_ARRAY:
        if (type->element->kind == API_VALUE_ANSI || type->element->kind == API_VALUE_UTF16) {
            uint64_t size = type->count * type->element->size;
            uint8_t * bytes = CALL_FORMAT_ALLOC(size);
            place_read(place, 0, bytes, size);
            gaddr_t address = (uintptr_t)bytes;
            uint64_t unit = type->element->size;
            put_text(text, address, unit, string_length(address, unit, type->count));
            CALL_FORMAT_FREE(bytes);
        } else {
            put(text, "[", 1);
            for (uint64_t i = 0; i < type->count; ++i) {
                if (i) put(text, ", ", 2);
                format_value(text, memory, place_offset(place, i * type->element->size), type->element, depth);
            }
            put(text, "]", 1);
        }
        break;
    case API_VALUE_UNKNOWN:
    case API_VALUE_UNION:
        format_bytes(text, place, type->size); break;
    }
}

/* The returned text is owned by the current compilation unit's allocator. */
#if defined(WINUC_WOW64_NATIVE)
char *wow64_amd64_api_format_wide(const wchar_t *source, uint64_t count)
#else
char *call_format_wide(const wchar_t *source, uint64_t count)
#endif
{
    text_t text = {0};
    put_text(&text, (gaddr_t)(uintptr_t)source, 2, count);
    return text.data;
}

/** @brief 采集调用名称、入口实参和隐藏返回地址。
 * @param name NUL 结尾的实际调用名称或序号文本。
 * @param source 本次 ABI 的实参来源。
 * @param signature 生成的调用签名，可为 NULL 以只保存名称。
 * @param allocate 用于取得整块记录存储的字节分配函数。
 * @param arguments 接收数据块内的实参区首址，没有实参时为 NULL。
 * @param result_address 接收入口隐藏返回对象地址，无间接结果时为零。
 * @return 自有数据块的基址及名称首址，由记录持有。
 */
static char * call_capture_data(const char * name, const abi_source_t * source,
    const api_signature_t * signature, void * (*allocate)(uint64_t), uint8_t ** arguments,
    gaddr_t *result_address)
{
    uintptr_t result = 0;
    if (signature && signature->ret.type && signature->ret.location->mode == API_ABI_INDIRECT)
        value_fetch(source, signature->ret.location, sizeof(result), (uint8_t *)&result);
    *result_address = result;

    size_t name_size = CALL_FORMAT_STRLEN(name) + 1;
    unsigned count = signature ? signature->count : 0;
    uint64_t argument_size = 0;
    for (unsigned i = 0; i < count; ++i) argument_size += signature->args[i].value.type->size;

    char * data = allocate(name_size + argument_size);
    memcpy(data, name, name_size);
    *arguments = NULL;
    if (!argument_size) return data;

    uint8_t * bytes = (uint8_t *)data + name_size;
    *arguments = bytes;
    uint64_t offset = 0;
    for (unsigned i = 0; i < count; ++i) {
        const api_value_spec_t * value = &signature->args[i].value;
        if (value->location->mode == API_ABI_INDIRECT) {
            uintptr_t address = 0;
            value_fetch(source, value->location, sizeof(address), (uint8_t *)&address);
            memcpy(bytes + offset, (const void *)address, (size_t)value->type->size);
        } else value_fetch(source, value->location, value->type->size, bytes + offset);
        offset += value->type->size;
    }
    return data;
}

/** @brief 从入口快照格式化单个参数，以及签名提供的长度关联目标。
 * @param line 接收文本的累加器。
 * @param memory 当前日志的区段查询状态。
 * @param arguments 入口按签名顺序保存的连续实参字节。
 * @param signature 提供参数类型、大小及长度关系的签名。
 * @param index 本次要打印的零基参数下标。
 */
static void format_argument(text_t * line, format_memory_t * memory, const uint8_t * arguments,
    const api_signature_t * signature, unsigned index)
{
    uint64_t offset = 0;
    for (unsigned i = 0; i < index; ++i) offset += signature->args[i].value.type->size;
    const api_parameter_t * parameter = &signature->args[index];
    const api_value_type_t * type = parameter->value.type;
    if (parameter->extent) {
        unsigned reference = (unsigned)(parameter->extent < 0 ? -parameter->extent : parameter->extent) - 1;
        uint64_t reference_offset = 0;
        for (unsigned i = 0; i < reference; ++i) reference_offset += signature->args[i].value.type->size;
        const api_value_type_t * count_type = signature->args[reference].value.type;
        uint64_t count = 0, address = 0;
        memcpy(&count, arguments + reference_offset, (size_t)count_type->size);
        memcpy(&address, arguments + offset, (size_t)type->size);
        if (type->kind == API_VALUE_SOCKADDR_POINTER || type->kind == API_VALUE_BYTES_POINTER) {
            if (count_type->kind == API_VALUE_SIGNED && sign_extend(count, count_type->size * 8) < 0) {
                if (!put_pointer_sentinel(line, address)) put_hex(line, address, 0);
            } else if (type->kind == API_VALUE_SOCKADDR_POINTER) format_sockaddr(line, memory, address, count);
            else format_byte_buffer(line, memory, address, count);
            return;
        }
        uint64_t unit = type->kind == API_VALUE_UTF16 ? 2 : 1;
        if (parameter->extent < 0) count /= unit;
        if (address >= 0x10000) {
            if (!put_pointer_sentinel(line, address)) put_log_text(line, memory, address, unit, count);
            return;
        }
    }
    format_value(line, memory, (value_place_t){VALUE_PLACE_FRAME, arguments ? arguments + offset : NULL, 0},
        type, 0);
}

/** @brief 组合实际返回时的调用签名、入口参数及返回结果文本。
 * @param signature 提供名称、形参与结果布局的生成签名。
 * @param arguments 入口已保存的实参数据块。
 * @param result_address 间接返回值使用的入口隐藏缓冲区地址。
 * @param source 当前实际返回的 ABI 取值来源，供直接结果读取。
 * @return 持有格式化文本的缓冲区对象，调用方按本编译单元绑定的释放器归还 data。
 */
static text_t format_call(const api_signature_t * signature,
    const uint8_t * arguments, gaddr_t result_address, const abi_source_t * source)
{
    text_t line = {0};
    format_memory_t memory = {0};
    put(&line, signature->name, CALL_FORMAT_STRLEN(signature->name));
    put(&line, "(", 1);
    for (unsigned i = 0; i < signature->count; ++i) {
        if (i) put(&line, ", ", 2);
        format_argument(&line, &memory, arguments, signature, i);
    }
    put(&line, ")", 1);
    const api_value_spec_t * result = &signature->ret;
    if (result->type) {
        put(&line, " 返回=", sizeof(" 返回=") - 1);
        if (result->location->mode == API_ABI_INDIRECT) {
            if (!put_pointer_sentinel(&line, result_address))
                format_guest_value(&line, &memory, result_address, result->type, 0);
        } else {
            /* sigdb Plan emits at most four packed HVA leaves of up to 32 bytes each. */
            uint8_t bytes[4 * 32];
            value_fetch(source, result->location, result->type->size, bytes);
            format_value(&line, &memory, (value_place_t){VALUE_PLACE_FRAME, bytes, 0}, result->type, 0);
        }
    }
    return line;
}

#endif
