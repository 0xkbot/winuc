#include <winsock2.h>
#include <ws2tcpip.h>
#include "api.h"
#include "backend/common/pe_exports.h"
#include "backend/runtime/api/api.h"
#include "backend/runtime/api/syscall_entry.h"
#include "backend/runtime/handler/system.h"
#include "backend/common/common.h"
#include "backend/runtime/api/registration.h"
#include "backend/runtime/api/signature.h"
#include "backend/runtime/api/syscall_number.h"
#include "backend/runtime/context/state.h"
#include "backend/runtime/wow64/common.h"
#include "backend/runtime/wow64/memory/memory.h"
#include "backend/runtime/wow64/ntdll.h"

/* Clang's AMD64 floating-point marker for this freestanding object. */
int _fltused = 0x9875;

typedef struct abi_source {
    const runtime_cpu_state_t *cpu;
    gaddr_t stack;
    bool syscall;
} abi_source_t;

typedef struct wow64_api_index {
    api_export_t *items;
    size_t count;
} wow64_api_index_t;

typedef struct wow64_api_binding {
    api_export_define_t *definition;
    uintptr_t key;
} wow64_api_binding_t;

__declspec(allocate("w64api$a")) __attribute__((used))
static const api_export_module_t *const ordinary_begin = NULL;
__declspec(allocate("w64api$z")) __attribute__((used))
static const api_export_module_t *const ordinary_end = NULL;
__declspec(allocate("w64sys$a")) __attribute__((used))
static const api_export_module_t *const syscalls_begin = NULL;
__declspec(allocate("w64sys$z")) __attribute__((used))
static const api_export_module_t *const syscalls_end = NULL;

static size_t (*native_strlen)(const char *);
static int (*native_strcmp)(const char *, const char *);
static int (*native_snprintf)(char *, size_t, const char *, ...);
static NTSTATUS (NTAPI *native_ansi_size)(ULONG *, const char *, ULONG);
static NTSTATUS (NTAPI *native_ansi_convert)(wchar_t *, ULONG, ULONG *, const char *, ULONG);
static system_application_bounds_t native_application_bounds;

static wow64_api_index_t ordinary;
static wow64_api_index_t syscalls;
/**
 * @brief 在排序后的 AMD64 签名表中按名称查找日志签名。
 * @param name ntdll 导出名称。
 * @return 进程期借用的 AMD64 签名，未命中时为空。
 */
static const api_signature_t * signature_find(const char * name)
{
    size_t begin = 0, end = sigdb_x64_count;
    while (begin < end) {
        size_t middle = begin + (end - begin) / 2;
        const api_signature_t * signature = sigdb_x64_table[middle];
        int order = native_strcmp(name, signature->name);
        if (order == 0) return signature;
        if (order < 0) end = middle;
        else begin = middle + 1;
    }
    return NULL;
}

/**
 * @brief 按键、handler、签名和名称排列同址导出，以保留实际干预及观察定义。
 * @param lhs 排序中的左侧 api_export_t。
 * @param rhs 排序中的右侧 api_export_t。
 * @return 供 qsort 消费的比较结果。
 */
static int export_order(const void * lhs, const void * rhs)
{
    const api_export_t * a = lhs, * b = rhs;
    if (a->target != b->target) return a->target < b->target ? -1 : 1;
    if (!!a->hook != !!b->hook) return a->hook ? -1 : 1;
    if (!!a->signature != !!b->signature) return a->signature ? -1 : 1;
    return native_strcmp(a->name, b->name);
}

/**
 * @brief 在排好序的 AMD64 地址或服务号索引中查找真实键。
 * @param index 要查询的索引。
 * @param key 函数实际地址或完整服务号。
 * @return 索引持有的匹配项，未命中时为空。
 */
static api_export_t *index_find(const wow64_api_index_t *index, uintptr_t key)
{
    size_t begin = 0, end = index->count;
    while (begin < end) {
        size_t middle = begin + (end - begin) / 2;
        if (index->items[middle].target < key) begin = middle + 1;
        else end = middle;
    }
    return begin < index->count && index->items[begin].target == key ? &index->items[begin] : NULL;
}

/**
 * @brief 在普通索引按名称匹配 ntdll 导出。
 * @param name 登记定义中的导出名称。
 * @return 普通索引中的对应项，未命中时为空。
 */
static api_export_t *named_export(const char *name)
{
    for (size_t i = 0; i < ordinary.count; ++i) {
        api_export_t *entry = &ordinary.items[i];
        if (!native_strcmp(entry->name, name)) return entry;
    }
    return NULL;
}

/**
 * @brief 应用静态登记并按实际键整理 AMD64 监控索引。
 * @param index 接收或原位整理的索引。
 * @param first 登记模块指针区间起点。
 * @param end 登记模块指针区间的尾后位置。
 * @param syscall 为真时从真实入口解析服务号，否则以实际地址登记。
 * @param sort 已从 AMD64 ntdll 绑定的排序函数。
 */
static void register_index(wow64_api_index_t *index, const api_export_module_t *const *first,
    const api_export_module_t *const *end, bool syscall,
    void (*sort)(void *, size_t, size_t, int (*)(const void *, const void *)))
{
    size_t count = 0;
    for (const api_export_module_t *const *module = first; module < end; ++module)
        count += (*module)->count;
    wow64_api_binding_t *bindings = !syscall && count ? wow64_amd64_alloc(count * sizeof(*bindings)) : NULL;
    size_t bound = 0;
    if (syscall && count) index->items = wow64_amd64_alloc(count * sizeof(*index->items));
    for (const api_export_module_t *const *module = first; module < end; ++module) {
        for (size_t i = 0; i < (*module)->count; ++i) {
            api_export_define_t *definition = &(*module)->exports[i];
            if (syscall && !definition->hook && !definition->signature) continue;
            api_export_t *entry = named_export(definition->name);
            if (!entry) continue;
            if (syscall) {
                uint32_t number = 0;
                if (!syscall_number(entry->target, &number)) continue;
                entry = &index->items[index->count++];
                *entry = (api_export_t){.name = definition->name, .target = number};
            }
            entry->hook = definition->hook;
            entry->signature = definition->signature;
            if (!syscall) bindings[bound++] = (wow64_api_binding_t){definition, entry->target};
        }
    }
    if (index->count) sort(index->items, index->count, sizeof(*index->items), export_order);
    size_t unique = 0;
    for (size_t i = 0; i < index->count; ++i) {
        api_export_t entry = index->items[i];
        if (!unique || index->items[unique - 1].target != entry.target)
            index->items[unique++] = entry;
    }
    index->count = unique;
    for (size_t i = 0; i < bound; ++i)
        bindings[i].definition->function = index_find(index, bindings[i].key);
    if (bindings) wow64_amd64_free(bindings);
}

/** @brief 绑定 AMD64 日志依赖并按本进程 ntdll 的实际导出建立地址和服务号索引。 */
void wow64_amd64_api_init(void)
{
    __typeof__(&NtQuerySystemInformation) query_system =
        wow64_amd64_ntdll_export("NtQuerySystemInformation");
    system_basic_information_t info = {0};
    NTSTATUS status = query_system((SYSTEM_INFORMATION_CLASS)SYSTEM_CLASS_BASIC_INFORMATION,
        &info, sizeof(info), NULL);
    if (!NT_SUCCESS(status))
        wow64_amd64_failure_status("NtQuerySystemInformation(SystemBasicInformation)", status);
    native_application_bounds.minimum = info.minimum_address;
    native_application_bounds.maximum = info.maximum_address;

    native_strlen = wow64_amd64_ntdll_export("strlen");
    native_strcmp = wow64_amd64_ntdll_export("strcmp");
    native_snprintf = wow64_amd64_ntdll_export("_snprintf");
    native_ansi_size = wow64_amd64_ntdll_export("RtlMultiByteToUnicodeSize");
    native_ansi_convert = wow64_amd64_ntdll_export("RtlMultiByteToUnicodeN");
    void (*sort)(void *, size_t, size_t, int (*)(const void *, const void *)) =
        wow64_amd64_ntdll_export("qsort");

    pe_exports_t exports = pe_exports_open(wow64_amd64_ntdll_image());
    ordinary.items = wow64_amd64_alloc((uint64_t)exports.table->NumberOfNames * sizeof(*ordinary.items));
    for (DWORD i = 0; i < exports.table->NumberOfNames; ++i) {
        const char *name = pe_export_name(&exports, i);
        if (!((name[0] == 'N' && name[1] == 't') || (name[0] == 'Z' && name[1] == 'w'))) continue;
        DWORD rva = exports.functions[exports.ordinals[i]];
        const BYTE *target = pe_export_direct(&exports, rva);
        if (!target) continue;
        ordinary.items[ordinary.count++] = (api_export_t){
            .name = name,
            .ordinal = exports.table->Base + exports.ordinals[i],
            .rva = rva,
            .target = (uintptr_t)target,
            .signature = signature_find(name),
        };
    }
    /* The real exported names still exist before ordinary address aliases merge. */
    register_index(&syscalls, &syscalls_begin + 1, &syscalls_end, true, sort);
    register_index(&ordinary, &ordinary_begin + 1, &ordinary_end, false, sort);
}

/**
 * @brief 为 AMD64 调用日志查找某个实际函数地址的导出名称。
 * @param address AMD64 目标地址。
 * @return 借用的导出名称，无记录时为空。
 */
static const char * function_name(gaddr_t address)
{
    const api_export_t * function = index_find(&ordinary, address);
    return function ? function->name : NULL;
}

/**
 * @brief 经 ntdll 将指定长度的 ANSI 字节转换为 UTF-16。
 * @param text 输入字节缓冲。
 * @param count 输入字节数。
 * @param length 接收输出的 UTF-16 码元数。
 * @return AMD64 自有缓冲，调用方用 wow64_amd64_free 释放。
 */
static wchar_t * ansi_to_wide(const char * text, uint64_t count, uint64_t * length)
{
    ULONG size = 0;
    NTSTATUS status = native_ansi_size(&size, text, (ULONG)count);
    if (status < 0) wow64_amd64_failure_status("RtlMultiByteToUnicodeSize", status);
    wchar_t * wide = wow64_amd64_alloc(size);
    status = native_ansi_convert(wide, size, &size, text, (ULONG)count);
    if (status < 0) wow64_amd64_failure_status("RtlMultiByteToUnicodeN", status);
    *length = size / sizeof(*wide);
    return wide;
}

/**
 * @brief 按 AMD64 签名描述从入口或返回现场取得供日志使用的字节。
 * @param source CPU、参数区及 syscall ABI 来源。
 * @param location 签名生成的寄存器和栈分片描述。
 * @param size 目的值的总字节数。
 * @param frame 接收依签名重组的值。
 */
static void value_fetch(const abi_source_t *source, const api_abi_location_t * location,
    uint64_t size, uint8_t * frame)
{
    const runtime_cpu_state_t *cpu = source->cpu;
    memset(frame, 0, (size_t)size);
    for (unsigned i = 0; i < location->count; ++i) {
        const api_abi_piece_t * piece = &location->pieces[i];
        uint8_t * output = frame + piece->value_offset;
        switch (piece->space) {
        case API_ABI_GPR: {
            unsigned index = piece->index;
            if (source->syscall && index == 1) index = 10;
            const uint8_t * value = (const uint8_t *)&cpu->gpr[index];
            memcpy(output, value + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_VECTOR: {
            uint8_t vector[32] = {0};
            memcpy(vector, cpu->fx + 160 + piece->index * 16, 16);
            memcpy(vector + 16, cpu->ymmh + piece->index * 16, 16);
            memcpy(output, vector + piece->source_offset, (size_t)piece->size);
            break;
        }
        case API_ABI_X87:
            wow64_amd64_failure_status("AMD64 API signature x87 location", (NTSTATUS)0xc000007bu);
        case API_ABI_STACK:
            memcpy(output, (const void *)(uintptr_t)(source->stack + piece->source_offset),
                (size_t)piece->size);
            break;
        }
    }
}

/**
 * @brief 查询用于格式化地址的 AMD64 实际页面信息。
 * @param address 日志需要查询的实参地址。
 * @param info 查询成功时接收页面信息。
 * @return 地址处在系统应用地址范围且查询成功时为真。
 */
static bool format_query_memory(gaddr_t address, MEMORY_BASIC_INFORMATION * info)
{
    if (address < native_application_bounds.minimum || address > native_application_bounds.maximum)
        return false;
    return wow64_amd64_nt_query_vm(WOW64_CURRENT_PROCESS, (void *)(uintptr_t)address, 0, /* MemoryBasicInformation */
        info, sizeof(*info), NULL) >= 0;
}

#define CALL_FORMAT_ALLOC wow64_amd64_alloc
#define CALL_FORMAT_FREE wow64_amd64_free
#define CALL_FORMAT_STRLEN native_strlen
#define CALL_FORMAT_STRCMP native_strcmp
#define CALL_FORMAT_SNPRINTF native_snprintf
#include "backend/runtime/api/call_format.h"
#undef CALL_FORMAT_SNPRINTF
#undef CALL_FORMAT_STRCMP
#undef CALL_FORMAT_STRLEN
#undef CALL_FORMAT_FREE
#undef CALL_FORMAT_ALLOC

/**
 * @brief 在 AMD64 提取已登记调用的实际参数和返回边界，交给 PE32 日志消费者。
 * @param cpu 调用点的 GUEST CPU 现场。
 * @param target 函数实际地址或完整服务号。
 * @param syscall 为真时使用服务号索引和 syscall 参数位置。
 * @param return_pc syscall 原续行，普通调用从 GUEST 栈读取。
 * @param observation 命中时接收供 PE32 消费的观察数据。
 * @return 已绑定的 handler 地址，未命中或无 handler 时为零。
 */
gaddr_t wow64_amd64_api_capture(const runtime_cpu_state_t *cpu, gaddr_t target,
    bool syscall, gaddr_t return_pc, wow64_call_observation_t *observation)
{
    const api_export_t *function = index_find(syscall ? &syscalls : &ordinary, target);
    if (!function) return 0;
    if (!syscall) memcpy(&return_pc, (const void *)(uintptr_t)cpu->gpr[4], sizeof(return_pc));
    abi_source_t source = {cpu, cpu->gpr[4] + 0x28, syscall};
    const api_signature_t * signature = function->signature;
    gaddr_t result_address = 0;
    if (signature && signature->ret.type && signature->ret.location->mode == API_ABI_INDIRECT)
        value_fetch(&source, signature->ret.location, sizeof(result_address), (uint8_t *)&result_address);
    uint8_t * arguments = NULL;
    char * name = call_capture_data(function->name, &source, signature, wow64_call_x86_alloc, &arguments);
    *observation = (wow64_call_observation_t){
        .name = (gaddr_t)(uintptr_t)name,
        .signature = (gaddr_t)(uintptr_t)signature,
        .arguments = (gaddr_t)(uintptr_t)arguments,
        .return_pc = return_pc,
        .result_address = result_address,
    };
    return function->hook;
}

/**
 * @brief 在 AMD64 HOST 格式化返回现场和入口保存的实参。
 * @param cpu GUEST 返回现场。
 * @param signature 进程期借用的 AMD64 签名地址。
 * @param arguments 日志记录保存的实参字节。
 * @param result_address 间接返回对象地址，直接返回时为零。
 * @return PE32 堆上的 UTF-8 文本，PE32 消费者用 common_free 归还。
 */
char * wow64_amd64_api_format(const runtime_cpu_state_t * cpu, gaddr_t signature,
    const uint8_t * arguments, gaddr_t result_address)
{
    abi_source_t source = {cpu, cpu->gpr[4] + 0x28, false};
    text_t text = format_call((const api_signature_t *)(uintptr_t)signature, arguments, result_address, &source);
    size_t size = (size_t)(text.length + 1);
    char * line = wow64_call_x86_alloc(size);
    memcpy(line, text.data, size);
    wow64_amd64_free(text.data);
    return line;
}

/**
 * @brief 将借用的 UTF-16 文本转换为日志 UTF-8。
 * @param source 本次调用借用的 UTF-16 字符缓冲。
 * @param count 输入的 UTF-16 码元数。
 * @return AMD64 分配的 UTF-8 文本，由调用方用 wow64_amd64_free 释放。
 */
char *wow64_amd64_api_format_wide(const wchar_t *source, uint64_t count)
{
    text_t text = {0};
    put_text(&text, (gaddr_t)(uintptr_t)source, 2, count);
    return text.data;
}

/**
 * @brief 在 AMD64 生成执行原 syscall 并回到原控制流的入口。
 * @param pc 原 syscall 指令 PC。
 * @param next_pc 原调用点后续指令 PC。
 * @param entry 调用者提供的机器码输出缓冲。
 */
void wow64_amd64_api_syscall_write(gaddr_t pc, gaddr_t next_pc, uint8_t * entry)
{
    syscall_entry_write_amd64(pc, next_pc, entry);
}
