#ifndef WINUC_WOW64_H
#define WINUC_WOW64_H
/* PE32 callers only. Native callers use the owning module's native prototype. */
#include <stdint.h>
#include <windows.h>
#include <winternl.h>
uint64_t wow64_ntdll_base(void);
NTSTATUS wow64_common_bind(uint64_t ntdll);
NTSTATUS wow64_trace_bind(uint64_t ntdll);
NTSTATUS wow64_memory_bind(uint64_t ntdll);
NTSTATUS wow64_continue(const void *target);
NTSTATUS wow64_get_thread_context(HANDLE thread, void *target);
NTSTATUS wow64_set_thread_context(HANDLE thread, const void *source);
NTSTATUS wow64_context_prepare(void *storage, DWORD flags, uint64_t xstate, void **target);
NTSTATUS wow64_query_memory(uint64_t address, MEMORY_BASIC_INFORMATION64 *information);
void wow64_memory_read(uint64_t address, void *bytes, uint64_t size);
void wow64_memory_write(uint64_t address, const void *bytes, uint64_t size);
NTSTATUS wow64_allocate_memory(uint64_t *base, uint64_t *size, DWORD type, DWORD protection);
NTSTATUS wow64_protect_memory(uint64_t *base, uint64_t *size, DWORD protection, DWORD *old_protection);
NTSTATUS wow64_free_memory(uint64_t *base, uint64_t *size, DWORD type);
NTSTATUS wow64_flush_instruction_cache(uint64_t base, uint64_t size);
#endif
