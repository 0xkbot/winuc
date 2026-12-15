/* Module-private native entry declarations; the binding storage has one HOST owner. */
#ifndef UC_WIN_SYSTEM_INT_H
#define UC_WIN_SYSTEM_INT_H
#include "system.h"

#if defined(UC_WIN_NATIVE64)
extern api_binding_t system_native_bindings[2];
NTSTATUS NTAPI system_query_information_entry(SYSTEM_INFORMATION_CLASS info_class, PVOID info, ULONG length, PULONG returned) UC_ABI(system_query_information_entry);
NTSTATUS NTAPI system_query_information_ex_entry(SYSTEM_INFORMATION_CLASS info_class, PVOID input, ULONG input_length, PVOID info, ULONG length, PULONG returned) UC_ABI(system_query_information_ex_entry);
#elif !defined(_WIN64)
void system_query_information_entry_abi64(void);
void system_query_information_ex_entry_abi64(void);
#endif
#endif
