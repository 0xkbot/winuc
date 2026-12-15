/* 本次编译 ABI 的局部字节操作；不调用另一种 ABI 的 CRT 导入。 */
#ifndef UC_WIN_COMMON_ABI_INT_H
#define UC_WIN_COMMON_ABI_INT_H
#if defined(UC_WIN_NATIVE64)
static inline void *common_abi_copy(void *destination, const void *source, size_t size)
{
    volatile unsigned char *out = destination;
    const volatile unsigned char *in = source;
    for (size_t i = 0; i < size; i++) out[i] = in[i];
    return destination;
}
static inline void *common_abi_set(void *destination, int value, size_t size)
{
    volatile unsigned char *out = destination;
    for (size_t i = 0; i < size; i++) out[i] = (unsigned char)value;
    return destination;
}
static inline int common_abi_compare(const void *left, const void *right, size_t size)
{
    const volatile unsigned char *a = left, *b = right;
    for (size_t i = 0; i < size; i++)
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    return 0;
}
#define memcpy common_abi_copy
#define memset common_abi_set
#define memcmp common_abi_compare
#endif
#endif
