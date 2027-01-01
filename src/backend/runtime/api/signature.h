#ifndef WINUC_API_SIGNATURE_H
#define WINUC_API_SIGNATURE_H
#include <stddef.h>
#include <stdint.h>

typedef struct api_signature api_signature_t;

/* 日志格式化使用的 SDK 值类别。 */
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
/* 由生成器交付、供运行期只读借用的日志签名。 */
struct api_signature {
    const char * name;      // 生成的完整符号/方法键；sigdb_find 匹配、日志打印
    unsigned count;                 // 生成的已声明形参数量，不推测变参尾部
    const api_parameter_t * args; // 同一生成表持有的 count 项，入口取值保存，返回从已保存值格式化
    api_value_spec_t ret;            // ret.type == NULL 为 void，不读取 location
};


#if defined(_WIN64)
extern const api_signature_t * const sigdb_x64_table[];
extern const size_t sigdb_x64_count;
#else
extern const api_signature_t * const sigdb_x86_table[];
extern const size_t sigdb_x86_count;
#endif

/** @brief 按确切符号键查询本承载 ABI 的生成日志签名。
 * @param name 仅本次借用的 NUL 结尾符号或方法键。
 * @return 进程期借用的只读签名，未收录时为 NULL。
 * @note 任意线程可调用，无锁、分配或阻塞。静态 handler 登记直接引用生成签名。
 */
const api_signature_t * sigdb_find(const char * name);

/* Both builds use their native table layout and string comparison. */
static inline const api_signature_t *signature_find(const api_signature_t *const *table,
    size_t count, const char *name, int (*compare)(const char *, const char *))
{
    size_t first = 0, last = count;
    while (first < last) {
        size_t middle = first + (last - first) / 2;
        int order = compare(table[middle]->name, name);
        if (order < 0) first = middle + 1;
        else if (order > 0) last = middle;
        else return table[middle];
    }
    return NULL;
}

#endif
