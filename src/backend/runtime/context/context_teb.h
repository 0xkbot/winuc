#ifndef WINUC_CONTEXT_TEB_H
#define WINUC_CONTEXT_TEB_H
#include <stddef.h>
#include "backend/runtime/context/environment.h"

typedef enum context_teb_kind {
    CONTEXT_TEB32,
    CONTEXT_TEB64,
    CONTEXT_WOW64_TEB64,
#if defined(_WIN64)
    CONTEXT_NATIVE_TEB = CONTEXT_TEB64,
#else
    CONTEXT_NATIVE_TEB = CONTEXT_TEB32,
#endif
} context_teb_kind_t;

typedef struct context_teb_field {
    unsigned offset[2];
    unsigned width[2];
    unsigned saved;
} context_teb_field_t;

enum { CONTEXT_TEB64_LAST_FIELD = 0x1748 };

#define CONTEXT_TEB_ERROR_FIELDS(FIELD) \
    FIELD(last_error,         0x034, 4, 0x068, 4) \
    FIELD(last_status,        0xBF4, 4, 0x1250, 4)

/* The constant fields also define the fixed-width transfers at a switch. */
#define CONTEXT_TEB_FIELDS(FIELD) \
    FIELD(stack_base,         0x004, 4, 0x008, 8) \
    FIELD(stack_limit,        0x008, 4, 0x010, 8) \
    FIELD(deallocation_stack, 0xE0C, 4, 0x1478, 8) \
    FIELD(guaranteed_stack,   0xF78, 4, CONTEXT_TEB64_LAST_FIELD, 4) \
    CONTEXT_TEB_ERROR_FIELDS(FIELD)

#define CONTEXT_TEB_ENTRY(field, offset32, width32, offset64, width64) \
    {{offset32, offset64}, {width32, width64}, offsetof(context_teb_values_t, field)},
static const context_teb_field_t context_teb_fields[] = {
    CONTEXT_TEB_FIELDS(CONTEXT_TEB_ENTRY)
};
#undef CONTEXT_TEB_ENTRY

#define CONTEXT_TEB_SAVE_32(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(&values->field, teb + offset32, width32);
#define CONTEXT_TEB_SAVE_64(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(&values->field, teb + offset64, width64);
#define CONTEXT_TEB_INSTALL_32(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(teb + offset32, &values->field, width32);
#define CONTEXT_TEB_INSTALL_64(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(teb + offset64, &values->field, width64);

/**
 * @brief 保存当前真实 TEB 的 LastErrorValue 和 LastStatusValue。
 * @param[out] values 仅写入其中的两项错误值。
 * @param teb 持有当前错误值的真实 TEB。
 * @param amd64 true 使用 AMD64 TEB 偏移，false 使用 x86。
 */
static inline __attribute__((always_inline)) void context_teb_save_errors(
    context_teb_values_t *values, const BYTE *teb, bool amd64)
{
    if (amd64) {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_SAVE_64)
    } else {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_SAVE_32)
    }
}

/**
 * @brief 把已保存的 LastErrorValue 和 LastStatusValue 写回真实 TEB。
 * @param values 提供两项错误值的线程环境记录。
 * @param[out] teb 接收错误值的真实 TEB。
 * @param amd64 true 使用 AMD64 TEB 偏移，false 使用 x86。
 */
static inline __attribute__((always_inline)) void context_teb_install_errors(
    const context_teb_values_t *values, BYTE *teb, bool amd64)
{
    if (amd64) {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_INSTALL_64)
    } else {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_INSTALL_32)
    }
}

static inline __attribute__((always_inline)) size_t context_teb_values_offset(
    context_teb_kind_t kind, bool guest)
{
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    if (kind == CONTEXT_WOW64_TEB64)
        return guest ? offsetof(context_teb_views_t, guest_teb64) : offsetof(context_teb_views_t, host_teb64);
#else
    (void)kind;
#endif
    return guest ? offsetof(context_teb_views_t, guest) : offsetof(context_teb_views_t, host);
}

/**
 * @brief 从真实 TEB 采集来源端字段。全字段的 TEB32 采集包含 SEH 链头。
 * @param views 写入本次来源端的保存值。
 * @param guest 为真时写入 GUEST 保存值。
 * @param teb 来源端的真实 TEB，与 kind 对应。
 * @param kind 真实 TEB 布局及配对记录中的保存位置。
 * @param stack 为真时保存全字段，为假时只保存两个错误值。
 */
static inline __attribute__((always_inline)) void context_teb_capture(
    context_teb_views_t *views, bool guest, const BYTE *teb, context_teb_kind_t kind, bool stack)
{
    context_teb_values_t *values = (void *)((BYTE *)views + context_teb_values_offset(kind, guest));
    if (!stack) {
        context_teb_save_errors(values, teb, kind != CONTEXT_TEB32);
    } else if (kind != CONTEXT_TEB32) {
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_SAVE_64)
    } else {
        values->stack_base = 0;
        values->stack_limit = 0;
        values->deallocation_stack = 0;
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_SAVE_32)
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
        gaddr_t *chain = guest ? &views->guest_exception_list : &views->host_exception_list;
        *chain = 0;
        __builtin_memcpy(chain, teb, sizeof(uint32_t));
#endif
    }
}

/**
 * @brief 将一端的保存值安装到真实 TEB。全字段的 TEB32 安装包含 SEH 链头。
 * @param views 本次借用的两端环境保存值。
 * @param guest 为真时安装 GUEST 保存值。
 * @param teb 目标端的真实 TEB，与 kind 对应。
 * @param kind 真实 TEB 布局及配对记录中的保存位置。
 * @param stack 为真时安装全字段，为假时只安装两个错误值。
 */
static inline __attribute__((always_inline)) void context_teb_restore(
    const context_teb_views_t *views, bool guest, BYTE *teb, context_teb_kind_t kind, bool stack)
{
    const context_teb_values_t *values = (const void *)((const BYTE *)views + context_teb_values_offset(kind, guest));
    if (!stack) {
        context_teb_install_errors(values, teb, kind != CONTEXT_TEB32);
    } else if (kind != CONTEXT_TEB32) {
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_INSTALL_64)
    } else {
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_INSTALL_32)
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
        gaddr_t chain = guest ? views->guest_exception_list : views->host_exception_list;
        __builtin_memcpy(teb, &chain, sizeof(uint32_t));
#endif
    }
}
#undef CONTEXT_TEB_SAVE_32
#undef CONTEXT_TEB_SAVE_64
#undef CONTEXT_TEB_INSTALL_32
#undef CONTEXT_TEB_INSTALL_64
#undef CONTEXT_TEB_FIELDS
#undef CONTEXT_TEB_ERROR_FIELDS

/**
 * @brief 在 CPU 现场安装边界内保存 TEB 来源字段并安装目标端保存值。
 * @param views 本次借用的两端环境保存值。
 * @param to_guest 为真时从 HOST 保存并向 GUEST 安装，否则反向。
 * @param teb 交接两端使用的真实 TEB，与 kind 对应。
 * @param kind 真实 TEB 布局及配对记录中的保存位置。
 * @param save_stack 为真时保存全字段，否则只保存两个错误值。
 * @param install_stack 为真时安装全字段，否则只安装两个错误值。
 */
static inline __attribute__((always_inline)) void context_teb_transfer(
    context_teb_views_t *views, bool to_guest, BYTE *teb, context_teb_kind_t kind,
    bool save_stack, bool install_stack)
{
    context_teb_capture(views, !to_guest, teb, kind, save_stack);
    context_teb_restore(views, to_guest, teb, kind, install_stack);
}

/**
 * @brief 定位仿真访存消费的 GUEST TEB 保存字节。
 * @param views 当前线程的配对保存值。WoW64 TEB64 字节应在其保存值初始化后消费。
 * @param offset 相对真实 TEB 首地址的字节偏移。
 * @param kind 真实 TEB 布局及配对记录中的保存位置。
 * @return 借用到本次仿真访问完成的字节地址。此字段由其它路径处理时为 NULL。
 */
static inline BYTE *context_teb_guest_byte(context_teb_views_t *views, gaddr_t offset, context_teb_kind_t kind)
{
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    if (kind == CONTEXT_TEB32 && offset < sizeof(uint32_t))
        return (BYTE *)&views->guest_exception_list + offset;
#endif
    bool amd64 = kind != CONTEXT_TEB32;
    for (unsigned i = 0; i < ARRAYSIZE(context_teb_fields); ++i) {
        const context_teb_field_t *field = &context_teb_fields[i];
        gaddr_t byte = offset - field->offset[amd64];
        if (byte < field->width[amd64])
            return (BYTE *)views + context_teb_values_offset(kind, true) + field->saved + byte;
    }
    return NULL;
}
/**
 * @brief 按 TEB32.WowTebOffset 的有符号偏移定位同一线程的真实 TEB64。
 * @param teb32 该线程的真实 TEB32 地址。
 * @return TEB64 地址。
 */
static inline gaddr_t wow64_teb64_address(gaddr_t teb32)
{
    LONG offset = 0;
    __builtin_memcpy(&offset, (const BYTE *)(uintptr_t)teb32 + 0x0fdc, sizeof(offset));
    return (gaddr_t)((int64_t)teb32 + offset);
}

#endif
