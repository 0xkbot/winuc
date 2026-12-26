#ifndef WINUC_WOW64_COMMON_H
#define WINUC_WOW64_COMMON_H
#include "backend/common/common.h"

extern NTSTATUS (NTAPI *wow64_amd64_nt_write_file)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID,
    PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
extern NTSTATUS (NTAPI *wow64_amd64_nt_terminate_process)(HANDLE, NTSTATUS);
extern BOOL (NTAPI *wow64_amd64_rtl_query_performance_counter)(LARGE_INTEGER *);

/**
 * @brief 通过 AMD64 ntdll 取得供后端使用的读写虚拟内存。
 * @param size 要分配的字节数。
 * @return 由调用方通过 wow64_amd64_free 释放的分配基址。
 */
void * wow64_amd64_alloc(uint64_t size);
/**
 * @brief 通过 AMD64 ntdll 释放自有虚拟内存。
 * @param allocation wow64_amd64_alloc 返回的原分配基址。
 */
void wow64_amd64_free(void * allocation);

/**
 * @brief 将带线程标识和计数器的文本写入当前线程 trace。
 * @param format UTF-8 格式串。
 * @param ... 与格式串对应的可变参数。
 */
void wow64_amd64_trace(const char *format, ...);
/**
 * @brief 将 AMD64 后端故障写入进程诊断文件并终止进程。
 * @param format UTF-8 格式串。
 * @param ... 与格式串对应的可变参数。
 */
__declspec(noreturn) void wow64_amd64_failure(const char *format, ...);
/**
 * @brief 记录失败的 AMD64 系统操作及 NTSTATUS 后终止进程。
 * @param operation 失败操作的名称。
 * @param status 原系统状态码。
 */
__declspec(noreturn) void wow64_amd64_failure_status(const char *operation, NTSTATUS status);

/* Fixed calls to PE32 HOST owners, on the original PE32-addressable stack. */
/**
 * @brief 经当前 AMD64 调用帧向 PE32 私有堆申请内存。
 * @param size 容量，单位为字节。
 * @return PE32 可寻址的缓冲，由 PE32 共用堆或 wow64_call_x86_free 释放。
 */
void * wow64_call_x86_alloc(uint64_t size);
/**
 * @brief 通过固定 x86 入口释放 PE32 共用堆分配。
 * @param allocation PE32 堆返回的分配基址。
 */
void wow64_call_x86_free(void * allocation);

#endif
