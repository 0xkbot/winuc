/* syscall：两种真实 ntdll 的服务表与实际 guest ABI 门帧。见 docs/design/syscall.md。 */
#include "syscall.h"
#include "backend/dispatch/api.h"

typedef struct syscall_entry {
    uint32_t number;
    const api_binding_t *binding;
    uint32_t stack_bytes;
} syscall_entry_t;
typedef struct syscall_table {
    const syscall_entry_t *entries;
    size_t count;
} syscall_table_t;
/* 初始化写入一次；各 ABI 只读取自身表，真实 ntdll 的装载寿命覆盖进程。 */
static syscall_table_t syscall_tables[2];
#define STATUS_INVALID_SYSTEM_SERVICE_VALUE 0xC000001Cu
#define EFLAGS_RF 0x10000u
#define GATE_FORWARD_K 0x90u
#define GATE_HANDLER_K 0x30u
#define GATE_STACK_ARGS 13u

static void syscall_read(void *destination, gaddr_t address, size_t size)
{
    common_copy_fault_t fault = {0};
    if (!common_copy_guest((uintptr_t)destination, address, size, &fault))
        common_failure_fatal(&(common_failure_t){.operation = "syscall_read", .status = (uint32_t)fault.status,
            .present = COMMON_FAILURE_ADDRESS | COMMON_FAILURE_SIZE,
            .address = fault.address, .size = size});
}

static void syscall_table_init(bool code64)
{
    gaddr_t base = common_ntdll(code64);
    LONG nt_offset = 0;
    IMAGE_DATA_DIRECTORY dir = {0};
    IMAGE_EXPORT_DIRECTORY exports = {0};
    syscall_read(&nt_offset, base + offsetof(IMAGE_DOS_HEADER, e_lfanew), sizeof(nt_offset));
    size_t offset = code64 ? offsetof(IMAGE_NT_HEADERS64, OptionalHeader.DataDirectory) :
                             offsetof(IMAGE_NT_HEADERS32, OptionalHeader.DataDirectory);
    syscall_read(&dir, base + (DWORD)nt_offset + offset, sizeof(dir));
    syscall_read(&exports, base + dir.VirtualAddress, sizeof(exports));
    syscall_entry_t *table = common_alloc(exports.NumberOfNames * sizeof(*table));
    size_t count = 0;
    for (DWORD i = 0; i < exports.NumberOfNames; i++) {
        DWORD name_rva = 0, rva = 0;
        WORD ordinal = 0;
        char prefix[6] = {0};
        syscall_read(&name_rva, base + exports.AddressOfNames + i * sizeof(DWORD), sizeof(name_rva));
        syscall_read(prefix, base + name_rva, sizeof(prefix));
        if (prefix[0] != 'N' || prefix[1] != 't' || strncmp(prefix, "Ntdll", 5) == 0)
            continue;
        syscall_read(&ordinal, base + exports.AddressOfNameOrdinals + i * sizeof(WORD), sizeof(ordinal));
        syscall_read(&rva, base + exports.AddressOfFunctions + ordinal * sizeof(DWORD), sizeof(rva));
        if (rva >= dir.VirtualAddress && rva - dir.VirtualAddress < dir.Size)
            continue;
        BYTE bytes[32] = {0};
        syscall_read(bytes, base + rva, sizeof(bytes));
        syscall_entry_t entry = {.binding = api_match(base + rva)};
        if (code64) {
            if (memcmp(bytes, "\x4c\x8b\xd1\xb8", 4) != 0)
                continue;
            memcpy(&entry.number, bytes + 4, 4);
        } else {
            static const BYTE variant[] = {0xE8, 0, 0, 0, 0, 0x5A, 0x80, 0x7A, 0x14, 0x4B,
                0x75, 0x0E, 0x64, 0xFF, 0x15, 0xC0, 0, 0, 0};
            const BYTE *ret = NULL;
            if (bytes[0] != 0xB8)
                continue;
            if (bytes[5] == 0xBA && bytes[10] == 0xFF && bytes[11] == 0xD2)
                ret = bytes + 12;
            else if (memcmp(bytes + 5, "\x64\xff\x15\xc0\0\0\0", 7) == 0)
                ret = bytes + 12;
            else if (memcmp(bytes + 5, variant, sizeof(variant)) == 0)
                ret = bytes + 5 + sizeof(variant);
            else
                continue;
            if (ret[0] == 0xC2) {
                uint16_t stack_bytes = 0;
                memcpy(&stack_bytes, ret + 1, 2);
                entry.stack_bytes = stack_bytes;
            } else if (ret[0] != 0xC3) {
                continue;
            }
            memcpy(&entry.number, bytes + 1, 4);
        }
        size_t k = count++;
        while (k > 0 && table[k - 1].number > entry.number) {
            table[k] = table[k - 1];
            k--;
        }
        table[k] = entry;
    }
    syscall_tables[code64] = (syscall_table_t){table, count};
}

void syscall_init(void)
{
#if !defined(_WIN64)
    syscall_table_init(false);
#endif
    syscall_table_init(true);
}

static const syscall_entry_t *syscall_find(uint32_t number, bool code64)
{
    const syscall_table_t *table = &syscall_tables[code64];
    size_t low = 0, high = table->count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (table->entries[middle].number == number)
            return &table->entries[middle];
        if (table->entries[middle].number < number)
            low = middle + 1;
        else
            high = middle;
    }
    return NULL;
}

#if !defined(_WIN64)
void context_native_syscall_return(void);
void context_native_syscall_handler_return(void);
#endif

static gaddr_t syscall_return_address(bool code64, bool handler)
{
#if !defined(_WIN64)
    if (code64)
        return handler ? (uintptr_t)context_native_syscall_handler_return :
                         (uintptr_t)context_native_syscall_return;
    return (uintptr_t)syscall_gate_return;
#else
    (void)code64;
    return handler ? (uintptr_t)syscall_handler_return : (uintptr_t)syscall_gate_return;
#endif
}

const api_binding_t *syscall_prepare(runtime_cpu_state_t *context, gaddr_t continuation,
                                     runtime_syscall_gate_t gate, gaddr_t *arguments)
{
    bool code64 = (context->segment[1].flags & (1u << 21)) != 0;
    const syscall_entry_t *entry = syscall_find((uint32_t)context->gpr[0], code64);
    const api_binding_t *binding = entry != NULL ? entry->binding : NULL;
    bool handler = entry == NULL || binding->syscall_hook != 0;
    gaddr_t return_address = syscall_return_address(code64, handler);
    if (code64) {
        gaddr_t sp = context->gpr[4];
        *arguments = sp + 0x28;
        size_t k = handler ? GATE_HANDLER_K : GATE_FORWARD_K;
        gaddr_t s = (sp - k - 0x28) & ~(gaddr_t)15;
        size_t count = 1 + k / 8 + 5;
        uint64_t *frame = __builtin_alloca(count * sizeof(*frame));
        memset(frame, 0, count * sizeof(*frame));
        frame[0] = return_address;
        if (entry != NULL) {
            if (handler)
                frame[5] = *arguments;
            else
                syscall_read(&frame[5], *arguments, GATE_STACK_ARGS * 8);
        }
        uint64_t *machine = &frame[1 + k / 8];
        machine[0] = continuation;
        machine[1] = context->segment[1].selector;
        machine[2] = context->eflags & ~(uint64_t)EFLAGS_RF;
        machine[3] = sp;
        machine[4] = context->segment[2].selector;
        common_copy_to_guest_required(s - 8, frame, count * sizeof(*frame));
        if (entry == NULL) {
            context->pc = return_address;
            context->gpr[4] = s;
            context->gpr[0] = STATUS_INVALID_SYSTEM_SERVICE_VALUE;
            return NULL;
        }
        context->gpr[4] = s - 8;
        context->gpr[1] = context->gpr[10];
    } else {
        gaddr_t f = (uint32_t)(context->gpr[4] - 8);
        switch (gate) {
        case RUNTIME_GATE_SYSENTER: *arguments = (uint32_t)(context->gpr[2] + 8); break;
        case RUNTIME_GATE_INT2E: *arguments = (uint32_t)context->gpr[2]; break;
        case RUNTIME_GATE_SYSCALL: __builtin_unreachable();
        }
        uint32_t tail[2] = {context->eflags & ~EFLAGS_RF, (uint32_t)continuation};
        common_copy_to_guest_required(f, tail, sizeof(tail));
        if (entry == NULL) {
            context->pc = return_address;
            context->gpr[4] = f;
            context->gpr[0] = STATUS_INVALID_SYSTEM_SERVICE_VALUE;
            return NULL;
        }
        size_t n = handler ? sizeof(uint32_t) : entry->stack_bytes;
        BYTE *call = __builtin_alloca(4 + n);
        uint32_t return32 = (uint32_t)return_address;
        memcpy(call, &return32, 4);
        if (handler) {
            uint32_t args = (uint32_t)*arguments;
            memcpy(call + 4, &args, sizeof(args));
        } else if (n != 0) {
            syscall_read(call + 4, *arguments, n);
        }
        context->gpr[4] = (uint32_t)(f - n - 4);
        common_copy_to_guest_required(context->gpr[4], call, 4 + n);
    }
    context->pc = handler ? binding->syscall_hook :
        atomic_load_explicit(&binding->target, memory_order_acquire);
    return binding;
}
