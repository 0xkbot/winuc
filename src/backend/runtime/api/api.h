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
    gaddr_t target;                  /* 本模式的键：普通项为真实地址，未解析为 0；syscall 项为实际 uint32_t 服务号扩展值，0 号有效。 */
    gaddr_t hook;                   /* 同一 API handler 的实际 ABI 入口；0 沿本模式原目标执行。 */
    const api_signature_t * signature; /* 当前 ABI 的生成签名借用；有名称而无签名时只打印名称。 */
} api_export_t;
/* 静态 handler 定义：按导出函数名匹配 handler 与签名，编译期由宏写入所属 DLL 的静态表；
 * 名称、signature 与 function 使用承载 ABI 的原生指针；PE32 为4字节。
 * hook/target 为 gaddr_t 的真实代码地址数值。
 * 普通与 syscall 定义分别放所属 ABI 的两类注册节；模式由登记类别确定，不增加模式字段。
 * 装载时按 DLL 名和导出名匹配，function 指向本模式的 api_export_t，实际卸载时清零。
 * 原函数调用从普通定义的 function->target 取得地址，不把 syscall 定义中的服务号当作地址。
 * 不按 ordinal 匹配；本模式 hook 非 0 或 signature 非 NULL 才有实际干预或签名消费者。 */
typedef struct api_export_define {
    const char * name;       /* 该 DLL 的导出函数名（ASCII）。 */
    /* PE32 DIR32 relocation initializes the same 8-byte code-address slot.
     * Only static initialization uses hook_address; consumers use hook. */
#if defined(_WIN64)
    gaddr_t hook;
#else
    union {
        gaddr_t hook;
        struct { uintptr_t low; uint32_t high; } hook_address;
    };
#endif
    const api_signature_t * signature; /* 当前 ABI 的生成签名对象；显式无签名登记为 NULL。 */
    struct api_export * function; /* 装载匹配后指向本模式函数项；卸载清零，不取得原系统映像所有权。 */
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
    API_VALUE_ANSI,                // ANSI 字符串指针或字节字符元素
    API_VALUE_UTF16,               // UTF-16 指针或双字节字符元素
    API_VALUE_ANSI_STRING,         // SDK 计数字节字符串成员布局
    API_VALUE_UNICODE_STRING,      // SDK 计数 UTF-16 字符串成员布局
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
    API_ABI_X87,    // 本次 FXSAVE 中的逻辑 ST 寄存器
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
    int text_extent;                 // 0 无，正数按字符、负数按字节，绝对值为形参序号从 1 开始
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
 * 分析停止、执行返回及未处理异常通知均保留在途记录；Uc 关闭时回收。 */
typedef struct call_pending {
    char * name; // 入口复制实际绑定名称；返回打印，随记录消费、丢弃或关闭释放，不借用可卸载模块的名称区
    const api_signature_t * signature; // 进程期生成签名的只读借用；无签名为 NULL
    uint8_t * arguments; // 入口保存的实参值字节区；布局及所有权见下文，不保存指针目标内容
    gaddr_t return_pc;      /* 入口提供的实际返回边界：普通调用取真实帧返回地址，系统调用取原续行；只供日志 PC 匹配 */
    gaddr_t result_address; /* ret 为 INDIRECT 时的隐藏返回缓冲区地址，入口读取；无签名、void 或直接返回为 0 */
} call_pending_t;
typedef struct call_state call_state_t;
struct call_state {
    call_pending_t * pending; // call 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
};
/* call 唯一权威槽；
 * 为 runtime_host_tls_t.call 字段（见 thread 的后端线程 TLS 统一布局），仅 HOST 调用路径读写同一字段。
 * 初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭逐条释放 name/arguments，再释放 pending 并清零三个字段。
 * 每个存活Uc使用本线程唯一state；不因停止、执行返回或未处理异常通知回收pending。 */
/* 本线程 HOST、非 VEH、无项目锁；function 是实际地址或服务号查询的借用结果。
 * uc 持有原路径 GUEST 逻辑 CPU；NULL 或无 hook 时保留原执行目标与寄存器。
 * 有 hook 时只选择既定入口；handler 原型与实际调用函数一致，自行处理自身真实 ABI 参数。
 * 公共 call 不组织或转换执行参数，不增加 ABI 包或通用调用层；signature 不控制执行。
 * stack/syscall/return_pc 只供入口日志取值与真实返回观察，不构造执行参数或返回协议。
 * state/uc/function 借用至返回，私有分配可阻塞；不保存完整 CPU 或持久调用模式。 */
void call_prepare(call_state_t * state, uc_engine * uc,
    const api_export_t * function, gaddr_t stack, bool syscall, gaddr_t return_pc);
/* 相同调用约束；真实返回 PC 匹配才打印并释放记录；未匹配保留全部记录。
 * uc 借用同一逻辑 CPU；按签名片段读所需寄存器，日志同步 IO 可阻塞。 */
void call_return(call_state_t * state, uc_engine * uc);
/* call.c 实现；实际 ntdll 登记帧，HOST、非 VEH、无项目锁；读取真实入口，不执行或改写映像。
 * 已选服务的实际解析失败沿 common 终止，不以硬编码、排序或相邻入口推算编号。 */
uint32_t syscall_number(gaddr_t target, bool amd64);
extern const api_export_module_t * const api_exports_begin;
extern const api_export_module_t * const api_exports_end;
extern const api_export_module_t * const api_syscalls_begin;
extern const api_export_module_t * const api_syscalls_end;
extern const api_signature_t * const sigdb_x64_table[];
extern const size_t sigdb_x64_count;
#if !defined(_WIN64)
extern const api_signature_t * const sigdb_x86_table[];
extern const size_t sigdb_x86_count;
#endif

/* 任意线程，内部共享叶锁；结果只借用至所属模块实际卸载。
 * 调用方维持模块使用与卸载同步；不执行目标、不读取映像。 */
const api_export_t * api_match(gaddr_t target);
/* 同一借用约束；号码为完整 EAX，0 号有效，未覆盖返回 NULL；非 VEH。 */
const api_export_t * api_match_syscall(uint32_t number, bool amd64);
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

#pragma section("ucapn$a", read)
#pragma section("ucapn$m", read)
#pragma section("ucapn$z", read)
#pragma section("ucsyn$a", read)
#pragma section("ucsyn$m", read)
#pragma section("ucsyn$z", read)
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
#if defined(_WIN64)
#define API_HOOK_ADDRESS(value) .hook = (gaddr_t)(uintptr_t)(value)
#else
#define API_HOOK_ADDRESS(value) .hook_address = {(uintptr_t)(value), 0}
#endif
#define API_EXPORT(name, hook) {#name, API_HOOK_ADDRESS(_Generic((hook), __typeof__(&name): (hook), int: (hook))), &API_SIGNATURE(name), NULL}
#define API_EXPORT_UNSIGNED(name, hook) {#name, API_HOOK_ADDRESS(hook), NULL, NULL}
#define API_SYSCALL(name, hook) {#name, API_HOOK_ADDRESS(hook), &API_SIGNATURE(name), NULL}
#define API_EXPORT_MODULE(module, table) \
    __declspec(allocate("ucapi$m")) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
#define API_SYSCALL_MODULE(module, table) \
    __declspec(allocate("ucsys$m")) __attribute__((used)) static const api_export_module_t * const table##_registration = \
        &(const api_export_module_t){module, table, sizeof(table) / sizeof((table)[0])}
/* The existing NT body binds the original entry in its actual calling ABI. */
#if defined(WINUC_WOW64_NATIVE)
#define HANDLER_LOCAL
#define HANDLER_ORIGINAL(name, binding) ((gaddr_t)(uintptr_t)&name)
#else
#define HANDLER_LOCAL static
#define HANDLER_ORIGINAL(name, binding) ((binding).function->target)
#endif
/* A concrete NT instruction entry, expanded at compile time in its handler TU.
 * parameters is the exact business prototype; x86_slots counts machine words,
 * and x64_stack_slots counts the fixed stack arguments after R10/RDX/R8/R9.
 * Only the current instruction fact is read.  The ordinary return slot and all
 * ABI argument storage belong to this GUEST frame, not to an execution queue.
 * The expansion requires the actual runtime/uc layouts visible at its use. */
#define HANDLER_ASM_STRING_INNER(value) #value
#define HANDLER_ASM_STRING(value) HANDLER_ASM_STRING_INNER(value)
#if defined(WINUC_WOW64_NATIVE)
#define HANDLER_NEXT_PC_ASM \
    "movl runtime_tls_record_offset(%%rip), %%ecx\nmovl (%%rax,%%rcx), %%eax\n" \
    "movl runtime_record_uc_offset(%%rip), %%ecx\nmovl (%%rax,%%rcx), %%eax\n" \
    "movl runtime_uc_syscall_next_offset(%%rip), %%ecx\nmovq (%%rax,%%rcx), %%rax\n"
#else
#define HANDLER_NEXT_PC_ASM \
    "movq %c[record](%%rax), %%rax\nmovq %c[uc](%%rax), %%rax\nmovq %c[next](%%rax), %%rax\n"
#endif
#if defined(_WIN64)
#define HANDLER_INSTRUCTION_ENTRY(name, body, parameters, x86_slots, x64_stack_slots) \
    HANDLER_LOCAL __attribute__((used, naked)) NTSTATUS NTAPI name parameters \
    { \
        __asm__ volatile( \
            "pushfq\n" \
            ".seh_proc " #name "_frame\n" #name "_frame:\n" \
            "pushq %%rbp\n.seh_pushreg %%rbp\n" \
            "movq %%rsp, %%rbp\n.seh_setframe %%rbp, 0\n.seh_endprologue\n" \
            "andq $-16, %%rsp\n" \
            "subq $((96 + 8 * " HANDLER_ASM_STRING(x64_stack_slots) " + 15) & -16), %%rsp\n" \
            "movq %%r10, -16(%%rbp)\nmovq %%rdx, -24(%%rbp)\n" \
            "movq %%r8, -32(%%rbp)\nmovq %%r9, -40(%%rbp)\n" \
            "movq 8(%%rbp), %%rax\nmovq %%rax, -48(%%rbp)\ncld\n" \
            "call %c[tls]\n" \
            HANDLER_NEXT_PC_ASM \
            "movq %%rax, 8(%%rbp)\n" \
            ".set .Lhandler_arg%=, 0\n" \
            ".rept " HANDLER_ASM_STRING(x64_stack_slots) "\n" \
            "movq (56 + 8 * .Lhandler_arg%=)(%%rbp), %%rax\n" \
            "movq %%rax, (32 + 8 * .Lhandler_arg%=)(%%rsp)\n" \
            ".set .Lhandler_arg%=, .Lhandler_arg%= + 1\n.endr\n" \
            "movq -16(%%rbp), %%rcx\nmovq -24(%%rbp), %%rdx\n" \
            "movq -32(%%rbp), %%r8\nmovq -40(%%rbp), %%r9\n" \
            "call %c[target]\n" \
            "movq 8(%%rbp), %%rcx\nmovq -48(%%rbp), %%r11\n" \
            "leaq 0(%%rbp), %%rsp\npopq %%rbp\n.seh_endproc\n" \
            ".seh_proc " #name "_flags\n" #name "_flags:\n" \
            "pushq %%r11\n.seh_stackalloc 8\n.seh_endprologue\npopfq\n.seh_endproc\nret\n" \
            : : [tls] "i"(common_thread_tls), [target] "i"(body), \
                [record] "i"(offsetof(runtime_host_tls_t, record)), \
                [uc] "i"(offsetof(runtime_thread_record_t, runtime_thread_uc)), \
                [next] "i"(offsetof(uc_engine, win_exit.syscall.next_pc))); \
    }
#else
#define HANDLER_INSTRUCTION_ENTRY(name, body, parameters, x86_slots, x64_stack_slots) \
    HANDLER_LOCAL __attribute__((used, naked)) NTSTATUS NTAPI name parameters \
    { \
        __asm__ volatile( \
            "pushfl\npushl %%ebp\nmovl %%esp, %%ebp\n" \
            "andl $-16, %%esp\n" \
            "subl $((4 * " HANDLER_ASM_STRING(x86_slots) " + 31) & -16), %%esp\n" \
            "movl %%edx, -4(%%ebp)\nmovl 4(%%ebp), %%eax\nmovl %%eax, -8(%%ebp)\ncld\ncall %c[tls]\n" \
            "movl %c[record](%%eax), %%eax\n" \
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
                [record] "i"(offsetof(runtime_host_tls_t, record)), \
                [uc] "i"(offsetof(runtime_thread_record_t, runtime_thread_uc)), \
                [next] "i"(offsetof(uc_engine, win_exit.syscall.next_pc)), \
                [gate] "i"(offsetof(uc_engine, win_exit.syscall.gate)), \
                [sysenter] "i"(RUNTIME_GATE_SYSENTER)); \
    }
#endif
#endif
