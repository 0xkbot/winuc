#ifndef WINUC_API_REGISTRATION_H
#define WINUC_API_REGISTRATION_H
#include "api.h"

#if defined(WINUC_WOW64_NATIVE)
#pragma section("w64api$a", read)
#pragma section("w64api$m", read)
#pragma section("w64api$z", read)
#pragma section("w64sys$a", read)
#pragma section("w64sys$m", read)
#pragma section("w64sys$z", read)
#define API_EXPORT_REGISTRATION_SECTION "w64api$m"
#define API_SYSCALL_REGISTRATION_SECTION "w64sys$m"
#else
#pragma section("ucapi$a", read)
#pragma section("ucapi$m", read)
#pragma section("ucapi$z", read)
#pragma section("ucsys$a", read)
#pragma section("ucsys$m", read)
#pragma section("ucsys$z", read)
#define API_EXPORT_REGISTRATION_SECTION "ucapi$m"
#define API_SYSCALL_REGISTRATION_SECTION "ucsys$m"
#endif

/* Handler translation units include generated sigdb_exports.h after registration.h. */
#if defined(_WIN64)
#define API_SIGNATURE(name) sigdb_x64_signature_##name
#else
#define API_SIGNATURE(name) sigdb_x86_signature_##name
#endif
#define API_EXPORT(name, hook) {#name, (uintptr_t)_Generic((hook), __typeof__(&name): (hook), int: (hook)), &API_SIGNATURE(name), NULL}
#define API_EXPORT_NO_SIGNATURE(name, hook) {#name, (uintptr_t)(hook), NULL, NULL}
#define API_SYSCALL(name, hook) {#name, (uintptr_t)(hook), &API_SIGNATURE(name), NULL}
#define API_EXPORT_MODULE(module, table) \
    __declspec(allocate(API_EXPORT_REGISTRATION_SECTION)) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
#define API_SYSCALL_MODULE(module, table) \
    __declspec(allocate(API_SYSCALL_REGISTRATION_SECTION)) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
/* A concrete NT instruction entry, expanded at compile time in its handler TU.
 * parameters is the exact business prototype; x86_slots counts machine words,
 * and x64_stack_slots counts the fixed stack arguments after R10/RDX/R8/R9.
 * Only the current instruction fact is read.  The ordinary return slot and all
 * ABI argument storage belong to this GUEST frame, not to an execution queue.
 * AMD64 takes the original SYSCALL continuation from RCX.
 * x86 reads the original continuation and gate from the runtime/Uc layout. */
#define HANDLER_ASM_STRING_INNER(value) #value
#define HANDLER_ASM_STRING(value) HANDLER_ASM_STRING_INNER(value)
#if defined(_WIN64)
/** @brief 生成直接系统调用按实际指令 ABI 进入普通 handler 主体的入口。
 * @param name 将发布到对应 syscall 登记项的入口符号。
 * @param body 以普通 NT 原型接收参数的 handler 主体。
 * @param parameters 入口与主体使用的固定 C 形参声明。
 * @param x86_slots x86 实际参数区占用的 4 字节字数。
 * @param x64_stack_slots AMD64 在前四个寄存器参数之后的栈参数数目。
 */
#define HANDLER_INSTRUCTION_ENTRY(name, body, parameters, x86_slots, x64_stack_slots) \
    static __attribute__((used, naked)) NTSTATUS NTAPI name parameters \
    { \
        __asm__ volatile( \
            "pushfq\n" \
            ".seh_proc " #name "_frame\n" #name "_frame:\n" \
            "pushq %%rbp\n.seh_pushreg %%rbp\n" \
            "movq %%rsp, %%rbp\n.seh_setframe %%rbp, 0\n.seh_endprologue\n" \
            "andq $-16, %%rsp\n" \
            "subq $((40 + 8 * " HANDLER_ASM_STRING(x64_stack_slots) " + 15) & -16), %%rsp\n" \
            "movq 8(%%rbp), %%rax\nmovq %%rax, -8(%%rbp)\n" \
            "movq %%rcx, 8(%%rbp)\n" \
            ".set .Lhandler_arg%=, 0\n" \
            ".rept " HANDLER_ASM_STRING(x64_stack_slots) "\n" \
            "movq (56 + 8 * .Lhandler_arg%=)(%%rbp), %%rax\n" \
            "movq %%rax, (32 + 8 * .Lhandler_arg%=)(%%rsp)\n" \
            ".set .Lhandler_arg%=, .Lhandler_arg%= + 1\n.endr\n" \
            "movq %%r10, %%rcx\ncld\n" \
            "call %c[target]\n" \
            "movq 8(%%rbp), %%rcx\nmovq -8(%%rbp), %%r11\n" \
            "leaq 0(%%rbp), %%rsp\npopq %%rbp\n.seh_endproc\n" \
            ".seh_proc " #name "_flags\n" #name "_flags:\n" \
            "pushq %%r11\n.seh_stackalloc 8\n.seh_endprologue\npopfq\n.seh_endproc\nret\n" \
            : : [target] "i"(body)); \
    }
#else
/** @brief 生成直接系统调用按实际指令 ABI 进入普通 handler 主体的入口。
 * @param name 将发布到对应 syscall 登记项的入口符号。
 * @param body 以普通 NT 原型接收参数的 handler 主体。
 * @param parameters 入口与主体使用的固定 C 形参声明。
 * @param x86_slots x86 实际参数区占用的 4 字节字数。
 * @param x64_stack_slots AMD64 在前四个寄存器参数之后的栈参数数目。
 */
#define HANDLER_INSTRUCTION_ENTRY(name, body, parameters, x86_slots, x64_stack_slots) \
    static __attribute__((used, naked)) NTSTATUS NTAPI name parameters \
    { \
        __asm__ volatile( \
            "pushfl\npushl %%ebp\nmovl %%esp, %%ebp\n" \
            "andl $-16, %%esp\n" \
            "subl $((4 * " HANDLER_ASM_STRING(x86_slots) " + 31) & -16), %%esp\n" \
            "movl %%edx, -4(%%ebp)\nmovl 4(%%ebp), %%eax\nmovl %%eax, -8(%%ebp)\ncld\ncall %c[tls]\n" \
            "movl %c[uc](%%eax), %%eax\n" \
            "movl %c[next](%%eax), %%ecx\nmovl %%ecx, 4(%%ebp)\n" \
            "cmpl $%c[sysenter], %c[gate](%%eax)\nmovl -4(%%ebp), %%eax\n" \
            "jne .Lhandler_area%=\naddl $8, %%eax\n.Lhandler_area%=:\n" \
            ".set .Lhandler_arg%=, 0\n" \
            ".rept " HANDLER_ASM_STRING(x86_slots) "\n" \
            "movl (4 * .Lhandler_arg%=)(%%eax), %%ecx\n" \
            "movl %%ecx, (4 * .Lhandler_arg%=)(%%esp)\n" \
            ".set .Lhandler_arg%=, .Lhandler_arg%= + 1\n.endr\n" \
            "call %c[target]\nmovl -8(%%ebp), %%ecx\nmovl %%ebp, %%esp\npopl %%ebp\npushl %%ecx\npopfl\nretl\n" \
            : : [tls] "i"(common_thread_tls), [target] "i"(body), \
                [uc] "i"(offsetof(runtime_host_tls_t, record.uc)), \
                [next] "i"(offsetof(uc_engine, win_exit.syscall.next_pc)), \
                [gate] "i"(offsetof(uc_engine, win_exit.syscall.gate)), \
                [sysenter] "i"(RUNTIME_GATE_SYSENTER)); \
    }
#endif

/* One theme list, expanded in each ABI that implements its NT handlers.
 * The generated original accessor borrows the ordinary binding in the
 * current handler frame. The syscall definition never provides that target. */
#define API_NT_SLOT(id, name, hook, parameters, x86_words, x64_stack_slots) API_NT_SLOT_##id,
#define API_NT_PROTOTYPE(id, name, hook, parameters, x86_words, x64_stack_slots) \
    static NTSTATUS NTAPI hook parameters;
#define API_NT_EXPORT(id, name, hook, parameters, x86_words, x64_stack_slots) \
    [API_NT_SLOT_##id] = API_EXPORT(name, hook),
/** @brief 生成通过普通导出绑定取得原 NT 函数指针的无参访问器。
 * @param id 静态普通导出表中的槽标识。
 * @param name SDK 导出名，用其原型确定函数指针类型。
 * @param hook handler 主体名，用作访问器符号前缀。
 * @param parameters 主题列表的 C 形参声明，本展开不消费。
 * @param x86_words 主题列表的 x86 栈参数字数，本展开不消费。
 * @param x64_stack_slots 主题列表的 AMD64 栈参数数目，本展开不消费。
 */
#define API_NT_ORIGINAL(id, name, hook, parameters, x86_words, x64_stack_slots) \
    static inline __typeof__(&name) hook##_original(void) \
    { \
        return (__typeof__(&name))api_nt_exports[API_NT_SLOT_##id].function->target; \
    }
/** @brief 根据主题列表生成同一 NT handler 的指令 ABI 入口。
 * @param id 普通定义槽标识，本展开不消费。
 * @param name NT 导出名，本展开以 hook 确定入口符号。
 * @param hook 普通 handler 主体及指令入口符号前缀。
 * @param parameters handler 固定形参声明。
 * @param x86_words x86 栈参数占用的 4 字节字数。
 * @param x64_stack_slots AMD64 第五个及之后的栈参数数目。
 */
#define API_NT_GATE(id, name, hook, parameters, x86_words, x64_stack_slots) \
    HANDLER_INSTRUCTION_ENTRY(hook##_instruction, hook, parameters, x86_words, x64_stack_slots)
#define API_NT_SYSCALL(id, name, hook, parameters, x86_words, x64_stack_slots) \
    API_SYSCALL(name, hook##_instruction),

/** @brief 展开同一主题的普通导出、原函数访问器与系统调用入口。
 * @param list 携带各 NT 导出原型与两种指令 ABI 参数区信息的主题宏列表。
 */
#define API_NT_HANDLERS(list) \
    enum { list(API_NT_SLOT) API_NT_SLOT_COUNT }; \
    list(API_NT_PROTOTYPE) \
    static api_export_define_t api_nt_exports[API_NT_SLOT_COUNT] = { list(API_NT_EXPORT) }; \
    API_EXPORT_MODULE(L"ntdll.dll", api_nt_exports); \
    list(API_NT_ORIGINAL) \
    list(API_NT_GATE) \
    static api_export_define_t api_nt_syscalls[] = { list(API_NT_SYSCALL) }; \
    API_SYSCALL_MODULE(L"ntdll.dll", api_nt_syscalls)

#endif
