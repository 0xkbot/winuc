/* Module-private native entry declarations; the binding storage has one HOST owner. */
#ifndef UC_WIN_PROCESS_INT_H
#define UC_WIN_PROCESS_INT_H
#include "process.h"

#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_binding_t process_native_bindings[1];
NTSTATUS NTAPI process_query_information_entry(HANDLE process, PROCESSINFOCLASS info_class, PVOID info, ULONG length, PULONG returned) UC_ABI(process_query_information_entry);
NTSTATUS NTAPI process_query_information_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(process_query_information_entry_syscall);
#elif !defined(_WIN64)
void process_init_abi64(void);
void process_query_information_entry_abi64(void);
void process_query_information_entry_syscall_abi64(void);
#endif
#endif
