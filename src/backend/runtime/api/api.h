#ifndef WINUC_API_H
#define WINUC_API_H
#include "backend/common/common.h"
#include "../context/context.h"
typedef struct api_signature api_signature_t;

/* 一条导出函数项：按 Windows DLL 导出表在模块装载时建立，一个实际函数一项。
 * 普通项按 EAT 建立；系统调用项复用同一布局，按实际 ABI 和服务号建立另一查找空间。
 * 两类项引用同一 API handler 的实际 ABI 入口及生成签名；指令 ABI 衔接由 handler 自身处理。
 * 普通同址别名共用实际函数项，系统调用同号别名共用服务号项；不覆盖普通项的真实地址。 */
typedef struct api_export {
    const char * name;       /* 普通项借用模块名称区，ordinal-only 为 NULL；syscall 项借用静态定义名称，NULL 表示空槽。 */
    uint32_t ordinal;                /* 普通导出序号；syscall 项置 0，不消费。 */
    uint32_t rva;                    /* 普通导出 RVA，forwarder 保留字符串 RVA；syscall 项置 0，不消费。 */
    uintptr_t target;                  /* 本模式的键：普通项为真实地址，未解析为 0；syscall 项为实际 uint32_t 服务号扩展值，0 号有效。 */
    uintptr_t hook;                   /* 同一 API handler 的实际 ABI 入口；0 沿本模式原目标执行。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名借用；有名称而无签名时只打印名称。 */
} api_export_t;
/* 静态 handler 定义：按导出函数名匹配 handler 与签名，编译期由宏写入所属 DLL 的静态表；
 * 名称、hook、signature 与 function 使用承载 ABI 的原生指针/地址槽；PE32 为4字节。
 * 普通与 syscall 定义分别放所属 ABI 的两类注册节；模式由登记类别确定，不增加模式字段。
 * 普通定义装载时匹配实际目标，function 随来源及目标的装卸更新；syscall 定义不回填。
 * 原函数调用从普通定义的 function->target 取得地址，不把 syscall 定义中的服务号当作地址。
 * 不按 ordinal 匹配；本模式 hook 非 0 或 signature 非 NULL 才有实际干预或签名消费者。 */
typedef struct api_export_define {
    const char * name;       /* 该 DLL 的导出函数名（ASCII）。 */
    uintptr_t hook;                   /* 同一 API handler 的实际 ABI 入口地址。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名对象；显式无签名登记为 NULL。 */
    struct api_export * function; /* 普通定义借用实际函数项；syscall 定义保持 NULL。 */
} api_export_define_t;
/* 两类登记均使用本布局；API_EXPORT_MODULE / API_SYSCALL_MODULE 选择所属 ABI 的注册节。 */
typedef struct api_export_module {
    const wchar_t * name;    /* DLL 名，L"kernel32.dll"（UTF-16）。 */
    api_export_define_t * exports; /* 该 DLL 的导出 handler 定义。 */
    uint64_t count;
} api_export_module_t;

/* 以下签名图由生成器唯一写入，运行期 api/call 只读借用至进程结束；
 * 枚举描述 SDK 内容与 ABI 观察方式，不驱动原 API 执行，不保存 guest 对象。 */
typedef enum api_value_kind {
    API_VALUE_UNKNOWN,             // 无可展开内容类别，格式化使用已知布局信息
    API_VALUE_SIGNED,              // 按声明宽度解释有符号值
    API_VALUE_UNSIGNED,            // 按声明宽度解释无符号值/句柄
    API_VALUE_STATUS,               // SDK 声明为 NTSTATUS / HRESULT 的值，打印为 32 位十六进制状态码
    API_VALUE_FLOAT,               // 已解码的声明浮点值
    API_VALUE_POINTER,             // element 描述指针目标类型
    API_VALUE_FUNCTION_POINTER,    // 显示地址及可识别名称，不执行目标
    API_VALUE_SOCKADDR_POINTER,    // 用本次实参提供的字节长度展开 Windows 套接字地址
    API_VALUE_BYTES_POINTER,       // 用本次实参提供的字节长度显示二进制数据
    API_VALUE_ANSI,                // ANSI 字符串指针或字节字符元素
    API_VALUE_UTF16,               // UTF-16 指针或双字节字符元素
    API_VALUE_ANSI_STRING,         // SDK 计数字节字符串成员布局
    API_VALUE_UNICODE_STRING,      // SDK 计数 UTF-16 字符串成员布局
    API_VALUE_HOSTENT,             // 按 SDK 布局显示名称数组及定长网络地址数组
    API_VALUE_RECORD,             // fields 展开的结构体
    API_VALUE_UNION,              // 按 size 输出整个对象的原始字节，不遍历成员或解释指针
    API_VALUE_ARRAY               // count 个 element 组成的固定数组
} api_value_kind_t;
typedef struct api_value_type api_value_type_t;
typedef struct api_value_field {
    const char * name;      // SDK 成员名，打印为 成员=值；匿名成员为 NULL，匿名结构展开，匿名联合体只输出整体字节
    const api_value_type_t * type; // 借用同一生成图中的成员类型
    uint64_t bit_offset, bit_size;    // 目标 ABI 的实际成员布局，包含位域
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;          // 生成器按 SDK 声明分类，call 选择内容格式化分支
    uint64_t size;                   // 内容字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2
    const api_value_type_t * element; // 普通指针目标或数组元素；函数指针为 NULL，不解引用
    uint64_t count;                  // 结构成员数或固定数组长度；联合体等其余类别为 0
    const api_value_field_t * fields; // 结构体/计数字符串成员；联合体为 NULL，不借用 guest 对象
};
typedef enum api_abi_space {
    API_ABI_GPR,    // 本次已有逻辑 CPU 的整数寄存器
    API_ABI_VECTOR, // 本次已有 XMM/YMM 内容
    API_ABI_X87,    // 同一 Uc 的逻辑 ST 寄存器
    API_ABI_STACK,  // 本次原 ABI 栈参数区
} api_abi_space_t;
typedef struct api_abi_piece {
    api_abi_space_t space;           // 生成器给定的来源空间；call 据此读取当前片段
    unsigned index;                 // GPR 使用既定寄存器编号；向量沿 XMM/YMM 编号
    uint64_t source_offset;            // 寄存器内偏移或相对栈参数区锚点的偏移
    uint64_t value_offset, size;       // 在逻辑值中的目标偏移及贡献字节数
} api_abi_piece_t;
typedef enum api_abi_mode {
    API_ABI_DIRECT,   // pieces 组成逻辑值本身
    API_ABI_INDIRECT, // pieces 组成目标地址，再按 type 观察内容
} api_abi_mode_t;
typedef struct api_abi_location {
    api_abi_mode_t mode;             // 生成期 ABI 降低结果，运行时选择直接值/间接地址
    unsigned count;                 // 生成的有效片段数；读取仅访问这些片段
    const api_abi_piece_t * pieces; // 同一只读生成表持有 count 项，call 借用，不单独释放
} api_abi_location_t;
typedef struct api_value_spec {
    const api_value_type_t * type; // 生成图的内容类型；返回值为 NULL 时表达 void
    const api_abi_location_t * location; // 生成图的 ABI 位置；call 只在需要该值时消费
} api_value_spec_t;
typedef struct api_parameter {
    api_value_spec_t value;          // 生成器构造的形参类型及位置，入口实参采集和返回格式化共同消费
    int extent;                      // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
} api_parameter_t;
struct api_signature {
    const char * name;      // 生成的完整符号/方法键；sigdb_find 匹配、日志打印
    unsigned count;                 // 生成的已声明形参数量，不推测变参尾部
    const api_parameter_t * args; // 同一生成表持有的 count 项，入口取值保存，返回从已保存值格式化
    api_value_spec_t ret;            // ret.type == NULL 为 void，不读取 location
};

/* call 私有记录：本线程 runtime_host_tls_t.call 持有 LIFO；只有 call 改写计数与容量。
 * 已识别调用在入口压入，包含 void 返回和无签名的名称记录；入口不打印。
 * 返回现场 PC 等于 return_pc 时，保存实参与实际结果统一格式化输出，随后释放该记录的自有存储。
 * 分析停止、执行返回及未处理异常通知均保留在途记录，Uc 关闭或线程退出时回收。 */
typedef struct call_pending {
    char * name; // 实际绑定名称副本，也是记录拥有的分配基址
#if !defined(_WIN64)
    bool format_via_wow64; // 返回时选用入口对应的 WoW64 AMD64 日志路径
    union {
        const api_signature_t * signature;
        gaddr_t wow64_signature_address;
    };
#else
    const api_signature_t * signature; // 进程期生成签名的只读借用；无签名为 NULL
#endif
    uint8_t * arguments; // 借用 name 分配内的实参字节，无实参字节时为 NULL
    gaddr_t return_pc;      /* 入口提供的实际返回边界：普通调用取真实帧返回地址，系统调用取原续行；只供日志 PC 匹配 */
    gaddr_t result_address; /* ret 为 INDIRECT 时的隐藏返回缓冲区地址，入口读取；无签名、void 或直接返回为 0 */
} call_pending_t;
typedef struct call_state call_state_t;
struct call_state {
    call_pending_t * pending; // call 拥有的私有数组，扩容时转移记录，call_close 释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
};
/* 本线程 HOST、非 VEH、无项目锁。按实际 ABI 及目标地址准备本次普通调用，
 * 可记录入口实参，选择已有 hook。state、uc 和本次 cpu 借用至返回。 */
void call_prepare_native(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu);
/* HOST after the Uc exits on an instruction. Chooses the native entry PC.
 * An AMD64 handler receives the original SYSCALL continuation in RCX. */
void call_prepare_syscall(call_state_t *state, uc_engine *uc, runtime_cpu_state_t *cpu);
/* 相同调用约束；真实返回 PC 匹配才打印并释放记录；未匹配保留全部记录。
 * 实际返回现场已导入 uc。PE32 的 cpu 借用本次合入的现场，PE32+ 传 NULL。
 * 仅本次只读借用，日志同步 IO 可阻塞。 */
void call_return(call_state_t * state, uc_engine * uc, const runtime_cpu_state_t * cpu);
/* Uc 关闭或线程退出，本线程已结束记录读写，非 VEH、无项目锁。
 * 释放 TLS 的 call 字段持有的名称、实参和数组，返回时 state 归零。 */
void call_close(call_state_t * state);
/* 实际 ntdll 登记帧，HOST、非 VEH、无项目锁。只有取得编号时才写入 number。 */
static inline bool syscall_number(gaddr_t target, uint32_t *number)
{
    const BYTE *entry = (const BYTE *)(uintptr_t)target;
#if defined(_WIN64)
    /* Windows and the fixed Wine AMD64 stub load EAX after MOV R10, RCX. */
    if (entry[0] != 0x4c || entry[1] != 0x8b || entry[2] != 0xd1 || entry[3] != 0xb8)
        return false;
    size_t offset = 4;
#else
    /* Wine's PIC template obtains the dispatcher with CALL/POP before MOV EAX. */
    size_t offset = 0;
    if (entry[0] == 0xb8) offset = 1;
    else if (g_platform_wine && entry[0] == 0xe8 && entry[5] == 0x58
        && entry[6] == 0x8b && entry[7] == 0x90 && entry[12] == 0xb8)
        offset = 13;
    else return false;
#endif
    memcpy(number, entry + offset, sizeof(*number));
    return true;
}
#if defined(_WIN64)
extern const api_signature_t * const sigdb_x64_table[];
extern const size_t sigdb_x64_count;
#else
extern const api_signature_t * const sigdb_x86_table[];
extern const size_t sigdb_x86_count;
#endif

/* 内部共享叶锁；命中时返回本次函数项值，普通名称借用至所属模块实际卸载。
 * 调用方维持模块使用与卸载同步；不执行目标、不读取映像。 */
bool api_match(gaddr_t target, api_export_t *result);
/* 同一借用约束；号码为完整 EAX，0 号有效，未覆盖返回 NULL；非 VEH。 */
bool api_match_syscall(uint32_t number, api_export_t *result);
/* HOST 初始化、guest 执行前、无项目锁、非 VEH。实际系统或资源失败沿 common。 */
void api_init(void);
/* 接管构造的当前 HOST 调用，无项目锁、非 VEH；仅本次借用 count 条 DLL 名或完整路径。 */
void api_monitor_modules(const wchar_t *const *modules, size_t count);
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
                [uc] "i"(offsetof(runtime_host_tls_t, record.runtime_thread_uc)), \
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
#define API_NT_ORIGINAL(id, name, hook, parameters, x86_words, x64_stack_slots) \
    static inline __typeof__(&name) hook##_original(void) \
    { \
        return (__typeof__(&name))api_nt_exports[API_NT_SLOT_##id].function->target; \
    }
#define API_NT_GATE(id, name, hook, parameters, x86_words, x64_stack_slots) \
    HANDLER_INSTRUCTION_ENTRY(hook##_instruction, hook, parameters, x86_words, x64_stack_slots)
#define API_NT_SYSCALL(id, name, hook, parameters, x86_words, x64_stack_slots) \
    API_SYSCALL(name, hook##_instruction),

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
