#include "wow64_x64.h"
#include "wow64_api.h"
#include "../api/api.h"

/* Clang's AMD64 floating-point marker for this freestanding object. */
int _fltused = 0x9875;

typedef runtime_cpu_state_t abi_source_t;

static size_t (*native_strlen)(const char *);
static int (*native_strcmp)(const char *, const char *);
static int (*native_snprintf)(char *, size_t, const char *, ...);
static NTSTATUS (NTAPI *native_ansi_size)(ULONG *, const char *, ULONG);
static NTSTATUS (NTAPI *native_ansi_convert)(wchar_t *, ULONG, ULONG *, const char *, ULONG);

static api_export_t * ordinary;
static size_t ordinary_count;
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

static int export_order(const void * lhs, const void * rhs)
{
    const api_export_t * a = lhs, * b = rhs;
    if (a->target != b->target) return a->target < b->target ? -1 : 1;
    if (!!a->signature != !!b->signature) return a->signature ? -1 : 1;
    return native_strcmp(a->name, b->name);
}

void wow64_native_api_initialize(void)
{
    native_strlen = wow64_ntdll_export("strlen");
    native_strcmp = wow64_ntdll_export("strcmp");
    native_snprintf = wow64_ntdll_export("_snprintf");
    native_ansi_size = wow64_ntdll_export("RtlMultiByteToUnicodeSize");
    native_ansi_convert = wow64_ntdll_export("RtlMultiByteToUnicodeN");
    void (*native_sort)(void *, size_t, size_t, int (*)(const void *, const void *)) =
        wow64_ntdll_export("qsort");

    const BYTE * base = wow64_ntdll_image();
    const IMAGE_DOS_HEADER * dos = (const void *)base;
    const IMAGE_NT_HEADERS64 * nt = (const void *)(base + dos->e_lfanew);
    IMAGE_DATA_DIRECTORY directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const IMAGE_EXPORT_DIRECTORY * exports = (const void *)(base + directory.VirtualAddress);
    const DWORD * names = (const void *)(base + exports->AddressOfNames);
    const DWORD * functions = (const void *)(base + exports->AddressOfFunctions);
    const WORD * ordinals = (const void *)(base + exports->AddressOfNameOrdinals);
    ordinary = wow64_x86_alloc((uint64_t)exports->NumberOfNames * sizeof(*ordinary));
    for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
        const char * name = (const char *)(base + names[i]);
        if (!((name[0] == 'N' && name[1] == 't') || (name[0] == 'Z' && name[1] == 'w'))) continue;
        DWORD rva = functions[ordinals[i]];
        if (!rva || rva - directory.VirtualAddress < directory.Size) continue;
        ordinary[ordinary_count++] = (api_export_t){
            .name = name,
            .ordinal = exports->Base + ordinals[i],
            .rva = rva,
            .target = (uintptr_t)(base + rva),
            .signature = signature_find(name),
        };
    }
    native_sort(ordinary, ordinary_count, sizeof(*ordinary), export_order);
    size_t unique = 0;
    for (size_t i = 0; i < ordinary_count; ++i) {
        if (!unique || ordinary[unique - 1].target != ordinary[i].target) ordinary[unique++] = ordinary[i];
    }
    ordinary_count = unique;
}

static const api_export_t * ordinary_find(gaddr_t address)
{
    size_t begin = 0, end = ordinary_count;
    while (begin < end) {
        size_t middle = begin + (end - begin) / 2;
        if (ordinary[middle].target < address) begin = middle + 1;
        else end = middle;
    }
    return begin < ordinary_count && ordinary[begin].target == address ? &ordinary[begin] : NULL;
}

static const char * function_name(gaddr_t address)
{
    const api_export_t * function = ordinary_find(address);
    return function ? function->name : NULL;
}

static wchar_t * ansi_to_wide(const char * text, uint64_t count, uint64_t * length)
{
    ULONG size = 0;
    NTSTATUS status = native_ansi_size(&size, text, (ULONG)count);
    if (status < 0) wow64_x86_failure("RtlMultiByteToUnicodeSize", status);
    wchar_t * wide = wow64_x86_alloc(size);
    status = native_ansi_convert(wide, size, &size, text, (ULONG)count);
    if (status < 0) wow64_x86_failure("RtlMultiByteToUnicodeN", status);
    *length = size / sizeof(*wide);
    return wide;
}

static void value_fetch(const abi_source_t * cpu, const api_abi_location_t * location,
    uint64_t size, uint8_t * frame)
{
    memset(frame, 0, (size_t)size);
    for (unsigned i = 0; i < location->count; ++i) {
        const api_abi_piece_t * piece = &location->pieces[i];
        uint8_t * output = frame + piece->value_offset;
        switch (piece->space) {
        case API_ABI_GPR: {
            const uint8_t * value = (const uint8_t *)&cpu->gpr[piece->index];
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
            wow64_x86_failure("AMD64 API signature x87 location", (NTSTATUS)0xc000007bu);
        case API_ABI_STACK:
            memcpy(output, (const void *)(uintptr_t)(cpu->gpr[4] + 0x28 + piece->source_offset),
                (size_t)piece->size);
            break;
        }
    }
}

#define common_alloc wow64_x86_alloc
#define common_free wow64_x86_free
#define strlen native_strlen
#define strcmp native_strcmp
#define snprintf native_snprintf
#include "../api/call_format.h"
#undef snprintf
#undef strcmp
#undef strlen
#undef common_free
#undef common_alloc

void wow64_native_api_capture(const runtime_cpu_state_t * cpu, wow64_call_observation_t * observation)
{
    const api_export_t * function = ordinary_find(cpu->pc);
    if (!function) return;
    gaddr_t return_pc = 0;
    memcpy(&return_pc, (const void *)(uintptr_t)cpu->gpr[4], sizeof(return_pc));
    const api_signature_t * signature = function->signature;
    gaddr_t result_address = 0;
    if (signature && signature->ret.type && signature->ret.location->mode == API_ABI_INDIRECT)
        value_fetch(cpu, signature->ret.location, sizeof(result_address), (uint8_t *)&result_address);
    size_t length = native_strlen(function->name) + 1;
    char * name = wow64_x86_alloc(length);
    memcpy(name, function->name, length);
    *observation = (wow64_call_observation_t){
        .name = (gaddr_t)(uintptr_t)name,
        .signature = (gaddr_t)(uintptr_t)signature,
        .arguments = (gaddr_t)(uintptr_t)(signature ? call_capture_arguments(cpu, signature) : NULL),
        .return_pc = return_pc,
        .result_address = result_address,
    };
}

char * wow64_native_api_format(const runtime_cpu_state_t * cpu, gaddr_t signature,
    const uint8_t * arguments, gaddr_t result_address)
{
    return format_call((const api_signature_t *)(uintptr_t)signature, arguments, result_address, cpu);
}
