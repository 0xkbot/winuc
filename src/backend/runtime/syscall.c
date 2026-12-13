/* syscall：见 syscall.h 与 docs/syscall.md。 */
#include "syscall.h"

typedef struct syscall_entry {
    uint32_t number;      /* 当前ntdll存根的服务号。 */
    gaddr_t target;       /* 对应Nt直接导出，交dispatch选择HOOK及日志签名。 */
    uint32_t stack_bytes; /* x86 stdcall参数字节数；x64使用固定门帧，为0。 */
} syscall_entry_t;

/* syscall_init写一次，私有堆存储且按number升序；syscall_adapt经syscall_find只读查询。 */
static const syscall_entry_t *g_syscall_table;
static size_t g_syscall_count;

#define STATUS_INVALID_SYSTEM_SERVICE_VALUE 0xC000001Cu
#define EFLAGS_RF 0x10000u

void syscall_init(void)
{
    const BYTE *base = (const BYTE *)GetModuleHandleW(L"ntdll.dll");
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const IMAGE_EXPORT_DIRECTORY *e = (const IMAGE_EXPORT_DIRECTORY *)(base + dir->VirtualAddress);
    const DWORD *functions = (const DWORD *)(base + e->AddressOfFunctions);
    const DWORD *names = (const DWORD *)(base + e->AddressOfNames);
    const WORD *ordinals = (const WORD *)(base + e->AddressOfNameOrdinals);
    syscall_entry_t *table = common_alloc(e->NumberOfNames * sizeof(syscall_entry_t));
    size_t count = 0;
    for (DWORD i = 0; i < e->NumberOfNames; i++) {
        const char *name = (const char *)(base + names[i]);
        DWORD rva = functions[ordinals[i]];
        if (name[0] != 'N' || name[1] != 't' || strncmp(name, "Ntdll", 5) == 0 ||
            (rva >= dir->VirtualAddress && rva - dir->VirtualAddress < dir->Size))
            continue;
        const BYTE *p = base + rva;
        syscall_entry_t entry = {0, (gaddr_t)(uintptr_t)p, 0};
#if defined(_WIN64)
        /* mov r10, rcx; mov eax, imm32 */
        if (p[0] != 0x4C || p[1] != 0x8B || p[2] != 0xD1 || p[3] != 0xB8)
            continue;
        memcpy(&entry.number, p + 4, 4);
#else
        /* mov eax, imm32; mov edx, imm32; call edx; ret imm16 | ret。WoW64 的 NtQueryInformationProcess 另为
         * mov eax, imm32; call $+5; pop edx; cmp byte [edx+14h], 4Bh; jne; call fs:[0C0h]; ret imm16（docs/syscall.md#服务号表）。 */
        static const BYTE variant[] = {0xE8, 0x00, 0x00, 0x00, 0x00, 0x5A, 0x80, 0x7A, 0x14, 0x4B,
                                       0x75, 0x0E, 0x64, 0xFF, 0x15, 0xC0, 0x00, 0x00, 0x00};
        const BYTE *ret = NULL;
        if (p[0] != 0xB8)
            continue;
        if (p[5] == 0xBA && p[10] == 0xFF && p[11] == 0xD2)
            ret = p + 12;
        else if (memcmp(p + 5, "\x64\xFF\x15\xC0\x00\x00\x00", 7) == 0)
            ret = p + 12; /* Wine 11 新 WoW64 NtQueryInformationProcess：call fs:[0xC0]。 */
        else if (memcmp(p + 5, variant, sizeof(variant)) == 0)
            ret = p + 5 + sizeof(variant);
        else
            continue;
        if (ret[0] == 0xC2) {
            uint16_t bytes = 0;
            memcpy(&bytes, ret + 1, 2);
            entry.stack_bytes = bytes;
        } else if (ret[0] != 0xC3) {
            continue;
        }
        memcpy(&entry.number, p + 1, 4);
#endif
        /* 插入排序：约 500 项，只在初始化执行一次。 */
        size_t k = count++;
        while (k > 0 && table[k - 1].number > entry.number) {
            table[k] = table[k - 1];
            k--;
        }
        table[k] = entry;
    }
    g_syscall_table = table;
    g_syscall_count = count;
}

static const syscall_entry_t *syscall_find(uint32_t number)
{
    size_t low = 0, high = g_syscall_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (g_syscall_table[middle].number == number)
            return &g_syscall_table[middle];
        if (g_syscall_table[middle].number < number)
            low = middle + 1;
        else
            high = middle;
    }
    return NULL;
}

#if defined(_WIN64)
/* x64 门帧（docs/syscall.md#syscall）：以门返回桩入口 SP 为 S，K = 0x90。 */
#define GATE_K 0x90u
#define GATE_STACK_ARGS 13u

gaddr_t syscall_adapt(CONTEXT *context, gaddr_t continuation, runtime_syscall_gate_t gate)
{
    const syscall_entry_t *e = syscall_find((uint32_t)context->Rax);
    gaddr_t sp = (gaddr_t)context->Rsp;
    /* S 16 字节对齐，使 HOOK / NT 目标入口 SP（S−8）符合函数入口约定；machine frame 位于 S+K … S+K+0x27，低于原 SP。 */
    gaddr_t s = (sp - GATE_K - 0x28) & ~(gaddr_t)15;
    uint64_t frame[1 + GATE_K / 8 + 5];
    memset(frame, 0, sizeof(frame));
    frame[0] = (uint64_t)(uintptr_t)syscall_gate_return;          /* S−8：返回地址 */
    common_copy_required(&frame[1 + 4], (const void *)(uintptr_t)(sp + 0x28), GATE_STACK_ARGS * 8); /* S+0x20 起栈参数 */
    uint64_t *machine = &frame[1 + GATE_K / 8];
    machine[0] = continuation;
    machine[1] = context->SegCs;
    machine[2] = context->EFlags & ~(uint64_t)EFLAGS_RF;
    machine[3] = sp;
    machine[4] = context->SegSs;
    common_copy_required((void *)(uintptr_t)(s - 8), frame, sizeof(frame));
    /* x64 只有 SYSCALL 一种本平台的门（runtime_execute 已过滤），gate 不参与适配。 */
    if (e == NULL) {
        context->Rip = (DWORD64)(uintptr_t)syscall_gate_return;
        context->Rsp = (DWORD64)s;
        context->Rax = STATUS_INVALID_SYSTEM_SERVICE_VALUE;
        return 0;
    }
    context->Rsp = (DWORD64)(s - 8);
    context->Rcx = context->R10;
    return e->target;
}
#else
gaddr_t syscall_adapt(CONTEXT *context, gaddr_t continuation, runtime_syscall_gate_t gate)
{
    const syscall_entry_t *e = syscall_find((uint32_t)context->Eax);
    gaddr_t f = (gaddr_t)context->Esp - 8;
    gaddr_t source = 0;
    switch (gate) {
    case RUNTIME_GATE_SYSENTER:
        source = (gaddr_t)context->Edx + 8;
        break;
    case RUNTIME_GATE_INT2E:
        source = (gaddr_t)context->Edx;
        break;
    case RUNTIME_GATE_SYSCALL:
        __builtin_unreachable(); /* runtime_execute 只把本平台的门交给 call_prepare_syscall（docs/syscall.md#门种类） */
    }
    uint32_t tail[2] = {(uint32_t)(context->EFlags & ~(DWORD)EFLAGS_RF), (uint32_t)continuation};
    common_copy_required((void *)(uintptr_t)f, tail, sizeof(tail));
    if (e == NULL) {
        context->Eip = (DWORD)(uintptr_t)syscall_gate_return;
        context->Esp = (DWORD)f;
        context->Eax = STATUS_INVALID_SYSTEM_SERVICE_VALUE;
        return 0;
    }
    /* F−N−4：返回地址；F−N … F−1：自参数源复制的 N 字节 stdcall 参数。 */
    size_t n = e->stack_bytes;
    uint8_t *call = common_alloc(4 + n + 1);
    uint32_t return_address = (uint32_t)(uintptr_t)syscall_gate_return;
    memcpy(call, &return_address, 4);
    if (n != 0)
        common_copy_required(call + 4, (const void *)(uintptr_t)source, n);
    common_copy_required((void *)(uintptr_t)(f - n - 4), call, 4 + n);
    common_free(call);
    context->Esp = (DWORD)(f - n - 4);
    return e->target;
}
#endif
