#include "api.h"
#include "backend/common/pe_exports.h"
#include "../runtime.h"
#include "../handler/wbem/wbem.h"
#include "../handler/dxgi.h"
#include <psapi.h>
#include <stdlib.h>
#include <wchar.h>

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
NTSYSAPI NTSTATUS NTAPI LdrRegisterDllNotification(ULONG flags,
    PLDR_DLL_NOTIFICATION_FUNCTION callback, PVOID context, PVOID * cookie);
NTSYSAPI NTSTATUS NTAPI LdrLockLoaderLock(ULONG flags, ULONG *disposition, ULONG_PTR *cookie);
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
    bool monitored; /* 装载通知发布 region 后设置，由同一映射的卸载通知消费。 */
} api_module_t;
typedef struct api_method_location {
    wchar_t * module;
    DWORD rva;
    api_export_t * function;
} api_method_location_t;
typedef struct api_monitor_entry {
    struct api_monitor_entry *next;
    wchar_t name_or_path[];
} api_monitor_entry_t;

static api_module_t ** api_modules = NULL;
static uint64_t api_module_count = 0, api_module_capacity = 0;
static api_method_location_t * api_method_locations = NULL;
static uint64_t api_method_location_count = 0;
static api_export_t * syscall_exports = NULL;
static uint64_t syscall_export_count = 0;
static SRWLOCK api_lock = SRWLOCK_INIT;
/* 由控制入口替换，由同步装载通知借用，均在 Windows loader lock 内。 */
static api_monitor_entry_t *monitor_entries = NULL;

static ULONG_PTR module_list_lock(void)
{
    ULONG_PTR cookie = 0;
    NTSTATUS status = loader_lock(0, NULL, &cookie);
    if (status < 0) common_failure_fatal("runtime_failure operation=LdrLockLoaderLock status=0x%08x", (unsigned)status);
    return cookie;
}

static void module_list_unlock(ULONG_PTR cookie)
{
    NTSTATUS status = loader_unlock(0, cookie);
    if (status < 0) common_failure_fatal("runtime_failure operation=LdrUnlockLoaderLock status=0x%08x", (unsigned)status);
}

void api_monitor_modules(const wchar_t *const *modules, size_t count)
{
    api_monitor_entry_t *selected = NULL;
    for (size_t i = 0; i < count; ++i) {
        size_t bytes = (wcslen(modules[i]) + 1) * sizeof(wchar_t);
        api_monitor_entry_t *entry = common_alloc(sizeof(*entry) + bytes);
        memcpy(entry->name_or_path, modules[i], bytes);
        entry->next = selected;
        selected = entry;
    }
    ULONG_PTR cookie = module_list_lock();
    api_monitor_entry_t *previous = monitor_entries;
    monitor_entries = selected;
    module_list_unlock(cookie);
    while (previous) {
        api_monitor_entry_t *next = previous->next;
        common_free(previous);
        previous = next;
    }
}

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

static api_module_t * module_find(gaddr_t address)
{
    uint64_t position = module_position(address);
    if (position < api_module_count && api_modules[position]->base == address) return api_modules[position];
    if (!position) return NULL;
    api_module_t * module = api_modules[position - 1];
    return address - module->base < module->size ? module : NULL;
}

static int direct_export_order(const void * left, const void * right)
{
    const api_export_t * a = *(api_export_t * const *)left;
    const api_export_t * b = *(api_export_t * const *)right;
    if (a->rva != b->rva) return a->rva < b->rva ? -1 : 1;
    return (a > b) - (a < b);
}

static unsigned export_weight(const api_export_t * function)
{
    return (function->hook ? 4u : 0u) + (function->signature ? 2u : 0u) + (function->name ? 1u : 0u);
}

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

static wchar_t module_lower(wchar_t value)
{
    return value >= L'A' && value <= L'Z' ? (wchar_t)(value + L'a' - L'A') : value;
}

static bool module_name_equal(const wchar_t * name, const UNICODE_STRING * base_name)
{
    uint64_t length = base_name->Length / sizeof(wchar_t);
    for (uint64_t i = 0; i < length; ++i) {
        if (!name[i] || module_lower(name[i]) != module_lower(base_name->Buffer[i])) return false;
    }
    return name[length] == 0;
}

static bool module_ascii_equal(const wchar_t * name, const char * ascii, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (!name[i] || module_lower(name[i]) != module_lower((wchar_t)(unsigned char)ascii[i])) return false;
    }
    return name[length] == 0 || (name[length] == L'.'
        && module_lower(name[length + 1]) == L'd' && module_lower(name[length + 2]) == L'l'
        && module_lower(name[length + 3]) == L'l' && name[length + 4] == 0);
}

static IMAGE_NT_HEADERS * module_headers(gaddr_t base)
{
    const BYTE * image = (const BYTE *)(uintptr_t)base;
    const IMAGE_DOS_HEADER * dos = (const IMAGE_DOS_HEADER *)image;
    return (IMAGE_NT_HEADERS *)(image + dos->e_lfanew);
}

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

static api_export_t *export_named(const api_module_t *module, const char *name)
{
    for (uint64_t i = 0; i < module->export_count; ++i) {
        api_export_t *function = &module->exports[i];
        if (function->name && !strcmp(function->name, name)) return function;
    }
    return NULL;
}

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

static void module_methods(api_module_t * module, const UNICODE_STRING * name)
{
    for (uint64_t i = 0; i < api_method_location_count; ++i) {
        api_method_location_t * location = &api_method_locations[i];
        if (module_name_equal(location->module, name))
            location->function->target = (uintptr_t)(module->base + location->rva);
    }
}

static void method_location(api_method_location_t * location, gaddr_t target)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (const wchar_t *)(uintptr_t)target, &module))
        common_failure_fatal("runtime_failure operation=GetModuleHandleExW(method) error=%u", (unsigned)GetLastError());
    DWORD capacity = 256;
    while (true) {
        wchar_t * name = common_alloc((uint64_t)capacity * sizeof(wchar_t));
        DWORD length = K32GetModuleBaseNameW(GetCurrentProcess(), module, name, capacity);
        if (!length) {
            DWORD error = GetLastError();
            common_free(name);
            common_failure_fatal("runtime_failure operation=K32GetModuleBaseNameW error=%u", (unsigned)error);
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

void api_methods_record(api_export_t *methods, uint64_t count)
{
    /* api_init is the sole producer of new positions. Loader notifications may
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

static void syscall_register_exports(const api_export_t * exports, uint64_t count)
{
    uint64_t definitions = 0;
    for (const api_export_module_t * const * p = &api_syscalls_begin + 1; p < &api_syscalls_end; ++p)
        definitions += (*p)->count;
    if (!definitions) return;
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
    AcquireSRWLockExclusive(&api_lock);
    syscall_exports = entries;
    syscall_export_count = range;
    ReleaseSRWLockExclusive(&api_lock);
    common_free(selected);
}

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
            uintptr_t target = (uintptr_t)pe_export_direct(&exports, rva);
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
            if (pe_export_is_forwarder(&exports, rva)) {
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

static bool module_monitor_match(const LDR_DLL_LOADED_NOTIFICATION_DATA *loaded)
{
    if (!monitor_entries) return false;
    runtime_host_tls_t *tls = common_thread_tls();
    if (!tls) return false;
    const context_thread_env_t *env = &tls->context;
    bool guest = env->host_context->ContextFlags != 0;
#if !defined(_WIN64)
    guest = guest || context_wow64_cpu(env) != NULL;
#endif
    if (!guest) return false;

    for (const api_monitor_entry_t *entry = monitor_entries; entry; entry = entry->next) {
        const UNICODE_STRING *name = wcspbrk(entry->name_or_path, L"\\/") ?
            loaded->FullDllName : loaded->BaseDllName;
        int length = name->Length / sizeof(wchar_t);
        if (CompareStringOrdinal(entry->name_or_path, -1, name->Buffer, length, TRUE) == CSTR_EQUAL)
            return true;
    }
    return false;
}

static VOID CALLBACK api_dll_notification(ULONG reason, PCLDR_DLL_NOTIFICATION_DATA data, PVOID context)
{
    if (reason == LDR_DLL_NOTIFICATION_REASON_LOADED) {
        api_module_t *module = api_register_module((uintptr_t)data->Loaded.DllBase, data->Loaded.SizeOfImage,
            data->Loaded.BaseDllName, false);
        if (module_monitor_match(&data->Loaded)) {
            memory_mapping_t *mapping = memory_mapping_prepare(module->base, module->size);
            memory_mapping_publish(mapping);
            module->monitored = true;
        }
    } else if (reason == LDR_DLL_NOTIFICATION_REASON_UNLOADED) {
        module_unload((uintptr_t)data->Unloaded.DllBase);
    }
}

static void module_initial(gaddr_t base, const UNICODE_STRING * name)
{
    const IMAGE_NT_HEADERS * headers = module_headers(base);
    api_register_module(base, headers->OptionalHeader.SizeOfImage, name, true);
}

void api_init(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    loader_lock =
        (__typeof__(&LdrLockLoaderLock))(uintptr_t)GetProcAddress(ntdll, "LdrLockLoaderLock");
    if (!loader_lock)
        common_failure_fatal("runtime_failure operation=GetProcAddress(LdrLockLoaderLock) error=%u", (unsigned)GetLastError());
    loader_unlock =
        (__typeof__(&LdrUnlockLoaderLock))(uintptr_t)GetProcAddress(ntdll, "LdrUnlockLoaderLock");
    if (!loader_unlock)
        common_failure_fatal("runtime_failure operation=GetProcAddress(LdrUnlockLoaderLock) error=%u", (unsigned)GetLastError());
    __typeof__(&LdrRegisterDllNotification) register_notification =
        (__typeof__(&LdrRegisterDllNotification))(uintptr_t)GetProcAddress(ntdll, "LdrRegisterDllNotification");
    if (!register_notification)
        common_failure_fatal("runtime_failure operation=GetProcAddress(LdrRegisterDllNotification) error=%u",
            (unsigned)GetLastError());

    ULONG_PTR loader_cookie = module_list_lock();
    PVOID notification_cookie = NULL;
    NTSTATUS status = register_notification(0, api_dll_notification, NULL, &notification_cookie);
    if (status < 0) common_failure_fatal("runtime_failure operation=LdrRegisterDllNotification status=0x%08x", (unsigned)status);
    const PEB_LDR_DATA * loader = NtCurrentTeb()->ProcessEnvironmentBlock->Ldr;
    const LIST_ENTRY * head = &loader->InMemoryOrderModuleList;
    for (const LIST_ENTRY * link = head->Flink; link != head; link = link->Flink) {
        const LDR_DATA_TABLE_ENTRY * entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
        /* The public SDK exposes FullDllName. Its final component is the module name. */
        UNICODE_STRING name = entry->FullDllName;
        for (USHORT i = 0; i < entry->FullDllName.Length / 2; ++i) {
            if (entry->FullDllName.Buffer[i] == L'\\' || entry->FullDllName.Buffer[i] == L'/') {
                name.Buffer = entry->FullDllName.Buffer + i + 1;
                name.Length = (USHORT)(entry->FullDllName.Length - (i + 1) * 2);
            }
        }
        module_initial((uintptr_t)entry->DllBase, &name);
    }
    AcquireSRWLockExclusive(&api_lock);
    module_bindings();
    const api_module_t *ntdll_module = module_find((uintptr_t)ntdll);
    ReleaseSRWLockExclusive(&api_lock);
    syscall_register_exports(ntdll_module->exports, ntdll_module->export_count);

    module_list_unlock(loader_cookie);
    wbem_init();
    dxgi_init();
}

bool api_match(gaddr_t target, api_export_t *result)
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
