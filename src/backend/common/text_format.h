#ifndef WINUC_TEXT_FORMAT_H
#define WINUC_TEXT_FORMAT_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 格式化无符号整数，按最小位数在左侧补零。
 * @param[out] bytes 容纳数值及补零的缓冲区，NULL 时只计长。
 * @param value 要格式化的整数。
 * @param base 进制，当前数字表支持二至十六进制。
 * @param digits 最小输出位数。
 * @param upper 为 true 时使用大写字母数字。
 * @return 写入或所需字节数，不含 NUL。
 */
static inline unsigned text_format_uint(char *bytes, uint64_t value, unsigned base,
    unsigned digits, bool upper)
{
    const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char reversed[64];
    unsigned length = 0;
    do {
        /* Keep division in 32-bit arithmetic for the PE32 diagnostic path. */
        uint32_t high = (uint32_t)(value >> 32);
        uint32_t low = (uint32_t)value;
        uint32_t middle = ((high % base) << 16) | (low >> 16);
        uint32_t last = ((middle % base) << 16) | (low & 0xffff);
        reversed[length++] = alphabet[last % base];
        value = ((uint64_t)(high / base) << 32)
            | ((uint64_t)(middle / base) << 16) | (last / base);
    } while (value != 0);

    unsigned size = digits > length ? digits : length;
    if (bytes) {
        unsigned padding = size - length;
        for (unsigned i = 0; i < padding; ++i) bytes[i] = '0';
        for (unsigned i = 0; i < length; ++i) bytes[padding + i] = reversed[length - i - 1];
    }
    return size;
}

/**
 * @brief 从 UTF-16LE 字节区读取指定码元，支持未对齐的输入地址。
 * @param source UTF-16LE 字节区。
 * @param index 以码元为单位的零基偏移。
 * @return 读取的 16 位码元。
 */
static inline uint16_t text_format_utf16_unit(const void *source, uint64_t index)
{
    const unsigned char *unit = (const unsigned char *)source + index * 2;
    return (uint16_t)(unit[0] | ((unsigned)unit[1] << 8));
}

/**
 * @brief 读取下一个 UTF-16LE 码点，配对代理项消耗两个码元。
 * @param source UTF-16LE 字节区。
 * @param count 字节区可读取的总码元数。
 * @param[in,out] index 指向至少一个剩余码元的当前位置，读取后推进。
 * @return 解码后的码点，孤立代理项以原码元值交付。
 */
static inline uint32_t text_format_utf16_next(const void *source, uint64_t count, uint64_t *index)
{
    uint16_t first = text_format_utf16_unit(source, (*index)++);
    if (first >= 0xd800 && first <= 0xdbff && *index < count) {
        uint16_t second = text_format_utf16_unit(source, *index);
        if (second >= 0xdc00 && second <= 0xdfff) {
            ++*index;
            return 0x10000 + (((uint32_t)first - 0xd800) << 10) + (second - 0xdc00);
        }
    }
    return first;
}

/**
 * @brief 将一个码元输出为六字节的 Unicode 转义。
 * @param[out] bytes 至少六字节的目标缓冲区。
 * @param unit 要转义的 16 位码元。
 * @param upper 为 true 时使用大写十六进制字母。
 * @return 写入的六字节，不追加 NUL。
 */
static inline unsigned text_format_unicode_escape(char *bytes, uint16_t unit, bool upper)
{
    bytes[0] = '\\';
    bytes[1] = 'u';
    return 2 + text_format_uint(bytes + 2, unit, 16, 4, upper);
}

/**
 * @brief 将一个码点编码为 UTF-8，孤立代理项用 Unicode 转义保留。
 * @param[out] bytes 容纳编码结果的缓冲区，最长六字节。
 * @param code 要输出的码点或孤立代理项。
 * @param upper 为 true 时使用大写十六进制转义字母。
 * @return 写入字节数，不含 NUL。
 */
static inline unsigned text_format_utf8(char *bytes, uint32_t code, bool upper)
{
    if (code < 0x80) {
        bytes[0] = (char)code;
        return 1;
    }
    if (code < 0x800) {
        bytes[0] = (char)(0xc0 | (code >> 6));
        bytes[1] = (char)(0x80 | (code & 63));
        return 2;
    }
    if (code >= 0xd800 && code <= 0xdfff)
        return text_format_unicode_escape(bytes, (uint16_t)code, upper);
    if (code < 0x10000) {
        bytes[0] = (char)(0xe0 | (code >> 12));
        bytes[1] = (char)(0x80 | ((code >> 6) & 63));
        bytes[2] = (char)(0x80 | (code & 63));
        return 3;
    }
    bytes[0] = (char)(0xf0 | (code >> 18));
    bytes[1] = (char)(0x80 | ((code >> 12) & 63));
    bytes[2] = (char)(0x80 | ((code >> 6) & 63));
    bytes[3] = (char)(0x80 | (code & 63));
    return 4;
}

#endif
