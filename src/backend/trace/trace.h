/* trace：每线程同步 UTF-8 文本日志、SDK 生成签名与最小故障通道。契约见 docs/design/trace.md。 */
#ifndef UC_WIN_TRACE_H
#define UC_WIN_TRACE_H

#include "backend/common/common.h"
#include <stdarg.h>

/* ---- SDK 生成签名与内容布局（docs/design/trace.md#签名结构与查找接口）；生成表进程期只读 ---- */
typedef enum api_value_kind {
    API_VALUE_UNKNOWN,
    API_VALUE_SIGNED,
    API_VALUE_UNSIGNED,
    API_VALUE_STATUS,               /* SDK 声明为 NTSTATUS / HRESULT 的值，打印为 32 位十六进制状态码 */
    API_VALUE_FLOAT,
    API_VALUE_POINTER,
    API_VALUE_FUNCTION_POINTER,
    API_VALUE_ANSI,                 /* size 为指针宽度：字符串指针；size 1：字符数组元素 */
    API_VALUE_UTF16,                /* size 为指针宽度：字符串指针；size 2：字符数组元素 */
    API_VALUE_ANSI_STRING,
    API_VALUE_UNICODE_STRING,
    API_VALUE_RECORD,
    API_VALUE_ARRAY
} api_value_kind_t;
typedef struct api_value_type api_value_type_t;
typedef struct api_value_field {
    const char *name;               /* SDK 成员名，打印为 成员=值；匿名成员为 NULL，直接展开子成员 */
    const api_value_type_t *type;   /* 借用同一生成图中的成员类型 */
    size_t bit_offset, bit_size;    /* 目标 ABI 的实际成员布局，包含位域 */
} api_value_field_t;
struct api_value_type {
    api_value_kind_t kind;
    size_t size;                    /* 内容字节数；指针为目标指针宽度，字符数组元素为 1/2 */
    const api_value_type_t *element; /* 普通指针目标或数组元素；函数指针为 NULL，不解引用 */
    size_t count;                    /* 结构成员数或固定数组长度，其余为 0 */
    const api_value_field_t *fields; /* 结构体/联合体/计数字符串成员（计数字符串依次为 Length、MaximumLength、Buffer） */
};
typedef enum api_abi_space {
    API_ABI_GPR,
    API_ABI_VECTOR,
    API_ABI_X87,
    API_ABI_STACK,
} api_abi_space_t;
typedef struct api_abi_piece {
    api_abi_space_t space;
    unsigned index;                 /* GPR 沿 runtime CPU 编号；向量沿 XMM/YMM 编号 */
    size_t source_offset;           /* 寄存器内偏移或相对栈参数区锚点的偏移 */
    size_t value_offset, size;      /* 在逻辑值中的目标偏移及贡献字节数 */
} api_abi_piece_t;
typedef enum api_abi_mode {
    API_ABI_DIRECT,
    API_ABI_INDIRECT,
} api_abi_mode_t;
typedef struct api_abi_location {
    api_abi_mode_t mode;
    unsigned count;
    const api_abi_piece_t *pieces;
} api_abi_location_t;
typedef struct api_value_spec {
    const api_value_type_t *type;
    const api_abi_location_t *location;
} api_value_spec_t;
typedef struct api_parameter {
    api_value_spec_t value;
    int text_extent;               /* 0 无；绝对值为从 1 开始的参数索引，正数为字符、负数为字节 */
} api_parameter_t;
typedef struct api_signature {
    const char *name;
    unsigned count;
    const api_parameter_t *args;    /* count 项，只读借用至进程结束 */
    api_value_spec_t ret;           /* ret.type == NULL 为 void，不读取 location */
} api_signature_t;

/* 返回生成表的只读借用，进程期有效；未收录返回 NULL，dispatch 对已识别的调用只打印绑定名称。
 * 生成表按 name 字节序排序，二分查找；无锁、不分配，任意线程可调用。 */
const api_signature_t *sigdb_find(const char *name, bool code64);

/* ---- 写入 ---- */

/* trace_init 写一次的 <cwd>\trace 绝对路径（私有堆，NUL 结尾），进程期只读；env 线程登记时借用它拼接日志文件路径。 */
extern const wchar_t *g_trace_dir;

/* guest 执行前一次：取得当前工作目录并建立 <cwd>\trace，预开最小故障通道 <cwd>\trace\runtime-fault.log，
 * 读取 UNICORN_WIN_LOG_CALLS 写 g_log_calls；失败时没有记录目的地，直接终止。 */
void trace_init(void);

/* 当前已登记的真实线程、无项目锁、非 VEH；参数只借用至返回。
 * printf 风格 UTF-8 格式串（支持 %s %c %d %u %x 及 l / ll / z 长度修饰、%%），统一添加 tid/t 前缀和换行；
 * 本 ABI 的私有 NtWriteFile 同步写当前线程的 trace_file；本帧计长及栈缓冲，保护当前错误值，不用 CRT。
 * 写入失败经 common_failure_fatal 终止。调用处决定打印时点和开关；此处不查询签名或读取 guest 内容。 */
void trace_log(const char *format, ...) UC_ABI(trace_log);
/* 与 trace_log 共用格式化及同步写入；借用 args 至返回。 */
void trace_vlog(const char *format, va_list args) UC_ABI(trace_vlog);

/* 必要的最小故障路径：借用 common 已形成的完整单行（含结尾 \n）同步写入预开通道。
 * 不生成字段、前缀或换行，不读取 guest，不使用 CRT/通用格式化、堆或项目锁；IO 失败不递归诊断。 */
void trace_runtime_fault(const void *bytes, size_t size) UC_ABI(trace_runtime_fault);
/* 借用进程期预开故障通道；仅原生适配的实际失败写入，不取得所有权。 */
HANDLE trace_runtime_fault_handle(void);

#endif
