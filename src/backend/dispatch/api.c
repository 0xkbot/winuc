/* api：导出解析、模块范围、符号索引与 DLL 通知。契约见 docs/design/api.md。 */
#include "api_int.h"
#include "backend/trace/trace.h"
#include <stdlib.h>
#include <psapi.h>

/* ---------------------------------------------------------------- 导出解析 */

static void export_read(void *destination, gaddr_t source, size_t size)
{
    common_copy_fault_t fault = {0};
    if (!common_copy_guest((uintptr_t)destination, source, size, &fault))
        common_failure_fatal(&(common_failure_t){.operation = "pe_export_read", .status = (uint32_t)fault.status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
            .address = fault.address, .size = size});
}

static int export_compare(gaddr_t address, const char *name, pe_export_read_t read)
{
    for (size_t i = 0;; i++) {
        unsigned char value = 0;
        read(&value, address + i, 1);
        unsigned char expected = (unsigned char)name[i];
        if (value != expected)
            return (int)value - (int)expected;
        if (value == 0)
            return 0;
    }
}

bool pe_export_lookup_with_reader(gaddr_t base, const char *name, gaddr_t *out, pe_export_read_t read)
{
    LONG nt_offset = 0;
    WORD magic = 0;
    read(&nt_offset, base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    read(&magic, base + (DWORD)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader), sizeof(magic));
    size_t directory_offset = magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC
        ? offsetof(IMAGE_NT_HEADERS64, OptionalHeader.DataDirectory)
        : offsetof(IMAGE_NT_HEADERS32, OptionalHeader.DataDirectory);
    IMAGE_DATA_DIRECTORY dir = {0};
    IMAGE_EXPORT_DIRECTORY exports = {0};
    read(&dir, base + (DWORD)nt_offset + directory_offset, sizeof(dir));
    read(&exports, base + dir.VirtualAddress, sizeof(exports));
    size_t low = 0, high = exports.NumberOfNames;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        DWORD name_rva = 0;
        read(&name_rva, base + exports.AddressOfNames + mid * sizeof(DWORD), sizeof(name_rva));
        int order = export_compare(base + name_rva, name, read);
        if (order < 0) {
            low = mid + 1;
        } else if (order > 0) {
            high = mid;
        } else {
            WORD ordinal = 0;
            DWORD rva = 0;
            read(&ordinal, base + exports.AddressOfNameOrdinals + mid * sizeof(WORD), sizeof(ordinal));
            read(&rva, base + exports.AddressOfFunctions + ordinal * sizeof(DWORD), sizeof(rva));
            if (rva == 0 || (rva >= dir.VirtualAddress && rva - dir.VirtualAddress < dir.Size))
                return false; /* 空槽没有入口，forwarder 不跟随。 */
            *out = (gaddr_t)(base + rva);
            return true;
        }
    }
    return false;
}

bool pe_export_lookup(gaddr_t base, const char *name, gaddr_t *out)
{
    return pe_export_lookup_with_reader(base, name, out, export_read);
}

/* 本次借用原 Factory 绑定组；专项模块不读取 api 的内部导出索引。 */


/* ---------------------------------------------------------------- 模块范围与符号索引（docs/design/api.md#注册与填表） */

/* 固定方法的代码位置用于模块重载；对象实例不参与登记。 */
typedef struct api_method_location {
    UNICODE_STRING module;
    DWORD rva;
} api_method_location_t;
static struct {
    api_binding_t *methods;
    api_method_location_t *locations;
    size_t count;
    bool code64;
} api_method_sets[11]; /* WMI、DXGI、memory、context 及七个原生策略模块。 */
static size_t api_method_set_count;

/* 记录和名称进程期稳定；next 只用于所属模块的取得链或卸载后的空记录池。 */
typedef struct api_owned_binding {
    api_binding_t binding;
    struct api_owned_binding *next;
    char name[];
} api_owned_binding_t;
typedef struct api_module {
    gaddr_t base;
    size_t size;
    api_binding_t **symbols;
    size_t count;
    api_owned_binding_t *owned;
} api_module_t;

/* 叶锁只保护索引和空记录池；映像读取、分配、释放及系统调用均在锁外。 */
static SRWLOCK api_index_lock = SRWLOCK_INIT;
static api_module_t **api_modules;
static size_t api_module_count, api_module_capacity;
static api_owned_binding_t *api_unused_bindings;

static size_t module_position(gaddr_t base)
{
    size_t low = 0, high = api_module_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (api_modules[middle]->base < base)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

/* 调用方持索引锁；返回值只在该次持锁期间有效。 */
static api_module_t *module_find(gaddr_t address)
{
    size_t low = 0, high = api_module_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (api_modules[middle]->base <= address)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == 0)
        return NULL;
    api_module_t *module = api_modules[low - 1];
    return address - module->base < module->size ? module : NULL;
}

static gaddr_t binding_target(const api_binding_t *binding)
{
    return atomic_load_explicit(&binding->target, memory_order_acquire);
}

/* 同址查询维持原内置导出、方法模板登记顺序；普通导出在最后。 */
static size_t binding_priority(const api_binding_t *binding)
{
    for (size_t i = 0; i < API_EXPORT_COUNT; i++)
        if (binding == &api_exports[i].binding)
            return i;
    size_t priority = API_EXPORT_COUNT;
    for (size_t s = 0; s < api_method_set_count; s++) {
        for (size_t i = 0; i < api_method_sets[s].count; i++)
            if (binding == &api_method_sets[s].methods[i])
                return priority + i;
        priority += api_method_sets[s].count;
    }
    return SIZE_MAX;
}

static int symbol_compare(const void *left, const void *right)
{
    const api_binding_t *a = *(api_binding_t *const *)left;
    const api_binding_t *b = *(api_binding_t *const *)right;
    gaddr_t x = binding_target(a), y = binding_target(b);
    if (x != y)
        return x < y ? -1 : 1;
    size_t p = binding_priority(a), q = binding_priority(b);
    return p < q ? -1 : p != q;
}

static size_t symbol_position(const api_module_t *module, gaddr_t target)
{
    size_t low = 0, high = module->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (binding_target(module->symbols[middle]) < target)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

const api_binding_t *api_match(gaddr_t target)
{
    AcquireSRWLockShared(&api_index_lock);
    api_module_t *module = module_find(target);
    const api_binding_t *binding = NULL;
    if (module != NULL) {
        size_t i = symbol_position(module, target);
        if (i < module->count && binding_target(module->symbols[i]) == target)
            binding = module->symbols[i];
    }
    ReleaseSRWLockShared(&api_index_lock);
    return binding;
}

/* 初始化时仍持有真实接口，直接取得方法代码模块及固定 RVA；不持项目锁。 */
static void method_location(api_method_location_t *location, gaddr_t target)
{
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (const WCHAR *)(uintptr_t)target, &module))
        common_failure_fatal(&(common_failure_t){.operation = "GetModuleHandleExW", .status = GetLastError()});
    WCHAR name[MAX_PATH] = {0};
    DWORD length = K32GetModuleBaseNameW(GetCurrentProcess(), module, name, MAX_PATH);
    if (length == 0)
        common_failure_fatal(&(common_failure_t){.operation = "K32GetModuleBaseNameW", .status = GetLastError()});
    location->module.Length = (USHORT)(length * sizeof(WCHAR));
    location->module.MaximumLength = location->module.Length + sizeof(WCHAR);
    location->module.Buffer = common_alloc(location->module.MaximumLength);
    memcpy(location->module.Buffer, name, location->module.MaximumLength);
    location->rva = (DWORD)(target - (uintptr_t)module);
}

void api_register_methods(api_binding_t *methods, size_t count, bool code64)
{
    for (size_t i = 0; i < count; i++)
        methods[i].signature = sigdb_find(methods[i].name, code64);
    api_method_sets[api_method_set_count].methods = methods;
    api_method_sets[api_method_set_count].locations = common_alloc(count * sizeof(api_method_location_t));
    api_method_sets[api_method_set_count].count = count;
    api_method_sets[api_method_set_count].code64 = code64;
    if (code64 == (sizeof(void *) == 8))
        for (size_t i = 0; i < count; i++) {
            gaddr_t target = binding_target(&methods[i]);
            if (target != 0)
                method_location(&api_method_sets[api_method_set_count].locations[i], target);
        }
    api_method_set_count++;
}

void api_register_native(api_binding_t *bindings, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        gaddr_t target = 0;
        if (pe_export_lookup(common_ntdll(true), api_binding_name(&bindings[i]), &target))
            atomic_store_explicit(&bindings[i].target, target, memory_order_release);
    }
    api_register_methods(bindings, count, true);
}

static api_owned_binding_t *binding_take(const char *name, const api_signature_t *signature)
{
    AcquireSRWLockExclusive(&api_index_lock);
    api_owned_binding_t **link = &api_unused_bindings;
    while (*link != NULL) {
        api_owned_binding_t *item = *link;
        if (item->binding.signature == signature && strcmp(item->binding.name, name) == 0) {
            *link = item->next;
            ReleaseSRWLockExclusive(&api_index_lock);
            item->next = NULL;
            return item;
        }
        link = &item->next;
    }
    ReleaseSRWLockExclusive(&api_index_lock);
    size_t length = strlen(name) + 1;
    api_owned_binding_t *item = common_alloc(sizeof(*item) + length);
    memcpy(item->name, name, length);
    item->binding = (api_binding_t){.name = item->name, .signature = signature};
    return item;
}

/* 调用方持独占锁；只回收自有元数据，不释放稳定记录。 */
static void binding_recycle(api_owned_binding_t *item)
{
    atomic_store_explicit(&item->binding.target, 0, memory_order_release);
    item->next = api_unused_bindings;
    api_unused_bindings = item;
}

/* ---------------------------------------------------------------- 模块装卸登记 */

/* 通知数据布局见 docs/design/api.md#实际卸载与登记资源。 */
typedef struct api_dll_notification {
    ULONG flags;
    const UNICODE_STRING *full_name;
    const UNICODE_STRING *base_name;
    PVOID base;
    ULONG size;
} api_dll_notification_t;
enum { API_DLL_LOADED = 1, API_DLL_UNLOADED = 2 };
typedef VOID(CALLBACK *api_dll_callback_t)(ULONG reason, const api_dll_notification_t *data, PVOID context);
typedef NTSTATUS(NTAPI *api_register_notification_t)(ULONG flags, api_dll_callback_t callback, PVOID context,
                                                   PVOID *cookie);

static bool module_name_equal(const char *name, const UNICODE_STRING *base_name)
{
    size_t length = base_name->Length / sizeof(WCHAR);
    for (size_t i = 0; i < length; i++) {
        WCHAR c = base_name->Buffer[i];
        if (c >= L'A' && c <= L'Z')
            c = (WCHAR)(c - L'A' + L'a');
        if (name[i] == '\0' || (WCHAR)(unsigned char)name[i] != c)
            return false;
    }
    return name[length] == '\0';
}

/* 仅用于一次模块登记的排序输入；名称在归并后释放。 */
typedef struct api_export_name {
    gaddr_t target;
    char *name;
    const api_signature_t *signature;
    api_binding_t *hook;
    DWORD order;
} api_export_name_t;

static int export_name_compare(const void *left, const void *right)
{
    const api_export_name_t *a = left, *b = right;
    if (a->target != b->target)
        return a->target < b->target ? -1 : 1;
    return a->order < b->order ? -1 : a->order != b->order;
}

static char *export_name(gaddr_t address)
{
    size_t length = 0;
    unsigned char c = 0;
    do {
        export_read(&c, address + length++, 1);
    } while (c != 0);
    char *name = common_alloc(length);
    export_read(name, address, length);
    return name;
}

/* 模块登记阶段取得一次方法归属；后续重载只按固定模块内位置恢复 target。 */
static void module_methods(api_module_t *module, const UNICODE_STRING *name, bool code64)
{
    for (size_t s = 0; s < api_method_set_count; s++) {
        if (api_method_sets[s].code64 != code64)
            continue;
        for (size_t i = 0; i < api_method_sets[s].count; i++) {
            api_binding_t *binding = &api_method_sets[s].methods[i];
            api_method_location_t *location = &api_method_sets[s].locations[i];
            if (location->module.Buffer == NULL) {
                gaddr_t target = binding_target(binding);
                if (target == 0 || target - module->base >= module->size)
                    continue;
                location->module.Length = name->Length;
                location->module.MaximumLength = name->Length + sizeof(WCHAR);
                location->module.Buffer = common_alloc(location->module.MaximumLength);
                memcpy(location->module.Buffer, name->Buffer, name->Length);
                location->rva = (DWORD)(target - module->base);
            }
            if (location->module.Length == name->Length &&
                _wcsnicmp(location->module.Buffer, name->Buffer, name->Length / sizeof(WCHAR)) == 0)
                atomic_store_explicit(&binding->target, module->base + location->rva, memory_order_release);
        }
    }
}

/* 模块尚未发布；所有临时映像读取和分配都在索引锁外。 */
static void module_symbols(api_module_t *module, const UNICODE_STRING *base_name)
{
    LONG nt_offset = 0;
    WORD magic = 0;
    export_read(&nt_offset, module->base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    gaddr_t optional = module->base + (DWORD)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader);
    export_read(&magic, optional, sizeof(magic));
    bool code64 = magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    module_methods(module, base_name, code64);
    size_t offset = code64 ? offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) :
                             offsetof(IMAGE_OPTIONAL_HEADER32, DataDirectory);
    IMAGE_DATA_DIRECTORY dir = {0};
    IMAGE_EXPORT_DIRECTORY exports = {0};
    export_read(&dir, optional + offset, sizeof(dir));
    if (dir.Size != 0)
        export_read(&exports, module->base + dir.VirtualAddress, sizeof(exports));
    size_t method_count = 0;
    for (size_t s = 0; s < api_method_set_count; s++)
        method_count += api_method_sets[s].count;
    module->symbols = common_alloc(((size_t)exports.NumberOfNames + method_count) * sizeof(*module->symbols));
    api_export_name_t *names = common_alloc((size_t)exports.NumberOfNames * sizeof(*names));
    size_t count = 0;
    for (DWORD i = 0; i < exports.NumberOfNames; i++) {
        WORD ordinal = 0;
        DWORD rva = 0, name_rva = 0;
        export_read(&ordinal, module->base + exports.AddressOfNameOrdinals + i * sizeof(WORD), sizeof(ordinal));
        export_read(&rva, module->base + exports.AddressOfFunctions + ordinal * sizeof(DWORD), sizeof(rva));
        if (rva == 0 || (rva >= dir.VirtualAddress && rva - dir.VirtualAddress < dir.Size))
            continue;
        export_read(&name_rva, module->base + exports.AddressOfNames + i * sizeof(DWORD), sizeof(name_rva));
        char *name = export_name(module->base + name_rva);
        api_binding_t *hook = NULL;
        if (code64 == (sizeof(void *) == 8)) {
            for (size_t k = 0; k < API_EXPORT_COUNT; k++)
                if (module_name_equal(api_exports[k].module, base_name) &&
                    strcmp(api_exports[k].binding.name, name) == 0 &&
                    binding_target(&api_exports[k].binding) == 0) {
                    hook = &api_exports[k].binding;
                    break;
                }
        }
        names[count++] = (api_export_name_t){module->base + rva, name, sigdb_find(name, code64), hook, i};
    }
    qsort(names, count, sizeof(*names), export_name_compare);
    for (size_t first = 0; first < count;) {
        size_t end = first + 1;
        while (end < count && names[end].target == names[first].target)
            end++;
        api_binding_t *binding = NULL;
        const api_signature_t *signature = NULL;
        for (size_t i = first; i < end; i++) {
            if (signature == NULL)
                signature = names[i].signature;
            if (names[i].hook != NULL && (binding == NULL || binding_priority(names[i].hook) < binding_priority(binding)))
                binding = names[i].hook;
        }
        if (binding == NULL) {
            for (size_t s = 0; s < api_method_set_count && binding == NULL; s++)
                for (size_t i = 0; i < api_method_sets[s].count; i++)
                    if (binding_target(&api_method_sets[s].methods[i]) == names[first].target) {
                        binding = &api_method_sets[s].methods[i];
                        break;
                    }
        }
        if (binding == NULL) {
            api_owned_binding_t *item = binding_take(names[first].name, signature);
            item->next = module->owned;
            module->owned = item;
            binding = &item->binding;
        }
        atomic_store_explicit(&binding->target, names[first].target, memory_order_release);
        module->symbols[module->count++] = binding;
        for (size_t i = first; i < end; i++)
            common_free(names[i].name);
        first = end;
    }
    common_free(names);
    /* 本地 WMI 方法及原生 AMD64 NT 模板可在模块登记前已有实际 target。 */
    for (size_t s = 0; s < api_method_set_count; s++)
        for (size_t i = 0; i < api_method_sets[s].count; i++) {
            api_binding_t *binding = &api_method_sets[s].methods[i];
            gaddr_t target = binding_target(binding);
            if (target == 0 || target - module->base >= module->size)
                continue;
            bool present = false;
            for (size_t k = 0; k < module->count; k++)
                present |= module->symbols[k] == binding;
            if (!present)
                module->symbols[module->count++] = binding;
        }
    qsort(module->symbols, module->count, sizeof(*module->symbols), symbol_compare);
}

/* 初始化与装卸通知均在 Windows loader 串行时序内；只有该时序修改模块表。 */
static void module_load(gaddr_t base, size_t size, const UNICODE_STRING *base_name)
{
    api_module_t *module = common_alloc(sizeof(*module));
    module->base = base;
    module->size = size;
    module_symbols(module, base_name);
    api_module_t **storage = NULL;
    size_t capacity = api_module_capacity;
    if (api_module_count == capacity) {
        capacity = (api_module_count + 1) * 2;
        storage = common_alloc(capacity * sizeof(*storage));
    }
    AcquireSRWLockExclusive(&api_index_lock);
    api_module_t **old = NULL;
    if (storage != NULL) {
        if (api_module_count != 0)
            memcpy(storage, api_modules, api_module_count * sizeof(*storage));
        old = api_modules;
        api_modules = storage;
        api_module_capacity = capacity;
    }
    size_t position = module_position(base);
    memmove(api_modules + position + 1, api_modules + position,
            (api_module_count - position) * sizeof(*api_modules));
    api_modules[position] = module;
    api_module_count++;
    ReleaseSRWLockExclusive(&api_index_lock);
    common_free(old);
}

static void module_unload(gaddr_t base)
{
    AcquireSRWLockExclusive(&api_index_lock);
    size_t position = module_position(base);
    api_module_t *module = api_modules[position];
    memmove(api_modules + position, api_modules + position + 1,
            (api_module_count - position - 1) * sizeof(*api_modules));
    api_module_count--;
    for (size_t i = 0; i < module->count; i++)
        atomic_store_explicit(&module->symbols[i]->target, 0, memory_order_release);
    while (module->owned != NULL) {
        api_owned_binding_t *item = module->owned;
        module->owned = item->next;
        binding_recycle(item);
    }
    ReleaseSRWLockExclusive(&api_index_lock);
    common_free(module->symbols);
    common_free(module);
}

static VOID CALLBACK api_dll_notification(ULONG reason, const api_dll_notification_t *data, PVOID context)
{
    common_errors_t saved = common_errors_save();
    switch (reason) {
    case API_DLL_LOADED:
        module_load((uintptr_t)data->base, data->size, data->base_name);
        break;
    case API_DLL_UNLOADED:
        module_unload((uintptr_t)data->base);
        break;
    }
    common_errors_restore(saved);
}

/* 初始模块的 SizeOfImage 从同一映像 PE 头取得；两种 ABI 的字段偏移相同。 */
static void module_initial(gaddr_t base, const UNICODE_STRING *name)
{
    LONG nt_offset = 0;
    DWORD size = 0;
    export_read(&nt_offset, base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    export_read(&size, base + (DWORD)nt_offset + offsetof(IMAGE_NT_HEADERS32, OptionalHeader.SizeOfImage), sizeof(size));
    module_load(base, size, name);
}

typedef NTSTATUS(NTAPI *api_loader_lock_t)(ULONG flags, ULONG *disposition, ULONG_PTR *cookie);
typedef NTSTATUS(NTAPI *api_loader_unlock_t)(ULONG flags, ULONG_PTR cookie);

void api_init(void)
{
    common_errors_t saved = common_errors_save();
    api_exports_init();
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    api_loader_lock_t lock = (api_loader_lock_t)(void *)GetProcAddress(ntdll, "LdrLockLoaderLock");
    api_loader_unlock_t unlock = (api_loader_unlock_t)(void *)GetProcAddress(ntdll, "LdrUnlockLoaderLock");
    api_register_notification_t register_notification =
        (api_register_notification_t)(void *)GetProcAddress(ntdll, "LdrRegisterDllNotification");
    ULONG_PTR loader_cookie = 0;
    NTSTATUS status = lock(0, NULL, &loader_cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrLockLoaderLock", .status = (uint32_t)status});
    PVOID notification_cookie = NULL;
    status = register_notification(0, api_dll_notification, NULL, &notification_cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrRegisterDllNotification", .status = (uint32_t)status});
    LIST_ENTRY *head = &NtCurrentTeb()->ProcessEnvironmentBlock->Ldr->InMemoryOrderModuleList;
    for (LIST_ENTRY *link = head->Flink; link != head; link = link->Flink) {
        const LDR_DATA_TABLE_ENTRY *entry = CONTAINING_RECORD(link, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
        UNICODE_STRING name = entry->FullDllName;
        size_t length = name.Length / sizeof(WCHAR);
        size_t first = length;
        while (first != 0 && name.Buffer[first - 1] != L'\\')
            first--;
        name.Buffer += first;
        name.Length = (USHORT)((length - first) * sizeof(WCHAR));
        name.MaximumLength = name.Length;
        module_initial((uintptr_t)entry->DllBase, &name);
    }
#if !defined(_WIN64)
    /* 原生 AMD64 ntdll 不在 PEB32 模块链；复用已有完整地址。 */
    WCHAR text[] = L"ntdll.dll";
    UNICODE_STRING name = {sizeof(text) - sizeof(WCHAR), sizeof(text), text};
    module_initial(common_ntdll(true), &name);
#endif
    status = unlock(0, loader_cookie);
    if (status != 0)
        common_failure_fatal(&(common_failure_t){.operation = "LdrUnlockLoaderLock", .status = (uint32_t)status});
    common_errors_restore(saved);
}
