#ifndef WINUC_API_H
#define WINUC_API_H
#include "backend/common/common.h"
typedef struct api_signature api_signature_t;

/* 一条导出函数项：按 Windows DLL 导出表在模块装载时建立，一个实际函数一项。
 * 普通项按 EAT 建立；系统调用项复用同一布局，按实际 ABI 和服务号建立另一查找空间。
 * 两类项分别引用同原型入口和门参数入口，共用实际 handler 主体及生成签名。
 * 普通同址别名共用实际函数项，系统调用同号别名共用服务号项；不覆盖普通项的真实地址。 */
typedef struct api_export {
    const char * name;       /* 普通项借用模块名称区，ordinal-only 为 NULL；syscall 项借用静态定义名称，NULL 表示空槽。 */
    uint32_t ordinal;                /* 普通导出序号；syscall 项置 0，不消费。 */
    uint32_t rva;                    /* 普通导出 RVA，forwarder 保留字符串 RVA；syscall 项置 0，不消费。 */
    uintptr_t target;                  /* 本模式的键：普通项为真实地址，未解析为 0；syscall 项为实际 uint32_t 服务号扩展值，0 号有效。 */
    uintptr_t hook;                   /* 普通项为同原型入口，syscall 项为 SYSCALL_HANDLER 入口；0 沿本模式原目标执行。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名借用；有名称而无签名时只打印名称。 */
} api_export_t;
/* 静态 handler 定义：按导出函数名匹配 handler 与签名，编译期由宏写入所属 DLL 的静态表；
 * 名称、hook、signature 与 function 使用承载 ABI 的原生指针/地址槽；PE32 为4字节。
 * 普通与 syscall 定义分别放所属 ABI 的两类注册节；模式由登记类别确定，不增加模式字段。
 * 装载时按 DLL 名和导出名匹配，function 指向本模式的 api_export_t，实际卸载时清零。
 * 原函数调用从普通定义的 function->target 取得地址，不把 syscall 定义中的服务号当作地址。
 * 不按 ordinal 匹配；本模式 hook 非 0 或 signature 非 NULL 才有实际干预或签名消费者。 */
typedef struct api_export_define {
    const char * name;       /* 该 DLL 的导出函数名（ASCII）。 */
    uintptr_t hook;                   /* 本模式入口：同原型 handler 或已有 syscall 参数入口。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名对象；显式无签名登记为 NULL。 */
    struct api_export * function; /* 装载匹配后指向本模式函数项；卸载清零，不取得原系统映像所有权。 */
} api_export_define_t;
/* 两类登记均使用本布局；API_EXPORT_MODULE / API_SYSCALL_MODULE 选择所属 ABI 的注册节。 */
typedef struct api_export_module {
    const wchar_t * name;    /* DLL 名，L"kernel32.dll"（UTF-16）。 */
    api_export_define_t * exports; /* 该 DLL 的导出 handler 定义。 */
    uint64_t count;
} api_export_module_t;

/* 任意线程，内部共享叶锁；结果只借用至所属模块实际卸载。
 * 调用方维持模块使用与卸载同步；不执行目标、不读取映像。 */
const api_export_t * api_match(gaddr_t target);
/* 同一借用约束；号码为完整 EAX，0 号有效，未覆盖返回 NULL；非 VEH。 */
const api_export_t * api_match_syscall(uint32_t number);
/* HOST 初始化、guest 执行前、无项目锁、非 VEH。实际系统或资源失败沿 common。 */
void api_init(void);
/* 初始化遍历或系统同步装载通知；只在调用内借用系统映像信息。
 * 锁外构造、叶锁内发布；不取得模块引用，实际资源失败沿 common。 */
void api_register_module(gaddr_t base, uint64_t size, const UNICODE_STRING * name);
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL, /* AMD64 SYSCALL 指令退出。 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER 指令退出，原参数区按 EDX 解释。 */
    RUNTIME_GATE_INT2E, /* x86 INT 2E 指令退出；与其它中断的 UC 路由分离。 */
} runtime_syscall_gate_t;
// 返回生成表的只读借用，进程期有效；未收录返回 NULL，call 对已识别的调用在实际返回时只打印保存的绑定名称。
// name 借用本次 NUL 结尾符号键；只查询本后端承载 ABI 的签名表。
// 生成表按 name 字节序排序，二分查找；无锁、不分配、不阻塞，任意线程可调用。定义在 runtime/api/api.c，表本身在生成源文件中。
// 静态 handler 的签名由登记宏直接引用生成对象，不经本查询。
const api_signature_t * sigdb_find(const char * name);
/* HOST initialization, before temporary COM references are released; no project lock.
 * methods is the handler-owned process-lifetime static template. api retains the
 * element addresses and owns the copied module names until process exit.
 * Module lookup/allocation may block; actual failure follows common. */
void api_methods_record(api_export_t * methods, uint64_t count);
char * call_format_wide(const wchar_t * text, uint64_t count);

#pragma section("ucapi$a", read)
#pragma section("ucapi$m", read)
#pragma section("ucapi$z", read)
#pragma section("ucsys$a", read)
#pragma section("ucsys$m", read)
#pragma section("ucsys$z", read)

/* Handler translation units include generated sigdb_exports.h after api.h. */
#if defined(_WIN64)
#define API_SIGNATURE(name) sigdb_x64_signature_##name
#else
#define API_SIGNATURE(name) sigdb_x86_signature_##name
#endif
#define API_EXPORT(name, hook) {#name, (uintptr_t)_Generic((hook), __typeof__(&name): (hook), int: (hook)), &API_SIGNATURE(name), NULL}
#define API_EXPORT_UNSIGNED(name, hook) {#name, (uintptr_t)(hook), NULL, NULL}
#define API_SYSCALL(name, hook) {#name, (uintptr_t)(hook), &API_SIGNATURE(name), NULL}
#define API_EXPORT_MODULE(module, table) \
    __declspec(allocate("ucapi$m")) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
#define API_SYSCALL_MODULE(module, table) \
    __declspec(allocate("ucsys$m")) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
#define SYSCALL_STACK_ARG(area, type, slot) \
    (*(type const *)((const BYTE *)(uintptr_t)(area) + (slot) * sizeof(uintptr_t)))

/* The adapter invokes the real handler with its ordinary prototype. These entry
 * values are scalar C arguments of the adapter, not an API parameter package. */
#if defined(_WIN64)
#define SYSCALL_HANDLER(name) \
    static __attribute__((used, noinline)) NTSTATUS name##_body(uintptr_t, uintptr_t, uintptr_t, uintptr_t); \
    extern const uint8_t name[]; \
    __asm__(".text\n.p2align 4\n.globl " #name "\n.seh_proc " #name "\n" #name ":\n\t" \
        "pushq %rbp\n.seh_pushreg %rbp\n\tmovq %rsp, %rbp\n.seh_setframe %rbp, 0\n.seh_endprologue\n\t" \
        "andq $-16, %rsp\n\tsubq $32, %rsp\n\tmovq %r10, %rcx\n\tcall " #name "_body\n\t" \
        "movq %rbp, %rsp\n\tpopq %rbp\n\tjmp context_syscall_exit_tail_x64\n.seh_endproc\n"); \
    static NTSTATUS name##_body(uintptr_t syscall_a0, uintptr_t syscall_a1, uintptr_t syscall_a2, uintptr_t syscall_a3)
#define SYSCALL_ARG(type, index) \
    ((type)(uintptr_t)((index) == 0 ? syscall_a0 : (index) == 1 ? syscall_a1 : \
        (index) == 2 ? syscall_a2 : (index) == 3 ? syscall_a3 : \
        ({ const runtime_host_tls_t * syscall_tls = common_thread_tls(); \
           const runtime_syscall_gate_stack_t * syscall_stack = &syscall_tls->syscall_gates; \
           SYSCALL_STACK_ARG(syscall_stack->frames[syscall_stack->count - 1].sp + 0x28, uintptr_t, (index) - 4); })))
#else
#define SYSCALL_HANDLER(name) \
    static __attribute__((used, noinline)) NTSTATUS name##_body(uintptr_t); \
    static __attribute__((naked)) NTSTATUS name(void) { \
        __asm__(".byte 0xe9\n\t.long 1f - . - 4\n\t.byte 0xe9\n\t.long 2f - . - 4\n\t" \
                "1:\n\tleal 8(%edx), %ecx\n\tpushl %ecx\n\tjmp 3f\n\t" \
                "2:\n\tpushl %edx\n\t3:\n\tcall _" #name "_body\n\t" \
                "addl $4, %esp\n\tjmp _context_syscall_exit_tail_x86"); \
    } \
    static NTSTATUS name##_body(uintptr_t syscall_area)
#define SYSCALL_ARG(type, index) SYSCALL_STACK_ARG(syscall_area, type, index)
#endif
#endif
