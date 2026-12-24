#include "api.h"
#include "../handler/wbem/wbem.h"
#include "../handler/dxgi.h"
#include <psapi.h>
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


__declspec(allocate("ucapi$a")) const api_export_module_t * const api_exports_begin = NULL;
__declspec(allocate("ucapi$z")) const api_export_module_t * const api_exports_end = NULL;
__declspec(allocate("ucsys$a")) const api_export_module_t * const api_syscalls_begin = NULL;
__declspec(allocate("ucsys$z")) const api_export_module_t * const api_syscalls_end = NULL;

typedef struct api_module {
    gaddr_t base;
    uint64_t size;
    wchar_t * name;
    api_export_t * exports;
    uint64_t export_count;
    char * names;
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

static api_export_t * export_find(api_module_t * module, gaddr_t target)
{
    api_export_t * selected = NULL;
    for (uint64_t i = 0; i < module->export_count; ++i) {
        api_export_t * function = &module->exports[i];
        /* Forwarders name another module's code; only its actual owner matches it. */
        if (!function->target || function->target != target) continue;
        unsigned weight = (function->hook ? 4u : 0u) + (function->signature ? 2u : 0u) + (function->name ? 1u : 0u);
        unsigned selected_weight = selected ? (selected->hook ? 4u : 0u) + (selected->signature ? 2u : 0u) + (selected->name ? 1u : 0u) : 0;
        if (!selected || weight > selected_weight) selected = function;
    }
    return selected;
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
    for (uint64_t i = 0; i < module->export_count; ++i) {
        api_export_t * function = &module->exports[i];
        if (!function->target) continue;
        api_export_t * actual = export_find(module, function->target);
        function->hook = actual->hook;
        function->signature = actual->signature;
    }
}

static void module_bind(api_module_t * module)
{
    UNICODE_STRING name = {(USHORT)(wcslen(module->name) * 2), 0, module->name};
    for (const api_export_module_t * const * registered = &api_exports_begin + 1;
         registered < &api_exports_end; ++registered) {
        const api_export_module_t * definition = *registered;
        if (!module_name_equal(definition->name, &name)) continue;
        for (uint64_t i = 0; i < definition->count; ++i) {
            api_export_define_t * binding = &definition->exports[i];
            for (uint64_t j = 0; j < module->export_count; ++j) {
                api_export_t * function = &module->exports[j];
                if (!function->name || strcmp(function->name, binding->name)) continue;
                function->hook = binding->hook;
                function->signature = binding->signature;
                if (function->target) binding->function = function;
            }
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

void api_methods_record(api_export_t * methods, uint64_t count)
{
    for (uint64_t i = 0; i < count; ++i) {
        if (!methods[i].target) continue; /* No adapter means no DXGI method was obtained. */
        api_method_location_t * location = &api_method_locations[api_method_location_count++];
        location->function = &methods[i];
        method_location(location, methods[i].target);
    }
}

static void module_forwarders(void)
{
    /* Windows serializes real module notifications. All image reads happen before
     * taking the index leaf lock; only copied names and final metadata are used inside. */
    AcquireSRWLockExclusive(&api_lock);
    for (uint64_t m = 0; m < api_module_count; ++m) module_bind(api_modules[m]);
    ReleaseSRWLockExclusive(&api_lock);
    bool changed = false;
    do {
    changed = false;
    for (uint64_t m = 0; m < api_module_count; ++m) {
        api_module_t * module = api_modules[m];
        UNICODE_STRING owner_name = {(USHORT)(wcslen(module->name) * 2), 0, module->name};
        const IMAGE_NT_HEADERS * headers = module_headers(module->base);
        IMAGE_DATA_DIRECTORY directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        for (uint64_t i = 0; i < module->export_count; ++i) {
            api_export_t * forward = &module->exports[i];
            if (!forward->rva || forward->rva < directory.VirtualAddress
                || forward->rva - directory.VirtualAddress >= directory.Size) continue;
            const char * source = (const char *)(uintptr_t)(module->base + forward->rva);
            size_t length = strlen(source) + 1;
            char * name = common_alloc(length);
            memcpy(name, source, length);
            char * separator = strrchr(name, '.');
            size_t module_length = (size_t)(separator - name);
            const char * symbol = separator + 1;
            uint32_t ordinal = 0;
            if (*symbol == '#') {
                for (const char * digit = symbol + 1; *digit; ++digit)
                    ordinal = ordinal * 10 + (unsigned)(*digit - '0');
            }
            AcquireSRWLockExclusive(&api_lock);
            api_export_t * actual = NULL;
            for (uint64_t j = 0; j < api_module_count && !actual; ++j) {
                api_module_t * owner = api_modules[j];
                if (!module_ascii_equal(owner->name, name, module_length)) continue;
                for (uint64_t k = 0; k < owner->export_count; ++k) {
                    api_export_t * candidate = &owner->exports[k];
                    if ((*symbol == '#' && candidate->ordinal == ordinal)
                        || (*symbol != '#' && candidate->name && !strcmp(candidate->name, symbol))) {
                        if (candidate->target) actual = candidate;
                        break;
                    }
                }
            }
            if (actual) {
                uintptr_t previous_target = forward->target, previous_hook = forward->hook;
                const api_signature_t * previous_signature = forward->signature;
                forward->target = actual->target;
                if (actual->hook) {
                    forward->hook = actual->hook;
                    forward->signature = actual->signature;
                } else if (forward->hook) {
                    changed = true;
                    actual->hook = forward->hook;
                    actual->signature = forward->signature;
                } else if (actual->signature) forward->signature = actual->signature;
                if (previous_target != forward->target || previous_hook != forward->hook
                    || previous_signature != forward->signature) changed = true;
                for (const api_export_module_t * const * p = &api_exports_begin + 1; p < &api_exports_end; ++p) {
                    const api_export_module_t * definition = *p;
                    for (uint64_t n = 0; n < definition->count; ++n) {
                        api_export_define_t * binding = &definition->exports[n];
                        if (module_ascii_equal(definition->name, name, module_length)
                            && !strcmp(binding->name, symbol)) binding->function = actual;
                        /* Bind a forwarder's own ordinary definition as well. */
                        if (forward->name && module_name_equal(definition->name, &owner_name)
                            && !strcmp(binding->name, forward->name)) binding->function = actual;
                    }
                }
            }
            ReleaseSRWLockExclusive(&api_lock);
            common_free(name);
        }
    }
    AcquireSRWLockExclusive(&api_lock);
    for (uint64_t m = 0; m < api_module_count; ++m) module_aliases(api_modules[m]);
    ReleaseSRWLockExclusive(&api_lock);
    } while (changed);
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
    for (const api_export_module_t * const * p = &api_syscalls_begin + 1; p < &api_syscalls_end; ++p) {
        for (uint64_t i = 0; i < (*p)->count; ++i) {
            api_export_define_t * definition = &(*p)->exports[i];
            for (uint64_t j = 0; j < used; ++j) {
                if (!strcmp(definition->name, selected[j].name))
                    definition->function = &entries[selected[j].target];
            }
        }
    }
    ReleaseSRWLockExclusive(&api_lock);
    common_free(selected);
}

void api_register_module(gaddr_t base, uint64_t size, const UNICODE_STRING * name)
{
    const IMAGE_NT_HEADERS * headers = module_headers(base);
    api_module_t * module = common_alloc(sizeof(*module));
    module->base = base;
    module->size = size;
    module->name = common_alloc((uint64_t)name->Length + 2);
    memcpy(module->name, name->Buffer, name->Length);
    IMAGE_DATA_DIRECTORY directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (directory.VirtualAddress) {
        const BYTE * image = (const BYTE *)(uintptr_t)base;
        const IMAGE_EXPORT_DIRECTORY * table = (const IMAGE_EXPORT_DIRECTORY *)(image + directory.VirtualAddress);
        const DWORD * functions = (const DWORD *)(image + table->AddressOfFunctions);
        const DWORD * names = (const DWORD *)(image + table->AddressOfNames);
        const WORD * ordinals = (const WORD *)(image + table->AddressOfNameOrdinals);
        uint64_t total = 0, name_bytes = 0;
        for (DWORD f = 0; f < table->NumberOfFunctions; ++f) {
            uint64_t aliases = 0;
            for (DWORD n = 0; n < table->NumberOfNames; ++n) if (ordinals[n] == f) ++aliases;
            total += aliases ? aliases : 1;
        }
        for (DWORD n = 0; n < table->NumberOfNames; ++n) name_bytes += strlen((const char *)image + names[n]) + 1;
        module->export_count = total;
        module->exports = total ? common_alloc(total * sizeof(*module->exports)) : NULL;
        module->names = name_bytes ? common_alloc(name_bytes) : NULL;
        char * destination = module->names;
        uint64_t index = 0;
        for (DWORD f = 0; f < table->NumberOfFunctions; ++f) {
            uintptr_t target = functions[f] ? (uintptr_t)(base + functions[f]) : 0;
            if (functions[f] >= directory.VirtualAddress && functions[f] - directory.VirtualAddress < directory.Size)
                target = 0;
            uint64_t first = index;
            for (DWORD n = 0; n < table->NumberOfNames; ++n) {
                if (ordinals[n] != f) continue;
                const char * source = (const char *)image + names[n];
                size_t length = strlen(source) + 1;
                memcpy(destination, source, length);
                module->exports[index++] = (api_export_t){destination, table->Base + f, functions[f], target, 0, sigdb_find(source)};
                destination += length;
            }
            if (index == first)
                module->exports[index++] = (api_export_t){NULL, table->Base + f, functions[f], target, 0, NULL};
        }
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
    module_bind(module);
    module_methods(module, name);
    ReleaseSRWLockExclusive(&api_lock);
    if (old) common_free(old);
    module_forwarders();
    if (module_name_equal(L"ntdll.dll", name)) syscall_register_exports(module->exports, module->export_count);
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
    for (const api_export_module_t * const * p = &api_exports_begin + 1; p < &api_exports_end; ++p) {
        for (uint64_t i = 0; i < (*p)->count; ++i) {
            api_export_define_t * definition = &(*p)->exports[i];
            if (!definition->function) continue;
            uintptr_t address = (uintptr_t)definition->function;
            if ((address >= (uintptr_t)module->exports
                && address - (uintptr_t)module->exports < module->export_count * sizeof(*module->exports))
                || (definition->function->target >= base && definition->function->target - base < module->size))
                definition->function = NULL;
        }
    }
    for (uint64_t m = 0; m < api_module_count; ++m) {
        api_module_t * other = api_modules[m];
        for (uint64_t i = 0; i < other->export_count; ++i) {
            api_export_t * function = &other->exports[i];
            if (function->target >= base && function->target - base < module->size) {
                function->target = 0; function->hook = 0; function->signature = NULL;
            }
        }
    }
    for (uint64_t i = 0; i < api_method_location_count; ++i) {
        api_export_t * function = api_method_locations[i].function;
        if (function->target >= base && function->target - base < module->size) function->target = 0;
    }
    if (ntdll) {
        removed_syscalls = syscall_exports;
        syscall_exports = NULL; syscall_export_count = 0;
        for (const api_export_module_t * const * p = &api_syscalls_begin + 1; p < &api_syscalls_end; ++p)
            for (uint64_t i = 0; i < (*p)->count; ++i) (*p)->exports[i].function = NULL;
    }
    ReleaseSRWLockExclusive(&api_lock);
    if (removed_syscalls) common_free(removed_syscalls);
    if (module->exports) common_free(module->exports);
    if (module->names) common_free(module->names);
    common_free(module->name);
    common_free(module);
}

static VOID CALLBACK api_dll_notification(ULONG reason, PCLDR_DLL_NOTIFICATION_DATA data, PVOID context)
{
    if (reason == LDR_DLL_NOTIFICATION_REASON_LOADED)
        api_register_module((uintptr_t)data->Loaded.DllBase, data->Loaded.SizeOfImage, data->Loaded.BaseDllName);
    else if (reason == LDR_DLL_NOTIFICATION_REASON_UNLOADED) module_unload((uintptr_t)data->Unloaded.DllBase);
}

static void module_initial(gaddr_t base, const UNICODE_STRING * name)
{
    const IMAGE_NT_HEADERS * headers = module_headers(base);
    api_register_module(base, headers->OptionalHeader.SizeOfImage, name);
}

void api_init(void)
{
    __typeof__(&LdrRegisterDllNotification) register_notification =
        (__typeof__(&LdrRegisterDllNotification))(uintptr_t)GetProcAddress(
            GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification");
    if (!register_notification)
        common_failure_fatal("runtime_failure operation=GetProcAddress(LdrRegisterDllNotification) error=%u",
            (unsigned)GetLastError());
    PVOID cookie = NULL;
    NTSTATUS status = register_notification(0, api_dll_notification, NULL, &cookie);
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
    api_method_locations = common_alloc((WBEM_METHOD_COUNT + DXGI_METHOD_COUNT) * sizeof(*api_method_locations));
    wbem_init();
    dxgi_init();
}

const api_export_t * api_match(gaddr_t target)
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
    ReleaseSRWLockShared(&api_lock);
    return found;
}

const api_export_t * api_match_syscall(uint32_t number)
{
    AcquireSRWLockShared(&api_lock);
    const api_export_t * found = number < syscall_export_count && syscall_exports[number].name
        ? &syscall_exports[number] : NULL;
    ReleaseSRWLockShared(&api_lock);
    return found;
}
