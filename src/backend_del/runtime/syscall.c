/* syscall：两种真实 ntdll 的服务表与实际 guest ABI 门帧。见 docs/design/runtime/syscall.md。 */
#include "syscall.h"
#include "runtime_int.h"
#include "backend/dispatch/api.h"

typedef struct syscall_entry {
    uint32_t number;
    const api_binding_t *binding;
} syscall_entry_t;
typedef struct syscall_table {
    const syscall_entry_t *entries;
    size_t count;
} syscall_table_t;
/* 初始化写入一次；各 ABI 只读取自身表，真实 ntdll 的装载寿命覆盖进程。 */
static syscall_table_t syscall_tables[2];
#define EFLAGS_RF 0x10000u
#define GATE_HANDLER_K 0x30u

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
        BYTE bytes[8] = {0};
        syscall_read(bytes, base + rva, code64 ? 8 : 5);
        syscall_entry_t entry = {.binding = api_match(base + rva)};
        if (code64) {
            if (memcmp(bytes, "\x4c\x8b\xd1\xb8", 4) != 0)
                continue;
            memcpy(&entry.number, bytes + 4, 4);
        } else {
            if (bytes[0] != 0xB8)
                continue;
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

/* 只有HOST所属实例修改链。指令字节同时作为复用键，不另存一份恢复常量。
 * x86控制字借EBP跨真实WoW64门保留，不放在APC会复用的旧栈区。 */
typedef struct syscall_code {
    struct syscall_code *next;
    BYTE bytes[48];
} syscall_code_t;

static gaddr_t syscall_code_install(runtime_instance_t *owner, const BYTE *bytes, size_t size, size_t entry_offset)
{
    syscall_code_t *head = (syscall_code_t *)(uintptr_t)(uint64_t)owner->syscall_code;
    for (syscall_code_t *item = head; item != NULL; item = item->next)
        if (memcmp(item->bytes, bytes, size) == 0) {
            return (uintptr_t)(item->bytes + entry_offset);
        }
    syscall_code_t *item = VirtualAlloc(NULL, sizeof(*item), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (item == NULL)
        common_failure_fatal(&(common_failure_t){.operation = "VirtualAlloc", .status = GetLastError(),
            .reason = "syscall_code"});
    item->next = head;
    memcpy(item->bytes, bytes, size);
    DWORD previous = 0;
    if (!VirtualProtect(item, sizeof(*item), PAGE_EXECUTE_READ, &previous))
        common_failure_fatal(&(common_failure_t){.operation = "VirtualProtect", .status = GetLastError(),
            .reason = "syscall_code"});
    if (!FlushInstructionCache(GetCurrentProcess(), item->bytes, size))
        common_failure_fatal(&(common_failure_t){.operation = "FlushInstructionCache", .status = GetLastError(),
            .reason = "syscall_code"});
    owner->syscall_code = item;
    return (uintptr_t)(item->bytes + entry_offset);
}

static gaddr_t syscall_direct_code(runtime_instance_t *owner, const runtime_cpu_state_t *context,
    gaddr_t continuation, gaddr_t arguments)
{
    bool code64 = (context->segment[1].flags & (1u << 21)) != 0;
    size_t entry_offset = code64 && g_platform_wine ? 4 : 0;
    BYTE bytes[48] = {0};
    BYTE *code = bytes;
    if (code64) {
        if (g_platform_wine) {
            /* 固定Wine分派器将call返回PC减11：+4门返回+0，再跳向+11续行。 */
            static const BYTE gate[] = {0xeb,0x09,0x90,0x90,0xff,0x14,0x25,0x00,0x10,0xfe,0x7f};
            memcpy(code, gate, sizeof(gate));
            code += sizeof(gate);
        } else {
            *code++ = 0x0f; *code++ = 0x05;
        }
        *code++ = 0x48; *code++ = 0xb9; /* mov rcx,guest continuation */
        memcpy(code, &continuation, sizeof(continuation)); code += sizeof(continuation);
    } else {
        uint32_t slot = (uint32_t)(arguments - 8);
        uint32_t stack = (uint32_t)(arguments - 4);
        uint32_t flags = (uint32_t)context->eflags & ~EFLAGS_RF;
        uint32_t original_bp = (uint32_t)context->gpr[5];
        uint32_t original_sp = (uint32_t)context->gpr[4];
        *code++ = 0x8b; *code++ = 0x2d; /* mov ebp,[arguments-8] */
        memcpy(code, &slot, sizeof(slot)); code += sizeof(slot);
        *code++ = 0xbc; /* mov esp,arguments-4 */
        memcpy(code, &stack, sizeof(stack)); code += sizeof(stack);
        static const BYTE gate[] = {0x64,0xff,0x15,0xc0,0,0,0}; /* call fs:[C0] */
        memcpy(code, gate, sizeof(gate)); code += sizeof(gate);
        *code++ = 0x68; /* push original flags; popfd */
        memcpy(code, &flags, sizeof(flags)); code += sizeof(flags);
        *code++ = 0x9d;
        *code++ = 0x89; *code++ = 0x2d; /* mov [arguments-8],ebp */
        memcpy(code, &slot, sizeof(slot)); code += sizeof(slot);
        *code++ = 0xbd; /* mov ebp,original_bp */
        memcpy(code, &original_bp, sizeof(original_bp)); code += sizeof(original_bp);
        *code++ = 0xbc; /* mov esp,original_sp */
        memcpy(code, &original_sp, sizeof(original_sp)); code += sizeof(original_sp);
        *code++ = 0xb9; /* mov ecx,guest continuation */
        uint32_t next = (uint32_t)continuation;
        memcpy(code, &next, sizeof(next)); code += sizeof(next);
    }
    *code++ = 0xff; *code++ = 0xe1; /* jmp rcx/ecx，恢复后的原栈不再写入。 */
    size_t size = (size_t)(code - bytes);
    return syscall_code_install(owner, bytes, size, entry_offset);
}

gaddr_t syscall_instruction(runtime_instance_t *owner, const runtime_cpu_state_t *context,
    gaddr_t continuation, runtime_syscall_gate_t gate)
{
    BYTE bytes[24] = {0};
    BYTE *code = bytes;
    switch (gate) {
    case RUNTIME_GATE_SYSCALL: *code++ = 0x0f; *code++ = 0x05; break;
    case RUNTIME_GATE_SYSENTER: *code++ = 0x0f; *code++ = 0x34; break;
    case RUNTIME_GATE_INT2E: *code++ = 0xcd; *code++ = 0x2e; break;
    }
    bool code64 = (context->segment[1].flags & (1u << 21)) != 0;
    if (code64) {
        /* JMP [RIP] continues without inventing a register result for SYSENTER. */
        static const BYTE jump[] = {0xff, 0x25, 0, 0, 0, 0};
        memcpy(code, jump, sizeof(jump)); code += sizeof(jump);
        memcpy(code, &continuation, sizeof(continuation)); code += sizeof(continuation);
    } else {
        /* SYSCALL's architectural continuation register names the guest PC. */
        *code++ = 0xb9;
        uint32_t next = (uint32_t)continuation;
        memcpy(code, &next, sizeof(next)); code += sizeof(next);
        *code++ = 0xff; *code++ = 0xe1;
    }
    return syscall_code_install(owner, bytes, (size_t)(code - bytes), 0);
}

void syscall_close(runtime_instance_t *owner)
{
    syscall_code_t *item = (syscall_code_t *)(uintptr_t)(uint64_t)owner->syscall_code;
    while (item != NULL) {
        syscall_code_t *next = item->next;
        if (!VirtualFree(item, 0, MEM_RELEASE))
            common_failure_fatal(&(common_failure_t){.operation = "VirtualFree", .status = GetLastError(),
                .reason = "syscall_code"});
        item = next;
    }
}

#if !defined(_WIN64)
void context_native_syscall_handler_return(void);
#endif

static gaddr_t syscall_return_address(bool code64)
{
#if !defined(_WIN64)
    if (code64)
        return (uintptr_t)context_native_syscall_handler_return;
#else
    (void)code64;
#endif
    return (uintptr_t)syscall_handler_return;
}

const api_binding_t *syscall_prepare(runtime_instance_t *owner, runtime_cpu_state_t *context, gaddr_t continuation,
                                     runtime_syscall_gate_t gate, gaddr_t *arguments)
{
    bool code64 = (context->segment[1].flags & (1u << 21)) != 0;
    if (code64) {
        *arguments = context->gpr[4] + 0x28;
    } else {
        switch (gate) {
        case RUNTIME_GATE_SYSENTER: *arguments = (uint32_t)(context->gpr[2] + 8); break;
        case RUNTIME_GATE_INT2E: *arguments = (uint32_t)context->gpr[2]; break;
        case RUNTIME_GATE_SYSCALL: __builtin_unreachable();
        }
    }
    const syscall_entry_t *entry = syscall_find((uint32_t)context->gpr[0], code64);
    const api_binding_t *binding = entry != NULL ? entry->binding : NULL;
    bool handler = entry != NULL && binding->syscall_hook != 0;
    if (!handler) {
        context->pc = syscall_direct_code(owner, context, continuation, *arguments);
        return binding;
    }
    gaddr_t return_address = syscall_return_address(code64);
    if (code64) {
        gaddr_t sp = context->gpr[4];
        size_t k = GATE_HANDLER_K;
        gaddr_t s = (sp - k - 0x28) & ~(gaddr_t)15;
        size_t count = 1 + k / 8 + 5;
        uint64_t *frame = __builtin_alloca(count * sizeof(*frame));
        memset(frame, 0, count * sizeof(*frame));
        frame[0] = return_address;
        frame[5] = *arguments;
        uint64_t *machine = &frame[1 + k / 8];
        machine[0] = continuation;
        machine[1] = context->segment[1].selector;
        machine[2] = context->eflags & ~(uint64_t)EFLAGS_RF;
        machine[3] = sp;
        machine[4] = context->segment[2].selector;
        common_copy_to_guest_required(s - 8, frame, count * sizeof(*frame));
        context->gpr[4] = s - 8;
        context->gpr[1] = context->gpr[10];
    } else {
        gaddr_t f = (uint32_t)(context->gpr[4] - 8);
        uint32_t tail[2] = {context->eflags & ~EFLAGS_RF, (uint32_t)continuation};
        common_copy_to_guest_required(f, tail, sizeof(tail));
        uint32_t call[] = {(uint32_t)return_address, (uint32_t)*arguments};
        context->gpr[4] = (uint32_t)(f - sizeof(call));
        common_copy_to_guest_required(context->gpr[4], call, sizeof(call));
    }
    context->pc = binding->syscall_hook;
    return binding;
}
