/* Local primitive operations and fixed-profile conversions, not a CRT layer. */
#ifndef UC_WIN_HARDWARE_TEXT_INT_H
#define UC_WIN_HARDWARE_TEXT_INT_H
#include "hardware.h"
#if defined(UC_WIN_NATIVE64)
#include "backend/runtime/context_native.h"
#endif

static inline void hardware_bytes_copy(void *destination, const void *source, size_t size)
{
#if defined(UC_WIN_NATIVE64)
    volatile BYTE *out = destination;
    const volatile BYTE *in = source;
    for (size_t i = 0; i < size; i++) out[i] = in[i];
#else
    memcpy(destination, source, size);
#endif
}

static inline void hardware_bytes_zero(void *destination, size_t size)
{
#if defined(UC_WIN_NATIVE64)
    volatile BYTE *out = destination;
    for (size_t i = 0; i < size; i++) out[i] = 0;
#else
    memset(destination, 0, size);
#endif
}

static inline size_t hardware_wide_length(const wchar_t *text)
{
    const wchar_t *end = text;
    while (*end) end++;
    return (size_t)(end - text);
}

static inline wchar_t *hardware_wide_append(wchar_t *out, const wchar_t *text)
{
    while (*text) *out++ = *text++;
    *out = 0;
    return out;
}

/* Only profile strings use these ACP conversions. General A/W API behavior
 * remains with the original Win32 entry points in registry and device. */
static inline ULONG hardware_profile_ansi(char *out, ULONG capacity, const wchar_t *text)
{
#if defined(UC_WIN_NATIVE64)
    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    typedef NTSTATUS (NTAPI *convert_t)(char *, ULONG, ULONG *, const wchar_t *, ULONG);
    ULONG bytes = 0;
    NTSTATUS status = ((convert_t)(uintptr_t)context_native_configuration()->unicode_to_multibyte)(
        out, capacity, &bytes, text, (ULONG)((hardware_wide_length(text) + 1) * sizeof(wchar_t)));
    if (status < 0)
        common_failure_fatal64(&(common_failure_t){.operation = "RtlUnicodeToMultiByteN", .status = (uint32_t)status});
    common_native_errors_restore(&saved);
    return bytes;
#else
    common_errors_t saved = common_errors_save();
    int bytes = WideCharToMultiByte(CP_ACP, 0, text, -1, out, (int)capacity, NULL, NULL);
    if (bytes == 0)
        common_failure_fatal(&(common_failure_t){.operation = "WideCharToMultiByte", .status = GetLastError()});
    common_errors_restore(saved);
    return (ULONG)bytes;
#endif
}

static inline void hardware_profile_wide(wchar_t *out, ULONG capacity, const char *text)
{
#if defined(UC_WIN_NATIVE64)
    common_native_errors_t saved = {0};
    common_native_errors_save(&saved);
    typedef NTSTATUS (NTAPI *convert_t)(wchar_t *, ULONG, ULONG *, const char *, ULONG);
    ULONG length = 0;
    while (text[length]) length++;
    NTSTATUS status = ((convert_t)(uintptr_t)context_native_configuration()->multibyte_to_unicode)(
        out, capacity * sizeof(wchar_t), NULL, text, length + 1);
    if (status < 0)
        common_failure_fatal64(&(common_failure_t){.operation = "RtlMultiByteToUnicodeN", .status = (uint32_t)status});
    common_native_errors_restore(&saved);
#else
    common_errors_t saved = common_errors_save();
    MultiByteToWideChar(CP_ACP, 0, text, -1, out, (int)capacity);
    common_errors_restore(saved);
#endif
}
#endif
