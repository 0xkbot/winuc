#ifndef WINUC_CONTEXT_TEB_H
#define WINUC_CONTEXT_TEB_H
#include "context.h"
#include <stddef.h>
#include <string.h>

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

/* Host-layout byte offset into the saved values, or -1 for a real TEB byte. */
static inline int context_teb_saved_offset(gaddr_t offset, bool amd64)
{
    for (unsigned i = 0; i < ARRAYSIZE(context_teb_fields); ++i) {
        const context_teb_field_t * field = &context_teb_fields[i];
        gaddr_t byte = offset - field->offset[amd64];
        if (byte < field->width[amd64]) return (int)(field->saved + byte);
    }
    return -1;
}

/* The caller supplies the actual system view. Only these fields belong
 * to the HOST/GUEST environment; the Windows TLS roots stay in place. */
static inline __attribute__((always_inline)) void context_teb_save(
    context_teb_values_t * values, const BYTE * teb, bool amd64)
{
#define CONTEXT_TEB_SAVE_32(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(&values->field, teb + offset32, width32);
#define CONTEXT_TEB_SAVE_64(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(&values->field, teb + offset64, width64);
    if (amd64) {
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_SAVE_64)
    } else {
        values->stack_base = 0;
        values->stack_limit = 0;
        values->deallocation_stack = 0;
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_SAVE_32)
    }
}

static inline __attribute__((always_inline)) void context_teb_install(
    const context_teb_values_t * values, BYTE * teb, bool amd64)
{
#define CONTEXT_TEB_INSTALL_32(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(teb + offset32, &values->field, width32);
#define CONTEXT_TEB_INSTALL_64(field, offset32, width32, offset64, width64) \
    __builtin_memcpy(teb + offset64, &values->field, width64);
    if (amd64) {
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_INSTALL_64)
    } else {
        CONTEXT_TEB_FIELDS(CONTEXT_TEB_INSTALL_32)
    }
}

static inline __attribute__((always_inline)) void context_teb_save_errors(
    context_teb_values_t *values, const BYTE *teb, bool amd64)
{
    if (amd64) {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_SAVE_64)
    } else {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_SAVE_32)
    }
}

static inline __attribute__((always_inline)) void context_teb_install_errors(
    const context_teb_values_t *values, BYTE *teb, bool amd64)
{
    if (amd64) {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_INSTALL_64)
    } else {
        CONTEXT_TEB_ERROR_FIELDS(CONTEXT_TEB_INSTALL_32)
    }
}
#undef CONTEXT_TEB_SAVE_32
#undef CONTEXT_TEB_SAVE_64
#undef CONTEXT_TEB_INSTALL_32
#undef CONTEXT_TEB_INSTALL_64
#undef CONTEXT_TEB_FIELDS
#undef CONTEXT_TEB_ERROR_FIELDS

static inline __attribute__((always_inline)) void context_teb_view_save(
    context_teb_views_t *views, bool guest, const BYTE *teb, bool amd64)
{
    context_teb_save(guest ? &views->guest : &views->host, teb, amd64);
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    if (!amd64) {
        gaddr_t *chain = guest ? &views->guest_exception_list : &views->host_exception_list;
        *chain = 0;
        __builtin_memcpy(chain, teb, sizeof(uint32_t));
    }
#endif
}

static inline __attribute__((always_inline)) void context_teb_view_install(
    const context_teb_views_t *views, bool guest, BYTE *teb, bool amd64)
{
    context_teb_install(guest ? &views->guest : &views->host, teb, amd64);
#if !defined(_WIN64) || defined(WINUC_WOW64_NATIVE)
    if (!amd64) {
        gaddr_t chain = guest ? views->guest_exception_list : views->host_exception_list;
        __builtin_memcpy(teb, &chain, sizeof(uint32_t));
    }
#endif
}
#endif
