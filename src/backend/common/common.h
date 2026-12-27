#ifndef WINUC_COMMON_H
#define WINUC_COMMON_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <windows.h>
#include <winternl.h>

typedef uint64_t gaddr_t;

typedef struct _INITIAL_TEB {
    struct {
        PVOID OldStackBase;
        PVOID OldStackLimit;
    } OldInitialTeb;
    PVOID StackBase;
    PVOID StackLimit;
    PVOID StackAllocationBase;
} INITIAL_TEB, *PINITIAL_TEB;

/**
 * @brief 由 Windows 预留并提交用户态栈。
 * @param commit 初始提交字节数，零使用系统默认值。
 * @param reserve 预留字节数，零使用系统默认值。
 * @param zero_bits 栈分配地址的高位约束，零沿系统默认行为。
 * @param commit_alignment 提交大小的对齐粒度，单位为字节。
 * @param reserve_alignment 预留大小的对齐粒度，单位为字节。
 * @param[out] stack 接收系统给出的栈边界及分配基址。
 * @return 系统 NTSTATUS。
 */
NTSYSAPI NTSTATUS NTAPI RtlCreateUserStack(SIZE_T commit, SIZE_T reserve,
    ULONG zero_bits, SIZE_T commit_alignment, SIZE_T reserve_alignment,
    PINITIAL_TEB stack);
/**
 * @brief 释放 Windows 创建的用户态栈。
 * @param allocation_base RtlCreateUserStack 交付的 StackAllocationBase。
 */
NTSYSAPI VOID NTAPI RtlFreeUserStack(PVOID allocation_base);

extern DWORD common_page_size;
extern DWORD common_allocation_granularity;

/**
 * @brief 取得系统页粒度并创建后端私有堆。
 * @details 在唯一的 HOST InitOnce 帧中先于 trace_init 调用。无项目锁、非 VEH，不执行 GUEST。
 */
void common_init(void);
/**
 * @brief 识别 Wine 环境，并在 PE32 中设置 DEP 策略。
 * @details 在同一 HOST InitOnce 帧中于 trace_init 之后调用。无项目锁、非 VEH，不执行 GUEST。
 */
void common_platform_init(void);

/* common_platform_init 唯一写入，此后进程期只读。 */
extern bool common_platform_wine;

/**
 * @brief 为后端分配零初始化的私有堆存储，分配失败记录诊断后终止。
 * @details 当前 HOST 或 GUEST 普通帧调用，无项目锁、非 VEH，可能同步进入 Windows。
 * @param size 请求的字节数。
 * @return 由调用方持有、以 common_free 归还的存储。
 */
void * common_alloc(uint64_t size);
/**
 * @brief 归还后端私有堆存储，调用方的所有权结束。
 * @details 与 common_alloc 使用相同的调用约束。
 * @param p 由调用方取得或接手的私有堆存储。
 */
void common_free(void * p);

/* context_env_open 写入 HOST 后端块地址；消费者结束后 context_env_close 清除。
 * 0 是尚未配对的唯一表示；common 不解释 runtime 字段。 */
extern __declspec(thread) void * common_host_tls_slot;

/**
 * @brief 从本真实线程的 HOST 或 GUEST 定位同一后端 TLS 块。
 * @details 按承载 PE 的系统 TLS 布局读取，无锁、无分配、无阻塞或上下文切换。
 * 块首的 uint64_t 线程日志句柄供 trace 读取，完整布局归 runtime。
 * @return 配对环境回收前有效的借用地址，未配对时为 NULL。
 */
void * common_thread_tls(void);

#endif
