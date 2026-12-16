/* Module-private native entry declarations; the binding storage has one HOST owner. */
#ifndef UC_WIN_REGISTRY_INT_H
#define UC_WIN_REGISTRY_INT_H
#include "registry.h"

#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_binding_t registry_native_bindings[1];
NTSTATUS NTAPI registry_query_value_entry(HANDLE key, PUNICODE_STRING name, ULONG info_class, PVOID output, ULONG length, PULONG returned) UC_ABI(registry_query_value_entry);
NTSTATUS NTAPI registry_query_value_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(registry_query_value_entry_syscall);
#elif !defined(_WIN64)
void registry_query_value_entry_abi64(void);
void registry_query_value_entry_syscall_abi64(void);
#endif
#endif
