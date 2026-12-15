/* trace：每线程同步 UTF-8 文本日志、SDK 生成签名与最小故障通道。契约见 docs/trace.md。 */
#ifndef UC_WIN_TRACE_H
#define UC_WIN_TRACE_H

#include "backend/common.h"
#include <stdarg.h>

/* ---- SDK 生成签名与内容布局（docs/trace.md#签名与内容类型）；生成表进程期只读 ---- */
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
    size_t size;                     /* 目标 ABI 字节数；函数/字符串指针为指针宽度，字符数组元素为 1/2 */
    const api_value_type_t *element; /* 普通指针目标或数组元素；函数指针为 NULL，不解引用 */
    size_t count;                    /* 结构成员数或固定数组长度，其余为 0 */
    const api_value_field_t *fields; /* 结构体/联合体/计数字符串成员（计数字符串依次为 Length、MaximumLength、Buffer） */
};
typedef struct api_signature {
    const char *name;
    unsigned count;
    const api_value_type_t *const *args; /* count 个只读根布局指针，按声明顺序借用至进程结束 */
    const api_value_type_t *ret;         /* 返回值根布局；void 返回为 NULL，不打印结果行 */
    const int *text_extents;            /* No extent = 0. One-based signed argument index: +characters, -bytes. */
    unsigned pointer_size;              /* 生成表所属调用 ABI 的指针宽度：4 或 8。 */
} api_signature_t;

/* 返回生成表的只读借用，进程期有效；未收录返回 NULL，不输出该次 API 日志。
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
 * WriteFile 同步写当前线程的 trace_file。保留 LastError 与 TEB.LastStatusValue；私有格式化及私有堆，不用 CRT。
 * 写入失败经 common_failure_fatal 终止。调用处决定打印时点和开关；此处不查询签名或读取 guest 内容。 */
void trace_log(const char *format, ...);
/* 与 trace_log 共用格式化及同步写入；借用 args 至返回。 */
void trace_vlog(const char *format, va_list args);
/* AMD64 ABI, actual handler thread, no project locks/VEH. Destination and
 * native args are borrowed until return; one stack line, same thread file. */
void trace_vlog64(uint32_t tid, uint64_t file, const char *format, va_list args);

/* 必要的最小故障路径：借用 common 已形成的完整单行（含结尾 \n）同步写入预开通道。
 * 不生成字段、前缀或换行，不读取 guest，不使用 CRT/通用格式化、堆或项目锁；IO 失败不递归诊断。 */
void trace_runtime_fault(const void *bytes, size_t size);
/* 借用进程期预开故障通道；仅原生适配的实际失败写入，不取得所有权。 */
HANDLE trace_runtime_fault_handle(void);

#endif
