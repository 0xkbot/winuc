#ifndef UC_WIN_THREAD_INT_H
#define UC_WIN_THREAD_INT_H
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
/* Borrowed only while this Get/Set frame reads or writes the actual Uc owner. */
typedef struct thread_cpu_packet { runtime_cpu_state_t cpu; uint64_t debug[6]; } thread_cpu_packet_t;
/* 当前 GUEST 帧借用完整地址；HOST 复制参数后访问唯一 Uc，结果复制回原帧。 */
typedef struct thread_cpu_arguments {
    uint64_t handle, packet;
    uint32_t flags, found;
} thread_cpu_arguments_t;
void thread_cpu_read_owner(uint64_t arguments);
void thread_cpu_write_owner(uint64_t arguments);

#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_export_t thread_native_bindings[2];
NTSTATUS NTAPI thread_get_context_entry(HANDLE handle, CONTEXT *context) UC_ABI(thread_get_context_entry);
NTSTATUS NTAPI thread_set_context_entry(HANDLE handle, CONTEXT *context) UC_ABI(thread_set_context_entry);
NTSTATUS NTAPI thread_get_context_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(thread_get_context_entry_syscall);
NTSTATUS NTAPI thread_set_context_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(thread_set_context_entry_syscall);
#elif !defined(_WIN64)
void thread_get_context_entry_abi64(void);
void thread_set_context_entry_abi64(void);
void thread_get_context_entry_syscall_abi64(void);
void thread_set_context_entry_syscall_abi64(void);
#endif
#endif
