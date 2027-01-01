#include "qemu/osdep.h"
#include "uc_priv.h"
#include "module.h"
#include <psapi.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "backend/common/pe_exports.h"
#include "backend/common/trace.h"
#include "registration.h"
#include "signature.h"
#include "syscall_number.h"
#include "backend/runtime/hook.h"
#include "backend/runtime/context/context.h"
#include "backend/runtime/context/environment.h"
#include "backend/runtime/memory/cache.h"
#include "backend/runtime/memory/memory.h"
#include "backend/runtime/memory/region.h"
#include "backend/runtime/thread.h"

/* Actual Windows loader ABI, borrowed only during the synchronous notification. */
typedef struct _LDR_DLL_LOADED_NOTIFICATION_DATA {
    ULONG Flags;
    PCUNICODE_STRING FullDllName, BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
} LDR_DLL_LOADED_NOTIFICATION_DATA;
typedef struct _LDR_DLL_UNLOADED_NOTIFICATION_DATA {
    ULONG Flags;
    PCUNICODE_STRING FullDllName, BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
} LDR_DLL_UNLOADED_NOTIFICATION_DATA;
typedef union _LDR_DLL_NOTIFICATION_DATA {
    LDR_DLL_LOADED_NOTIFICATION_DATA Loaded;
    LDR_DLL_UNLOADED_NOTIFICATION_DATA Unloaded;
} LDR_DLL_NOTIFICATION_DATA;
typedef const LDR_DLL_NOTIFICATION_DATA * PCLDR_DLL_NOTIFICATION_DATA;
typedef VOID (CALLBACK * PLDR_DLL_NOTIFICATION_FUNCTION)(ULONG,
    PCLDR_DLL_NOTIFICATION_DATA, PVOID);
#define LDR_DLL_NOTIFICATION_REASON_LOADED 1
#define LDR_DLL_NOTIFICATION_REASON_UNLOADED 2
/** @brief 声明 ntdll 的同步 DLL 装卸通知登记入口。
 * @param flags 保留，调用传零。
 * @param callback Windows 装卸模块时调用的函数。
 * @param context 随通知交付给 callback 的调用方上下文。
 * @param cookie 接收系统登记标识。
 * @return Windows NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI LdrRegisterDllNotification(ULONG flags,
    PLDR_DLL_NOTIFICATION_FUNCTION callback, PVOID context, PVOID * cookie);
/** @brief 声明 ntdll 的模块装载锁获取入口。
 * @param flags 系统锁获取模式，本模块使用零。
 * @param disposition 可选的系统获取结果，本模块传 NULL。
 * @param cookie 接收交给解锁调用的系统标识。
 * @return Windows NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI LdrLockLoaderLock(ULONG flags, ULONG *disposition, ULONG_PTR *cookie);
/** @brief 声明 ntdll 的模块装载锁释放入口。
 * @param flags 系统解锁标志，本模块使用零。
 * @param cookie 系统加锁时交付的标识。
 * @return Windows NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI LdrUnlockLoaderLock(ULONG flags, ULONG_PTR cookie);

static __typeof__(&LdrLockLoaderLock) loader_lock = NULL;
static __typeof__(&LdrUnlockLoaderLock) loader_unlock = NULL;

__declspec(allocate("ucapi$a")) __attribute__((used))
static const api_export_module_t * const api_exports_begin = NULL;
__declspec(allocate("ucapi$z")) __attribute__((used))
static const api_export_module_t * const api_exports_end = NULL;

__declspec(allocate("ucsys$a")) __attribute__((used))
static const api_export_module_t * const api_syscalls_begin = NULL;
__declspec(allocate("ucsys$z")) __attribute__((used))
static const api_export_module_t * const api_syscalls_end = NULL;

typedef struct api_forwarder {
    api_export_t *source;
    const char *module, *symbol;
} api_forwarder_t;
typedef struct api_module {
    gaddr_t base;
    uint64_t size;
    wchar_t * name;
    api_export_t * exports;
    uint64_t export_count;
    api_export_t ** direct_exports;
    uint64_t direct_export_count;
    api_forwarder_t *forwarders;
    uint64_t forwarder_count;
    char * names;
    bool monitored; /* 名单选中并发布 region 后设置，由同一映射的卸载通知消费。 */
} api_module_t;
typedef struct api_method_location {
    wchar_t * module;
    DWORD rva;
    api_export_t * function;
} api_method_location_t;
static api_module_t ** api_modules = NULL;
static uint64_t api_module_count = 0, api_module_capacity = 0;
static api_method_location_t * api_method_locations = NULL;
static uint64_t api_method_location_count = 0;
static api_export_t * syscall_exports = NULL;
static uint64_t syscall_export_count = 0;
static SRWLOCK api_lock = SRWLOCK_INIT;
/* 名单增删和装载匹配均在 Windows loader lock 内。 */
enum { MODULE_MONITOR_LIMIT = 26 };
static wchar_t *monitor_entries[MODULE_MONITOR_LIMIT];

/** @brief 在持有 API 索引锁时查找模块基址的有序插入位置。
 * @param base 待定位的基址或地址。
 * @return 首个基址不小于 base 的模块下标，可等于模块数。
 */
static uint64_t module_position(gaddr_t base)
{
    uint64_t first = 0, last = api_module_count;
    while (first < last) {
        uint64_t middle = first + (last - first) / 2;
        if (api_modules[middle]->base < base) first = middle + 1;
        else last = middle;
    }
    return first;
}

/** @brief 在 API 索引锁保护下查询地址所属的已登记模块。
 * @param address 目标实际地址。
 * @return 仅在锁内使用的模块记录，未覆盖地址为 NULL。
 */
static api_module_t * module_find(gaddr_t address)
{
    uint64_t position = module_position(address);
    if (position < api_module_count && api_modules[position]->base == address) return api_modules[position];
    if (!position) return NULL;
    api_module_t * module = api_modules[position - 1];
    return address - module->base < module->size ? module : NULL;
}

/** @brief 为 qsort 按 RVA 和原导出登记顺序排列直接导出引用。
 * @param left 指向第一个导出指针槽。
 * @param right 指向第二个导出指针槽。
 * @return 排序关系为负、零或正。
 */
static int direct_export_order(const void * left, const void * right)
{
    const api_export_t * a = *(api_export_t * const *)left;
    const api_export_t * b = *(api_export_t * const *)right;
    if (a->rva != b->rva) return a->rva < b->rva ? -1 : 1;
    return (a > b) - (a < b);
}

/** @brief 为同址导出选择计算以 handler、签名和名称为顺序的优先级。
 * @param function 同址组内待比较的记录。
 * @return 越大越优先的权重。
 */
static unsigned export_weight(const api_export_t * function)
{
    return (function->hook ? 4u : 0u) + (function->signature ? 2u : 0u) + (function->name ? 1u : 0u);
}

/** @brief 从同一 RVA 的直接导出组选择观察入口并推进扫描位置。
 * @param module 持有有序直接导出索引的模块。
 * @param next 输入本组首项下标，输出下一组首项或表尾。
 * @return 借用的优先导出项。
 */
static api_export_t * export_select_group(const api_module_t * module, uint64_t * next)
{
    api_export_t * selected = module->direct_exports[(*next)++];
    unsigned selected_weight = export_weight(selected);
    while (*next < module->direct_export_count) {
        api_export_t * function = module->direct_exports[*next];
        if (function->rva != selected->rva) break;
        unsigned weight = export_weight(function);
        if (weight > selected_weight) {
            selected = function;
            selected_weight = weight;
        }
        ++*next;
    }
    return selected;
}

/** @brief 按真实目标地址查询模块内的直接导出。
 * @param module API 索引锁内借用的目标模块。
 * @param target 待匹配的真实入口地址。
 * @return 同址组优先记录，未命中为 NULL。
 */
static api_export_t * export_find(api_module_t * module, gaddr_t target)
{
    gaddr_t rva = target - module->base;
    uint64_t first = 0, last = module->direct_export_count;
    while (first < last) {
        uint64_t middle = first + (last - first) / 2;
        if (module->direct_exports[middle]->rva < rva) first = middle + 1;
        else last = middle;
    }
    if (first == module->direct_export_count || module->direct_exports[first]->rva != rva) return NULL;
    return export_select_group(module, &first);
}

/** @brief 按模块名称匹配约定折叠 ASCII 大写字母。
 * @param value 待折叠的宽字符。
 * @return ASCII 小写形式或原字符。
 */
static wchar_t module_lower(wchar_t value)
{
    return value >= L'A' && value <= L'Z' ? (wchar_t)(value + L'a' - L'A') : value;
}

/** @brief 比较静态 DLL 名与系统提供的计数名称。
 * @param name NUL 结尾的 UTF-16 模块名。
 * @param base_name Windows 提供的模块短名，使用其字节长度。
 * @return 忽略 ASCII 大小写后完全相同时为 true。
 */
static bool module_name_equal(const wchar_t * name, const UNICODE_STRING * base_name)
{
    uint64_t length = base_name->Length / sizeof(wchar_t);
    for (uint64_t i = 0; i < length; ++i) {
        if (!name[i] || module_lower(name[i]) != module_lower(base_name->Buffer[i])) return false;
    }
    return name[length] == 0;
}

/** @brief 按转发记录中的模块名识别相应的 DLL。
 * @param name 已登记的 NUL 结尾 UTF-16 模块名。
 * @param ascii 转发目标的 ASCII 模块名。
 * @param length ASCII 模块名的字节数。
 * @return 忽略 ASCII 大小写后相同，或登记名仅多出 .dll 后缀时为 true。
 */
static bool module_ascii_equal(const wchar_t * name, const char * ascii, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (!name[i] || module_lower(name[i]) != module_lower((wchar_t)(unsigned char)ascii[i])) return false;
    }
    return name[length] == 0 || (name[length] == L'.'
        && module_lower(name[length + 1]) == L'd' && module_lower(name[length + 2]) == L'l'
        && module_lower(name[length + 3]) == L'l' && name[length + 4] == 0);
}

/** @brief 从系统已装载映像定位承载 ABI 的 NT 头。
 * @param base 实际映像基址。
 * @return 借用映像映射中的 NT 头，仅在映像存活时有效。
 */
static IMAGE_NT_HEADERS * module_headers(gaddr_t base)
{
    const BYTE * image = (const BYTE *)(uintptr_t)base;
    const IMAGE_DOS_HEADER * dos = (const IMAGE_DOS_HEADER *)image;
    return (IMAGE_NT_HEADERS *)(image + dos->e_lfanew);
}

/** @brief 让同址直接导出共享共同的 handler 和日志签名。
 * @param module 索引独占锁内更新的模块导出记录。
 */
static void module_aliases(api_module_t * module)
{
    uint64_t next = 0;
    while (next < module->direct_export_count) {
        uint64_t first = next;
        const api_export_t * actual = export_select_group(module, &next);
        for (uint64_t i = first; i < next; ++i) {
            api_export_t * function = module->direct_exports[i];
            function->hook = actual->hook;
            function->signature = actual->signature;
        }
    }
}

/** @brief 在指定模块的已复制导出记录中按确切名称查找。
 * @param module 持有待查导出的模块。
 * @param name NUL 结尾的导出名称。
 * @return 命中记录的借用指针，找不到返回 NULL。
 */
static api_export_t *export_named(const api_module_t *module, const char *name)
{
    for (uint64_t i = 0; i < module->export_count; ++i) {
        api_export_t *function = &module->exports[i];
        if (function->name && !strcmp(function->name, name)) return function;
    }
    return NULL;
}

/** @brief 从当前模块的生成签名与静态登记重建普通绑定。
 * @param module 在 API 索引独占锁内改写的模块记录。
 */
static void module_bind(api_module_t * module)
{
    UNICODE_STRING name = {(USHORT)(wcslen(module->name) * 2), 0, module->name};
    for (uint64_t i = 0; i < module->export_count; ++i) {
        api_export_t *function = &module->exports[i];
        function->hook = 0;
        function->signature = function->name ? sigdb_find(function->name) : NULL;
    }
    for (uint64_t i = 0; i < module->forwarder_count; ++i)
        module->forwarders[i].source->target = 0;
    for (const api_export_module_t * const * registered = &api_exports_begin + 1;
         registered < &api_exports_end; ++registered) {
        const api_export_module_t * definition = *registered;
        if (!module_name_equal(definition->name, &name)) continue;
        for (uint64_t i = 0; i < definition->count; ++i) {
            const api_export_define_t *binding = &definition->exports[i];
            api_export_t *function = export_named(module, binding->name);
            if (!function) continue;
            function->hook = binding->hook;
            function->signature = binding->signature;
        }
    }
    module_aliases(module);
}

/** @brief 在模块装载时以当前基址恢复同名 COM 方法的实际地址。
 * @param module 新装载的模块记录。
 * @param name 本次同步通知提供的模块短名。
 */
static void module_methods(api_module_t * module, const UNICODE_STRING * name)
{
    for (uint64_t i = 0; i < api_method_location_count; ++i) {
        api_method_location_t * location = &api_method_locations[i];
        if (module_name_equal(location->module, name))
            location->function->target = (uintptr_t)(module->base + location->rva);
    }
}

/** @brief 把已取得的 COM 入口换算为模块名称和相对地址。
 * @param location 接收复制的模块名及 RVA 的位置记录。
 * @param target 方法的当前真实地址。
 */
static void method_location(api_method_location_t * location, gaddr_t target)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (const wchar_t *)(uintptr_t)target, &module))
        trace_failure_fatal("runtime_failure operation=GetModuleHandleExW(method) error=%u", (unsigned)GetLastError());
    DWORD capacity = 256;
    while (true) {
        wchar_t * name = common_alloc((uint64_t)capacity * sizeof(wchar_t));
        DWORD length = K32GetModuleBaseNameW(GetCurrentProcess(), module, name, capacity);
        if (!length) {
            DWORD error = GetLastError();
            common_free(name);
            trace_failure_fatal("runtime_failure operation=K32GetModuleBaseNameW error=%u", (unsigned)error);
        }
        if (length < capacity - 1) {
            location->module = name;
            location->rva = (DWORD)(target - (uintptr_t)module);
            return;
        }
        common_free(name);
        capacity *= 2;
    }
}

/** @brief 从临时 COM 对象已解析的目标地址发布模块归属和 RVA。
 * @param methods handler 持有、在进程期有效的方法记录数组。
 * @param count 待处理的数组条数。
 */
void api_methods_record(api_export_t *methods, uint64_t count)
{
    /* API initialization is the sole producer of new positions. Loader notifications may
     * update targets of published methods while the system queries below run. */
    uint64_t old_count = api_method_location_count;
    api_method_location_t *positions = common_alloc((old_count + count) * sizeof(*positions));
    uint64_t published = old_count;
    for (uint64_t i = 0; i < count; ++i) {
        if (!methods[i].target) continue; /* No adapter means no DXGI method was obtained. */
        api_method_location_t *position = &positions[published++];
        position->function = &methods[i];
        method_location(position, methods[i].target);
    }

    AcquireSRWLockExclusive(&api_lock);
    api_method_location_t *old = api_method_locations;
    if (old_count) memcpy(positions, old, (size_t)(old_count * sizeof(*positions)));
    api_method_locations = positions;
    api_method_location_count = published;
    ReleaseSRWLockExclusive(&api_lock);
    if (old) common_free(old);
}

/** @brief 在已登记的模块与导出中解析当前转发目标。
 * @param forwarder 持有目标模块名及名称或序号字符串的索引项。
 * @return 当前已能解析的实际目标地址，尚未解析时为零。
 */
static gaddr_t forwarder_target(const api_forwarder_t *forwarder)
{
    const char *symbol = forwarder->symbol;
    size_t module_length = strlen(forwarder->module);
    uint32_t ordinal = 0;
    if (*symbol == '#') {
        for (const char *digit = symbol + 1; *digit; ++digit)
            ordinal = ordinal * 10 + (unsigned)(*digit - '0');
    }
    for (uint64_t i = 0; i < api_module_count; ++i) {
        api_module_t *module = api_modules[i];
        if (!module_ascii_equal(module->name, forwarder->module, module_length)) continue;
        for (uint64_t j = 0; j < module->export_count; ++j) {
            const api_export_t *candidate = &module->exports[j];
            bool match = *symbol == '#' ? candidate->ordinal == ordinal :
                candidate->name && !strcmp(candidate->name, symbol);
            if (match && candidate->target) return candidate->target;
        }
    }
    return 0;
}

/* Read only copied EAT metadata under the same leaf lock as publication.
 * Rebuild from the attached modules so an unloaded source cannot leave its
 * handler on a still loaded destination. */
/** @brief 依据仍驻留模块重建转发、同址共享和普通定义的原函数引用。 */
static void module_bindings(void)
{
    for (uint64_t i = 0; i < api_module_count; ++i) module_bind(api_modules[i]);

    bool resolved = false;
    do {
        resolved = false;
        for (uint64_t i = 0; i < api_module_count; ++i) {
            api_module_t *module = api_modules[i];
            for (uint64_t j = 0; j < module->forwarder_count; ++j) {
                const api_forwarder_t *forwarder = &module->forwarders[j];
                api_export_t *source = forwarder->source;
                if (source->target) continue;
                source->target = (uintptr_t)forwarder_target(forwarder);
                if (source->target) resolved = true;
            }
        }
    } while (resolved);

    /* Direct hooks win. Resolved aliases share the actual target's final binding. */
    for (uint64_t i = 0; i < api_module_count; ++i) {
        api_module_t *module = api_modules[i];
        for (uint64_t j = 0; j < module->forwarder_count; ++j) {
            const api_export_t *source = module->forwarders[j].source;
            if (!source->target) continue;
            api_export_t *target = export_find(module_find(source->target), source->target);
            if (target->hook) continue;
            if (source->hook) {
                target->hook = source->hook;
                target->signature = source->signature;
            } else if (!target->signature) {
                target->signature = source->signature;
            }
        }
    }
    for (uint64_t i = 0; i < api_module_count; ++i) module_aliases(api_modules[i]);
    for (uint64_t i = 0; i < api_module_count; ++i) {
        api_module_t *module = api_modules[i];
        for (uint64_t j = 0; j < module->forwarder_count; ++j) {
            api_export_t *source = module->forwarders[j].source;
            if (!source->target) continue;
            const api_export_t *target = export_find(module_find(source->target), source->target);
            source->hook = target->hook;
            source->signature = target->signature;
        }
    }

    for (const api_export_module_t *const *p = &api_exports_begin + 1; p < &api_exports_end; ++p) {
        const api_export_module_t *registration = *p;
        for (uint64_t i = 0; i < registration->count; ++i) {
            api_export_define_t *definition = &registration->exports[i];
            api_export_t *function = NULL;
            for (uint64_t j = 0; j < api_module_count; ++j) {
                api_module_t *module = api_modules[j];
                UNICODE_STRING name = {(USHORT)(wcslen(module->name) * 2), 0, module->name};
                if (!module_name_equal(registration->name, &name)) continue;
                api_export_t *source = export_named(module, definition->name);
                if (!source || !source->target) continue;
                function = source->target == module->base + source->rva ? source :
                    export_find(module_find(source->target), source->target);
            }
            if (definition->function != function) definition->function = function;
        }
    }
}

/** @brief 从本 ABI 的 ntdll 普通导出构造服务号表，返回存储所有权及表范围。 */
static api_export_t *api_syscall_build(const api_export_t *exports, uint64_t count, uint64_t *entry_count)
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

/** @brief 从承载 ABI 的 ntdll 导出构造服务号表并在索引锁内发布。
 * @param exports 本次只读借用的普通导出记录。
 * @param count 导出记录的条数。
 */
static void syscall_register_exports(const api_export_t *exports, uint64_t count)
{
    uint64_t range = 0;
    api_export_t *entries = api_syscall_build(exports, count, &range);
    AcquireSRWLockExclusive(&api_lock);
    syscall_exports = entries;
    syscall_export_count = range;
    ReleaseSRWLockExclusive(&api_lock);
}

/** @brief 从真实映像复制 EAT 元数据并发布模块索引。
 * @param base Windows 已加载映像的基址。
 * @param size 系统记录的映像字节数。
 * @param name 本次借用并复制的 UTF-16 模块短名。
 * @param initializing 为 true 时把绑定工作留给初始枚举完成步骤。
 * @return 由 API 索引持有的模块记录，在对应卸载时释放。
 */
static api_module_t *api_register_module(gaddr_t base, uint64_t size, const UNICODE_STRING *name,
    bool initializing)
{
    const BYTE *image = (const void *)(uintptr_t)base;
    pe_exports_t exports = pe_exports_open(image);
    api_module_t *module = common_alloc(sizeof(*module));
    module->base = base;
    module->size = size;
    module->name = common_alloc((uint64_t)name->Length + sizeof(wchar_t));
    memcpy(module->name, name->Buffer, name->Length);
    if (exports.table) {
        uint64_t name_bytes = 0, export_count = 0, direct_export_count = 0, forwarder_count = 0;
        for (DWORD n = 0; n < exports.table->NumberOfNames; ++n)
            name_bytes += strlen(pe_export_name(&exports, n)) + 1;
        for (DWORD f = 0; f < exports.table->NumberOfFunctions; ++f) {
            uint64_t aliases = 0;
            for (DWORD n = 0; n < exports.table->NumberOfNames; ++n)
                if (exports.ordinals[n] == f) ++aliases;
            uint64_t entries = aliases ? aliases : 1;
            export_count += entries;
            DWORD rva = exports.functions[f];
            if (pe_export_is_forwarder(&exports, rva)) {
                name_bytes += strlen((const char *)image + rva) + 1;
                forwarder_count += entries;
            } else if (rva) {
                direct_export_count += entries;
            }
        }
        if (export_count) module->exports = common_alloc(export_count * sizeof(*module->exports));
        if (direct_export_count)
            module->direct_exports = common_alloc(direct_export_count * sizeof(*module->direct_exports));
        if (name_bytes) module->names = common_alloc(name_bytes);
        if (forwarder_count) module->forwarders = common_alloc(forwarder_count * sizeof(*module->forwarders));

        char *destination = module->names;
        for (DWORD f = 0; f < exports.table->NumberOfFunctions; ++f) {
            DWORD rva = exports.functions[f];
            bool forwarder_entry = pe_export_is_forwarder(&exports, rva);
            uintptr_t target = rva && !forwarder_entry ? (uintptr_t)(image + rva) : 0;
            uint64_t first = module->export_count;
            for (DWORD n = 0; n < exports.table->NumberOfNames; ++n) {
                if (exports.ordinals[n] != f) continue;
                const char *source = pe_export_name(&exports, n);
                size_t length = strlen(source) + 1;
                memcpy(destination, source, length);
                module->exports[module->export_count++] = (api_export_t){
                    destination, exports.table->Base + f, rva, target, 0, NULL
                };
                destination += length;
            }
            if (module->export_count == first)
                module->exports[module->export_count++] = (api_export_t){
                    NULL, exports.table->Base + f, rva, target, 0, NULL
                };
            if (forwarder_entry) {
                const char *forwarder = (const char *)image + rva;
                size_t length = strlen(forwarder) + 1;
                memcpy(destination, forwarder, length);
                char *symbol = strrchr(destination, '.');
                *symbol++ = 0;
                for (uint64_t j = first; j < module->export_count; ++j)
                    module->forwarders[module->forwarder_count++] = (api_forwarder_t){
                        &module->exports[j], destination, symbol
                    };
                destination += length;
            } else if (target) {
                for (uint64_t j = first; j < module->export_count; ++j)
                    module->direct_exports[module->direct_export_count++] = &module->exports[j];
            }
        }
        if (module->direct_export_count)
            qsort(module->direct_exports, (size_t)module->direct_export_count,
                sizeof(*module->direct_exports), direct_export_order);
    }
    /* Module notifications are serialized by Windows; capacity is obtained outside the leaf lock. */
    api_module_t ** expanded = NULL;
    uint64_t capacity = api_module_capacity;
    if (api_module_count == capacity) {
        capacity = capacity ? capacity * 2 : 32;
        expanded = common_alloc(capacity * sizeof(*expanded));
    }
    AcquireSRWLockExclusive(&api_lock);
    api_module_t ** old = NULL;
    if (expanded) {
        if (api_module_count) memcpy(expanded, api_modules, (size_t)(api_module_count * sizeof(*expanded)));
        old = api_modules;
        api_modules = expanded;
        api_module_capacity = capacity;
    }
    uint64_t position = module_position(base);
    memmove(api_modules + position + 1, api_modules + position,
        (size_t)((api_module_count - position) * sizeof(*api_modules)));
    api_modules[position] = module;
    ++api_module_count;
    if (!initializing) {
        module_bindings();
        module_methods(module, name);
    }
    ReleaseSRWLockExclusive(&api_lock);
    if (old) common_free(old);
    if (!initializing && module_name_equal(L"ntdll.dll", name))
        syscall_register_exports(module->exports, module->export_count);
    return module;
}

/** @brief 按真实卸载通知撤销模块及其导出、方法和服务号引用。
 * @param base Windows 已卸载模块的原基址。
 */
static void module_unload(gaddr_t base)
{
    AcquireSRWLockExclusive(&api_lock);
    uint64_t position = module_position(base);
    api_module_t * module = api_modules[position];
    memmove(api_modules + position, api_modules + position + 1,
        (size_t)((api_module_count - position - 1) * sizeof(*api_modules)));
    --api_module_count;
    api_export_t * removed_syscalls = NULL;
    UNICODE_STRING removed_name = {(USHORT)(wcslen(module->name) * 2), 0, module->name};
    bool ntdll = module_name_equal(L"ntdll.dll", &removed_name);
    module_bindings();
    for (uint64_t i = 0; i < api_method_location_count; ++i) {
        api_export_t * function = api_method_locations[i].function;
        if (function->target >= base && function->target - base < module->size) function->target = 0;
    }
    if (ntdll) {
        removed_syscalls = syscall_exports;
        syscall_exports = NULL; syscall_export_count = 0;
    }
    ReleaseSRWLockExclusive(&api_lock);
    if (module->monitored) {
        region_remove(base, module->size);
        runtime_cache_invalidate(base, module->size);
    }
    if (removed_syscalls) common_free(removed_syscalls);
    if (module->direct_exports) common_free(module->direct_exports);
    if (module->exports) common_free(module->exports);
    if (module->names) common_free(module->names);
    if (module->forwarders) common_free(module->forwarders);
    common_free(module->name);
    common_free(module);
}

/** @brief 查找名单中的对应项，未命中时返回槽位上界。
 * @note 在 Windows loader lock 内调用。
 */
static size_t monitor_slot(const wchar_t *name)
{
    for (size_t i = 0; i < MODULE_MONITOR_LIMIT; ++i)
        if (monitor_entries[i] && CompareStringOrdinal(monitor_entries[i], -1, name, -1, TRUE) == CSTR_EQUAL)
            return i;
    return MODULE_MONITOR_LIMIT;
}

/** @brief 在 Windows loader lock 内按全量名单匹配实际 DLL 名及路径。 */
static bool module_monitor_match(const UNICODE_STRING *short_name, const UNICODE_STRING *path)
{
    for (size_t i = 0; i < MODULE_MONITOR_LIMIT; ++i) {
        const wchar_t *entry = monitor_entries[i];
        if (!entry) continue;
        const UNICODE_STRING *name = wcspbrk(entry, L"\\/") ? path : short_name;
        int length = name->Length / sizeof(wchar_t);
        if (CompareStringOrdinal(entry, -1, name->Buffer, length, TRUE) == CSTR_EQUAL)
            return true;
    }
    return false;
}

/** @brief 借用承载 ABI 的 PEB 模块链及路径，在 Windows loader lock 内遍历。 */
static void module_walk(void (*visit)(gaddr_t, const UNICODE_STRING *, const UNICODE_STRING *))
{
    const PEB_LDR_DATA *loader = NtCurrentTeb()->ProcessEnvironmentBlock->Ldr;
    const LIST_ENTRY *head = &loader->InMemoryOrderModuleList;
    for (const LIST_ENTRY *link = head->Flink; link != head; link = link->Flink) {
        const LDR_DATA_TABLE_ENTRY *entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
        const UNICODE_STRING *path = &entry->FullDllName;
        UNICODE_STRING name = *path;
        for (USHORT i = 0; i < path->Length / sizeof(wchar_t); ++i) {
            if (path->Buffer[i] == L'\\' || path->Buffer[i] == L'/') {
                name.Buffer = path->Buffer + i + 1;
                name.Length = (USHORT)(path->Length - (i + 1) * sizeof(wchar_t));
            }
        }
        visit((uintptr_t)entry->DllBase, &name, path);
    }
}

/** @brief 为名单选中的驻留 DLL 发布受管范围，映像和记录均借用至 loader lock 释放。 */
static void module_monitor_resident(gaddr_t base, const UNICODE_STRING *name, const UNICODE_STRING *path)
{
    if (!module_monitor_match(name, path) || !(module_headers(base)->FileHeader.Characteristics & IMAGE_FILE_DLL))
        return;

    AcquireSRWLockShared(&api_lock);
    api_module_t *module = module_find(base);
    ReleaseSRWLockShared(&api_lock);
    if (module->monitored) return;
    memory_commit_mapping(module->base, module->size);
    module->monitored = true;
}

uc_err api_monitor_modules_add(const wchar_t *const *modules, size_t count)
{
    ULONG_PTR cookie = 0;
    loader_lock(0, NULL, &cookie);
    size_t vacancies[MODULE_MONITOR_LIMIT] = {0};
    size_t vacant_count = 0;
    for (size_t i = 0; i < MODULE_MONITOR_LIMIT; ++i)
        if (!monitor_entries[i]) vacancies[vacant_count++] = i;

    const wchar_t *pending[MODULE_MONITOR_LIMIT] = {0};
    size_t pending_count = 0;
    for (size_t i = 0; i < count; ++i) {
        const wchar_t *name = modules[i];
        if (monitor_slot(name) != MODULE_MONITOR_LIMIT) continue;
        size_t j = 0;
        while (j < pending_count && CompareStringOrdinal(pending[j], -1, name, -1, TRUE) != CSTR_EQUAL) ++j;
        if (j < pending_count) continue;
        if (pending_count == vacant_count) {
            loader_unlock(0, cookie);
            return UC_ERR_RESOURCE;
        }
        pending[pending_count++] = name;
    }

    for (size_t i = 0; i < pending_count; ++i) {
        size_t bytes = (wcslen(pending[i]) + 1) * sizeof(wchar_t);
        wchar_t *entry = common_alloc(bytes);
        memcpy(entry, pending[i], bytes);
        monitor_entries[vacancies[i]] = entry;
    }
    module_walk(module_monitor_resident);
    loader_unlock(0, cookie);
    return UC_ERR_OK;
}

UNICORN_EXPORT
uc_err uc_win_monitor_modules_remove(const wchar_t *const *modules, size_t count)
{
    wchar_t *removed[MODULE_MONITOR_LIMIT] = {0};
    size_t removed_count = 0;
    ULONG_PTR cookie = 0;
    loader_lock(0, NULL, &cookie);
    for (size_t i = 0; i < count; ++i) {
        size_t slot = monitor_slot(modules[i]);
        if (slot == MODULE_MONITOR_LIMIT) continue;
        removed[removed_count++] = monitor_entries[slot];
        monitor_entries[slot] = NULL;
    }
    loader_unlock(0, cookie);
    for (size_t i = 0; i < removed_count; ++i) common_free(removed[i]);
    return UC_ERR_OK;
}

bool api_monitor_modules_enabled(void)
{
    ULONG_PTR cookie = 0;
    loader_lock(0, NULL, &cookie);
    size_t i = 0;
    while (i < MODULE_MONITOR_LIMIT && !monitor_entries[i]) ++i;
    loader_unlock(0, cookie);
    return i < MODULE_MONITOR_LIMIT;
}

/** @brief 在 Windows 同步装卸回调中更新索引及已选模块的受管范围。
 * @param reason 系统交付的装载或卸载原因。
 * @param data 由 reason 决定使用 Loaded 或 Unloaded 的通知载荷。
 * @param context 登记时交给 Windows 的上下文，本实现以 NULL 登记。
 */
static VOID CALLBACK api_dll_notification(ULONG reason, PCLDR_DLL_NOTIFICATION_DATA data, PVOID context)
{
    if (reason == LDR_DLL_NOTIFICATION_REASON_LOADED) {
        const LDR_DLL_LOADED_NOTIFICATION_DATA *loaded = &data->Loaded;
        api_module_t *module = api_register_module((uintptr_t)loaded->DllBase, loaded->SizeOfImage,
            loaded->BaseDllName, false);
        const runtime_host_tls_t *tls = common_thread_tls();
        if (!tls) return;
        const context_thread_env_t *env = &tls->context;
        bool guest = env->host_context->ContextFlags != 0;
#if !defined(_WIN64)
        guest = guest || context_wow64_cpu(env) != NULL;
#endif
        if (guest && module_monitor_match(loaded->BaseDllName, loaded->FullDllName)) {
            memory_mapping_t *mapping = memory_mapping_prepare(module->base, module->size);
            memory_mapping_publish(mapping);
            module->monitored = true;
            uc_engine *uc = tls->record.uc;
            if (uc) uc_win_dispatch_module_load(uc, loaded->FullDllName->Buffer,
                loaded->FullDllName->Length / sizeof(wchar_t), module->base, module->size);
        }
    } else if (reason == LDR_DLL_NOTIFICATION_REASON_UNLOADED) {
        module_unload((uintptr_t)data->Unloaded.DllBase);
    }
}

/** @brief 在初始 loader lock 枚举中登记一个已有映像。
 * @param base 系统模块链提供的映像基址。
 * @param name 从系统路径借用的模块短名。
 */
static void module_initial(gaddr_t base, const UNICODE_STRING *name, const UNICODE_STRING *path)
{
    const IMAGE_NT_HEADERS * headers = module_headers(base);
    api_register_module(base, headers->OptionalHeader.SizeOfImage, name, true);
}

void api_module_init(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    loader_lock =
        (__typeof__(&LdrLockLoaderLock))(uintptr_t)GetProcAddress(ntdll, "LdrLockLoaderLock");
    if (!loader_lock)
        trace_failure_fatal("runtime_failure operation=GetProcAddress(LdrLockLoaderLock) error=%u", (unsigned)GetLastError());
    loader_unlock =
        (__typeof__(&LdrUnlockLoaderLock))(uintptr_t)GetProcAddress(ntdll, "LdrUnlockLoaderLock");
    if (!loader_unlock)
        trace_failure_fatal("runtime_failure operation=GetProcAddress(LdrUnlockLoaderLock) error=%u", (unsigned)GetLastError());
    __typeof__(&LdrRegisterDllNotification) register_notification =
        (__typeof__(&LdrRegisterDllNotification))(uintptr_t)GetProcAddress(ntdll, "LdrRegisterDllNotification");
    if (!register_notification)
        trace_failure_fatal("runtime_failure operation=GetProcAddress(LdrRegisterDllNotification) error=%u",
            (unsigned)GetLastError());

    ULONG_PTR cookie = 0;
    loader_lock(0, NULL, &cookie);
    PVOID notification_cookie = NULL;
    NTSTATUS status = register_notification(0, api_dll_notification, NULL, &notification_cookie);
    if (status < 0) trace_failure_fatal("runtime_failure operation=LdrRegisterDllNotification status=0x%08x", (unsigned)status);
    module_walk(module_initial);
    AcquireSRWLockExclusive(&api_lock);
    module_bindings();
    const api_module_t *ntdll_module = module_find((uintptr_t)ntdll);
    ReleaseSRWLockExclusive(&api_lock);
    syscall_register_exports(ntdll_module->exports, ntdll_module->export_count);

    loader_unlock(0, cookie);
}

/** @brief 查询实际地址，优先选择同址的已登记 COM 方法。
 * @param target 原调用的真实入口地址。
 * @param result 命中时接收对应函数项副本。
 * @return 有地址匹配时为 true。
 */
bool api_match_address(gaddr_t target, api_export_t *result)
{
    AcquireSRWLockShared(&api_lock);
    api_module_t * module = module_find(target);
    const api_export_t * found = NULL;
    if (module) {
        for (uint64_t i = 0; i < api_method_location_count; ++i) {
            api_export_t * function = api_method_locations[i].function;
            if (function->target && function->target == target) { found = function; break; }
        }
        if (!found) found = export_find(module, target);
    }
    bool matched = found != NULL;
    if (matched) *result = *found;
    ReleaseSRWLockShared(&api_lock);
    return matched;
}

/** @brief 在本 ABI 的服务号索引中查询非空槽。
 * @param number 系统调用时的完整 EAX 值。
 * @param result 命中时接收监控项副本。
 * @return 索引中已登记该服务号时为 true。
 */
bool api_match_syscall(uint32_t number, api_export_t *result)
{
    AcquireSRWLockShared(&api_lock);
    const api_export_t * found = number < syscall_export_count && syscall_exports[number].name
        ? &syscall_exports[number] : NULL;
    bool matched = found != NULL;
    if (matched) *result = *found;
    ReleaseSRWLockShared(&api_lock);
    return matched;
}
