#ifndef UC_WIN_TIME_INT_H
#define UC_WIN_TIME_INT_H
#include <stdint.h>
#include <stdatomic.h>

/* time_init writes the baselines once. Both machine modes update the same
 * aligned atomic view; storage belongs to time for the process lifetime. */
typedef struct time_state {
    uint64_t qpc_base, qpc_frequency, wall_base, uptime_base;
    _Alignas(8) _Atomic(uint64_t) offset;
    _Alignas(8) _Atomic(uint64_t) floor;
} time_state_t;
extern time_state_t g_time_state;

#include "h_time.h"
#include "backend/runtime/syscall.h"
#if defined(UC_WIN_NATIVE64)
extern api_binding_t time_native_bindings[4];
NTSTATUS NTAPI time_delay_entry(BOOLEAN alertable, PLARGE_INTEGER interval) UC_ABI(time_delay_entry);
NTSTATUS NTAPI time_system_time_entry(PLARGE_INTEGER time) UC_ABI(time_system_time_entry);
NTSTATUS NTAPI time_qpc_entry(PLARGE_INTEGER counter, PLARGE_INTEGER frequency) UC_ABI(time_qpc_entry);
BOOL NTAPI time_rtl_qpc_entry(LARGE_INTEGER *counter) UC_ABI(time_rtl_qpc_entry);
NTSTATUS NTAPI time_delay_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(time_delay_entry_syscall);
NTSTATUS NTAPI time_system_time_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(time_system_time_entry_syscall);
NTSTATUS NTAPI time_qpc_entry_syscall(SYSCALL_PARAMETERS) UC_ABI(time_qpc_entry_syscall);
#elif !defined(_WIN64)
void time_delay_entry_abi64(void);
void time_system_time_entry_abi64(void);
void time_qpc_entry_abi64(void);
void time_rtl_qpc_entry_abi64(void);
void time_delay_entry_syscall_abi64(void);
void time_system_time_entry_syscall_abi64(void);
void time_qpc_entry_syscall_abi64(void);
#endif
#endif
