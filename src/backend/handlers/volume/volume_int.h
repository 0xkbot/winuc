/* Module-private native entry declarations; the binding storage has one HOST owner. */
#ifndef UC_WIN_VOLUME_INT_H
#define UC_WIN_VOLUME_INT_H
#include "volume.h"

#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_binding_t volume_native_bindings[1];
NTSTATUS NTAPI volume_query_information_entry(HANDLE file, PIO_STATUS_BLOCK status, PVOID output, ULONG length, ULONG info_class) UC_ABI(volume_query_information_entry);
NTSTATUS NTAPI volume_query_information_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(volume_query_information_entry_syscall);
#elif !defined(_WIN64)
void volume_query_information_entry_abi64(void);
void volume_query_information_entry_syscall_abi64(void);
#endif
#endif
