#ifndef UC_WIN_THREAD_INT_H
#define UC_WIN_THREAD_INT_H
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "backend/runtime/runtime.h"
#pragma clang diagnostic pop
/* Borrowed only while this Get/Set frame reads or writes the actual Uc owner. */
typedef struct thread_cpu_packet { runtime_cpu_state_t cpu; uint64_t debug[6]; } thread_cpu_packet_t;
/* Actual Uc owner ABI only; native callers use a synchronous call32 bridge. */
bool thread_cpu_read_owner(uint64_t handle, uint64_t output);
void thread_cpu_write_owner(uint64_t handle, uint64_t input, uint32_t flags);

#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_binding_t thread_native_bindings[3];
NTSTATUS NTAPI thread_create_entry(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, HANDLE process, thread_start_t start, PVOID parameter, ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *parameters) UC_ABI(thread_create_entry);
NTSTATUS NTAPI thread_get_context_entry(HANDLE handle, CONTEXT *context) UC_ABI(thread_get_context_entry);
NTSTATUS NTAPI thread_set_context_entry(HANDLE handle, CONTEXT *context) UC_ABI(thread_set_context_entry);
NTSTATUS NTAPI thread_create_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(thread_create_entry_syscall);
NTSTATUS NTAPI thread_get_context_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(thread_get_context_entry_syscall);
NTSTATUS NTAPI thread_set_context_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(thread_set_context_entry_syscall);
#elif !defined(_WIN64)
void thread_create_entry_abi64(void);
void thread_get_context_entry_abi64(void);
void thread_set_context_entry_abi64(void);
void thread_create_entry_syscall_abi64(void);
void thread_get_context_entry_syscall_abi64(void);
void thread_set_context_entry_syscall_abi64(void);
#endif
#endif
