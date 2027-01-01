#include "module.h"
#include <string.h>
#include "../handler/wbem/wbem.h"
#include "../handler/dxgi.h"
#include "registration.h"
#include "signature.h"
#include "syscall_number.h"

__declspec(allocate("ucsys$a")) __attribute__((used))
static const api_export_module_t * const api_syscalls_begin = NULL;
__declspec(allocate("ucsys$z")) __attribute__((used))
static const api_export_module_t * const api_syscalls_end = NULL;

/** @brief 在本承载 ABI 的生成表中按符号名二分查找。
 * @param name NUL 结尾的导出名称或 COM 方法键。
 * @return 命中的只读签名，无匹配时为 NULL。
 */
const api_signature_t * sigdb_find(const char * name)
{
#if defined(_WIN64)
    const api_signature_t * const * table = sigdb_x64_table;
    size_t count = sigdb_x64_count;
#else
    const api_signature_t * const * table = sigdb_x86_table;
    size_t count = sigdb_x86_count;
#endif
    size_t first = 0, last = count;
    while (first < last) {
        size_t middle = first + (last - first) / 2;
        int order = strcmp(table[middle]->name, name);
        if (order < 0) first = middle + 1;
        else if (order > 0) last = middle;
        else return table[middle];
    }
    return NULL;
}

api_export_t *api_syscall_build(const api_export_t *exports, uint64_t count, uint64_t *entry_count)
{
    uint64_t definitions = 0;
    for (const api_export_module_t * const * p = &api_syscalls_begin + 1; p < &api_syscalls_end; ++p)
        definitions += (*p)->count;
    if (!definitions) {
        *entry_count = 0;
        return NULL;
    }
    api_export_t * selected = common_alloc(definitions * sizeof(*selected));
    uint64_t used = 0, range = 0;
    for (const api_export_module_t * const * p = &api_syscalls_begin + 1; p < &api_syscalls_end; ++p) {
        const api_export_module_t * registration = *p;
        for (uint64_t i = 0; i < registration->count; ++i) {
            api_export_define_t * definition = &registration->exports[i];
            if (!definition->hook && !definition->signature) continue;
            for (uint64_t j = 0; j < count; ++j) {
                const api_export_t * function = &exports[j];
                if (!function->name || strcmp(function->name, definition->name) || !function->target) continue;
                uint32_t number = 0;
                if (!syscall_number(function->target, &number)) break;
                selected[used++] = (api_export_t){definition->name, 0, 0, number, definition->hook, definition->signature};
                if ((uint64_t)number + 1 > range) range = (uint64_t)number + 1;
                break;
            }
        }
    }
    api_export_t * entries = range ? common_alloc(range * sizeof(*entries)) : NULL;
    for (uint64_t i = 0; i < used; ++i) {
        api_export_t * entry = &entries[selected[i].target];
        if (!entry->name || (!entry->hook && selected[i].hook)) *entry = selected[i];
    }
    common_free(selected);
    *entry_count = range;
    return entries;
}

void api_init(void)
{
    api_module_init();
    wbem_init();
    dxgi_init();
}
