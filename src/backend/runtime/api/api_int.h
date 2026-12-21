#ifndef WINUC_API_INT_H
#define WINUC_API_INT_H
#include "api.h"
#include "../context/context.h"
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
    gaddr_t return_pc;      /* 调用指令的下一条指令；入口按实际机器字从入口栈顶读取，返回选定记录的唯一依据 */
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
/* syscall 私有记录：本线程 runtime_host_tls_t.syscall 持有 LIFO；只有 syscall 改写计数与容量。
 * 已识别名称的服务在入口保存实参和返回边界，包含 void 及无签名名称调用；入口不打印。
 * 返回 PC 等于 return_pc 时，以保存实参及实际返回值统一打印，再释放记录的实参存储。
 * 分析停止、执行返回及未处理异常通知均保留在途记录；Uc 关闭时回收。 */
typedef struct syscall_pending {
    const char * name; // API_SYSCALL 静态定义的进程期名称借用；真实返回统一打印，不持有可卸载模块名称
    const api_signature_t * signature; // 同 ABI 静态定义所引用的进程期签名借用；无签名为 NULL
    uint8_t * arguments; // call_capture_arguments 取得的入口逻辑实参值；本记录拥有，消费、丢弃或关闭时释放
    gaddr_t return_pc;      /* 门指令的下一条指令；入口写入，返回选定记录的唯一依据 */
} syscall_pending_t;
typedef struct syscall_state {
    syscall_pending_t * pending; // syscall 拥有的私有数组；扩容更新，Uc 关闭直接释放
    uint64_t pending_count, pending_capacity; // 入口追加/返回消费维护有效数；扩容维护容量，无跨线程共享
} syscall_state_t;
/* syscall 唯一权威槽；
 * 为 runtime_host_tls_t.syscall 字段（见 thread 的后端线程 TLS 统一布局），只在 HOST 调用路径读写同一字段。
 * 初值为零；停止、执行返回、未处理异常通知不清除；Uc 关闭逐条释放 arguments，再释放 pending 并清零三个字段。 */
/* api_int.h；syscall 所有；位于 runtime_host_tls_t.syscall_gates。
 * HOST 门准备追加并按需扩容，GUEST 原生返回出口只匹配、移除记录，不分配或释放；
 * 两端在同一真实线程顺序执行，无跨线程读写或新增锁，匹配记录不写入样本栈。 */
typedef struct runtime_syscall_gate_frame {
    uint64_t sp;      /* 门指令处的 SP（交接 context 的 SP） */
    uint64_t next_pc; /* 门指令的下一条指令，返回出口的目标 */
} runtime_syscall_gate_frame_t;
typedef struct runtime_syscall_gate_stack {
    /* common 私有堆中的匹配记录数组；只有 HOST 门准备更新该指针及 capacity。
     * 初态为 NULL；扩容时保留有效记录、释放旧数组；线程 detach 释放最终数组。 */
    runtime_syscall_gate_frame_t * frames;
    uint64_t count;    /* HOST 追加、GUEST 返回匹配维护的有效记录数，初态为 0。 */
    uint64_t capacity; /* 当前存储可容纳的记录数，初态为 0；不是执行次数限制。 */
} runtime_syscall_gate_stack_t;
/* 本线程 HOST、无项目锁、非 VEH；只保存入口实参/返回匹配并改写 PC，不执行目标。
 * state 归本线程 TLS，私有分配可阻塞；cpu 只借用本次，不保存完整 CPU。 */
void call_prepare(call_state_t * state, runtime_cpu_state_t * cpu, gaddr_t target);
/* 相同调用约束；真实返回 PC 匹配才打印并释放记录；未匹配保留全部记录。
 * returned 借用已有 CPU，日志同步 IO 可阻塞，不另采寄存器。 */
void call_return(call_state_t * state, const runtime_cpu_state_t * returned);
uint8_t * call_capture_arguments(const runtime_cpu_state_t * cpu, gaddr_t stack,
    bool syscall, const api_signature_t * signature);
void call_log_complete(const char * name, const api_signature_t * signature,
    const uint8_t * arguments, gaddr_t result_address, const runtime_cpu_state_t * returned);
/* 实际 ntdll 登记帧，HOST、非 VEH、无项目锁；读取真实入口，不执行或改写映像。
 * 已选服务的实际解析失败沿 common 终止。 */
uint32_t syscall_number(gaddr_t target);
/* 内层已停，本线程 HOST、非 VEH、无项目锁；TLS 门队列按需分配。
 * 只改本次 PC，保留原寄存器/SP/参数；返回动态项的借用至 ntdll 实际移除。 */
const api_export_t * syscall_prepare(runtime_cpu_state_t * cpu,
    runtime_syscall_gate_t gate, gaddr_t * arguments);
void call_log_syscall(syscall_state_t * state, const runtime_cpu_state_t * cpu,
    const char * name, const api_signature_t * signature, gaddr_t arguments, gaddr_t continuation);
void syscall_return(syscall_state_t * state, const runtime_cpu_state_t * returned);
extern const api_export_module_t * const api_exports_begin;
extern const api_export_module_t * const api_exports_end;
extern const api_export_module_t * const api_syscalls_begin;
extern const api_export_module_t * const api_syscalls_end;
#if defined(_WIN64)
extern const api_signature_t * const sigdb_x64_table[];
extern const size_t sigdb_x64_count;
#else
extern const api_signature_t * const sigdb_x86_table[];
extern const size_t sigdb_x86_count;
#endif
#endif
