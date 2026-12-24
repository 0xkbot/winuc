#ifndef WINUC_TEXT_FORMAT_H
#define WINUC_TEXT_FORMAT_H

#include <stdbool.h>
#include <stdint.h>

/* Write digits without a trailing NUL. A null destination only counts bytes.
 * The caller supplies space for the value and any leading zeroes. */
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

/* Read a UTF-16LE unit at a code-unit offset, including unaligned input. */
static inline uint16_t text_format_utf16_unit(const void *source, uint64_t index)
{
    const unsigned char *unit = (const unsigned char *)source + index * 2;
    return (uint16_t)(unit[0] | ((unsigned)unit[1] << 8));
}

/* The caller has at least one remaining unit. An isolated surrogate consumes one unit. */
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

/* Write one six-byte Unicode escape without a trailing NUL. */
static inline unsigned text_format_unicode_escape(char *bytes, uint16_t unit, bool upper)
{
    bytes[0] = '\\';
    bytes[1] = 'u';
    return 2 + text_format_uint(bytes + 2, unit, 16, 4, upper);
}

/* Caller supplies up to six bytes. Isolated surrogates use a Unicode escape. */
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
