#ifndef WINUC_TRACE_H
#define WINUC_TRACE_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* trace_init 保存初始化 cwd 下 trace 目录的绝对路径，进程期持有。
 * runtime 的线程登记帧借用目录建立 <pid>-<tid>.log。 */
extern const wchar_t * trace_directory;
/* The native WoW64 diagnostic writer borrows the existing file handle. */
extern uint64_t trace_fault_file;
/**
 * @brief 建立日志目录和进程期诊断文件。
 * @details 在 common_init 之后的唯一 HOST 初始化帧调用，无项目锁、非 VEH。
 * 目录与文件 IO 可阻塞，资源持有到进程结束，不执行 GUEST。
 */
void trace_init(void);

/**
 * @brief 给正文加上真实线程 ID、QPC 前缀和换行，同步写入本线程日志。
 * @details 当前真实线程普通帧调用，无项目锁、非 VEH。写入可阻塞。
 * 只消费调用方交付的正文和变参，不读取 Uc、签名或 GUEST。文本和变参借用至本次返回，va_list 限同一 ABI 使用。
 * @param format printf 风格的 UTF-8 格式串。
 * @param ... 与格式项匹配的值。
 */
void trace_log(const char * format, ...);
/**
 * @brief 用已取得的变参列表同步写入本线程日志。
 * @details 线程、锁、阻塞与借用约束同 trace_log。
 * @param format printf 风格的 UTF-8 格式串。
 * @param args 当前 ABI 的变参列表，只在本次调用中借用。
 */
void trace_vlog(const char * format, va_list args);

/**
 * @brief 后端发现实际失败时，向 runtime-fault.log 同步写入一条无前缀诊断。
 * @details 可在 VEH 或线程日志建立前使用，调用方无项目锁。写入可阻塞。
 * 格式化不使用堆、CRT 或 GUEST 内容，返回后由调用方按原接口处理失败。
 * @param format printf 风格的静态 UTF-8 格式串。
 * @param ... 诊断所需的已有标量或静态文本。
 */
void trace_failure_record(const char * format, ...);
/**
 * @brief 在同一真实调用帧记录失败一次，再以 STATUS_UNSUCCESSFUL 终止进程。
 * @details 与 trace_failure_record 使用相同的诊断约束。
 * @param format printf 风格的静态 UTF-8 格式串。
 * @param ... 诊断所需的已有标量或静态文本。
 */
__declspec(noreturn) void trace_failure_fatal(const char * format, ...);

#endif
