#ifndef WINUC_WOW64_H
#define WINUC_WOW64_H
#include "../memory/memory.h"
#include "../context/context.h"

#if !defined(_WIN64)
/* TEB32.WowTebOffset is a signed displacement to this thread's TEB64. */
static inline gaddr_t wow64_teb64_address(gaddr_t teb32)
{
    LONG offset = 0;
    __builtin_memcpy(&offset, (const BYTE *)(uintptr_t)teb32 + 0x0fdc, sizeof(offset));
    return (gaddr_t)((int64_t)teb32 + offset);
}

/* PE32 HOST calls on its existing stack. The AMD64 functions borrow outputs
 * only for this call; VM operations report the actual NT status. */
void wow64_init(void);
/* The x86 owner provides the module-relative TLS slot and receives the real
 * AMD64 code segment for CPU attach. */
void wow64_context_initialize(uint32_t slot_offset, uint64_t xstate, runtime_cpu_segment_t * amd64_code);
void wow64_context_run(runtime_cpu_state_t * cpu, context_teb_views_t * views, gaddr_t * environment);
void wow64_context_run_x86(runtime_cpu_state_t * cpu, context_teb_views_t * views,
    gaddr_t * environment, const CONTEXT * target);
/* Borrows the original PE32 HOST frame while the normal native continuation is active. */
runtime_cpu_state_t * wow64_context_cpu(gaddr_t environment);
__declspec(noreturn) void wow64_context_landing_x86(void);
/* Borrow the fault facts and CPU from the active HOST frame for this switch. */
void wow64_context_raise(runtime_cpu_state_t * cpu, context_teb_views_t * views,
    gaddr_t * environment, const EXCEPTION_RECORD64 * record, bool first);
/* Interpret one access of up to eight bytes in the current TEB64. The first isolated-field access
 * acquires the same native environment used for subsequent GUEST execution. */
uint64_t wow64_context_teb_read(context_teb_views_t * views, gaddr_t * environment, unsigned offset, unsigned size);
void wow64_context_teb_write(context_teb_views_t * views, gaddr_t * environment, unsigned offset, unsigned size, uint64_t value);
void wow64_context_close(gaddr_t environment);
NTSTATUS wow64_query_memory(gaddr_t address, MEMORY_BASIC_INFORMATION64 * information);
NTSTATUS wow64_allocate_memory(gaddr_t * base, uint64_t * size, DWORD type, DWORD protection);
NTSTATUS wow64_protect_memory(gaddr_t * base, uint64_t * size, DWORD protection, DWORD * old);
NTSTATUS wow64_free_memory(gaddr_t * base, uint64_t * size, DWORD type);
NTSTATUS wow64_flush_instruction_cache(gaddr_t address, uint64_t size);
void wow64_memory_read(gaddr_t address, void * bytes, uint64_t size);
void wow64_memory_write(gaddr_t address, const void * bytes, uint64_t size);
void wow64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t * compare, const runtime_atomic_value_t * value,
    runtime_atomic_value_t * observed);
/* A nonzero temporary protection applies within the native SEH frame.
 * UNAVAILABLE means copying has not started. */
memory_copy_result_t wow64_memory_copy(gaddr_t address, void * bytes, uint64_t size,
    bool write, DWORD temporary);
#endif
#endif
