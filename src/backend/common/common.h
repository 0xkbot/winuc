#ifndef WINUC_COMMON_H
#define WINUC_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <windows.h>
#include <winternl.h>

typedef uint64_t gaddr_t;

typedef enum _MEMORY_INFORMATION_CLASS {
    MemoryBasicInformation = 0,
} MEMORY_INFORMATION_CLASS;

typedef struct _INITIAL_TEB {
    struct {
        PVOID OldStackBase;
        PVOID OldStackLimit;
    } OldInitialTeb;
    PVOID StackBase;
    PVOID StackLimit;
    PVOID StackAllocationBase;
} INITIAL_TEB, *PINITIAL_TEB;

NTSYSAPI NTSTATUS NTAPI RtlCreateUserStack(SIZE_T commit, SIZE_T reserve,
    ULONG zero_bits, SIZE_T commit_alignment, SIZE_T reserve_alignment,
    PINITIAL_TEB stack);
NTSYSAPI VOID NTAPI RtlFreeUserStack(PVOID allocation_base);

extern DWORD g_page_size;
extern DWORD g_allocation_granularity;

/* loader 的唯一 HOST InitOnce 帧，无项目锁、非 VEH：
 * common_init → trace_init → common_platform_init；不执行 guest。 */
void common_init(void);
void common_platform_init(void);

/* common_platform_init 唯一写入，此后进程期只读。 */
extern bool g_platform_wine;

/* 当前 HOST/GUEST 普通帧，无项目锁、非 VEH；可能同步进入 Windows。
 * 返回零初始化私有存储，调用方拥有并以 common_free 归还；分配失败记录后终止。 */
void * common_alloc(uint64_t size);
/* 同一调用约束；p 是取得或接手的私有存储，返回后所有权结束。 */
void common_free(void * p);

/* runtime 的 HOST 后端模块 TLS 块以此为首字段。
 * 首次非 VEH 线程登记取得文件，DLL_THREAD_DETACH 关闭并清除；停止和返回保留。 */
typedef struct common_host_tls {
    uint64_t thread_log_file;
} common_host_tls_t;

/* context_env_open 写入 HOST 后端块地址；消费者结束后 context_env_close 清除。
 * 0 是尚未配对的唯一表示；common 不解释 runtime 字段。 */
extern __declspec(thread) void * common_host_tls_slot;

/* 本真实线程 HOST/GUEST 均可调用，按承载 PE 的系统 TLS 布局借用同一块。
 * 无锁、不分配、不阻塞、不切换上下文；借用到配对环境回收。 */
void * common_thread_tls(void);

/* 启动或模块登记帧，无项目锁、非 VEH；base/name/out 仅借用本次调用。
 * true 才写直接导出地址；未找到、零 RVA、forwarder 返回 false，不消费 out。
 * 不分配、不调用 loader；普通读取异常沿 Windows 原调用帧。 */
bool pe_export_lookup(gaddr_t base, const char * name, gaddr_t * out);

/* trace_init 保存初始化 cwd 下 trace 目录的绝对路径，进程期持有。
 * runtime 的线程登记帧借用目录建立 <pid>-<tid>.log。 */
extern const wchar_t * g_trace_dir;
/* common_init 后的唯一 HOST 初始化帧，无项目锁、非 VEH；
 * 目录与文件 IO 可阻塞，资源持有到进程结束，不执行 guest。 */
void trace_init(void);

/* 当前真实线程普通调用帧，无项目锁、非 VEH；printf 风格 UTF-8。
 * 在本帧格式化，加真实 tid/QPC 前缀及换行，同步 WriteFile，可阻塞。
 * 不读取 Uc、签名或 guest；不保存文本或变参，va_list 不跨 ABI。 */
void trace_log(const char * format, ...);
/* 同一线程、锁、阻塞及借用约束；不保存 args。 */
void trace_vlog(const char * format, va_list args);

/* 后端实际失败的发现处使用，包括 VEH、线程日志建立前；调用方不持项目锁。
 * format 为静态格式串，只借用已有标量/静态文本；无堆、无 CRT、不读取 guest。
 * 本 ABI 同步写 runtime-fault.log，可阻塞，不添加 tid/QPC。
 * record 返回后由调用方按原接口处理；日志自身不提供失败结果。 */
void common_failure_record(const char * format, ...);
/* 同一真实帧记录一次后以 STATUS_UNSUCCESSFUL 终止；不返回。 */
__declspec(noreturn) void common_failure_fatal(const char * format, ...);

#endif
