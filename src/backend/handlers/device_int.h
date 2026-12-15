/* Module-private native entry declarations; the binding storage has one HOST owner. */
#ifndef UC_WIN_DEVICE_INT_H
#define UC_WIN_DEVICE_INT_H
#include "device.h"

#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_binding_t device_native_bindings[1];
NTSTATUS NTAPI device_io_control_entry(HANDLE file, HANDLE event, device_io_apc_t apc, PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input, ULONG input_length, PVOID output, ULONG output_length) UC_ABI(device_io_control_entry);
NTSTATUS NTAPI device_io_control_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(device_io_control_entry_syscall);
#elif !defined(_WIN64)
void device_io_control_entry_abi64(void);
void device_io_control_entry_syscall_abi64(void);
#endif
#endif
