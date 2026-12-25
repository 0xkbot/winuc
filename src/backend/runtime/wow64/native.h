#ifndef WINUC_WOW64_X64_H
#define WINUC_WOW64_X64_H
#include "runtime.h"
#include "backend/runtime/wow64/memory/region.h"

#define WOW64_CURRENT_PROCESS ((HANDLE)(LONG_PTR)-1)

extern NTSTATUS (NTAPI *wow64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
extern NTSTATUS (NTAPI *wow64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
extern NTSTATUS (NTAPI *wow64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
extern NTSTATUS (NTAPI *wow64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
extern NTSTATUS (NTAPI *wow64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
extern void (NTAPI *wow64_rtl_acquire_lock)(SRWLOCK *);
extern void (NTAPI *wow64_rtl_release_lock)(SRWLOCK *);
extern void * wow64_c_specific_handler;
extern NTSTATUS (NTAPI *wow64_nt_write_file)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID,
    PIO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER, PULONG);
extern NTSTATUS (NTAPI *wow64_nt_terminate_process)(HANDLE, NTSTATUS);
extern BOOL (NTAPI *wow64_rtl_query_performance_counter)(LARGE_INTEGER *);
void * wow64_ntdll_export(const char * name);
/* The process loader owns the image for the lifetime of its observer. */
const BYTE * wow64_ntdll_image(void);
void * wow64_native_alloc(uint64_t size);
void wow64_native_free(void * allocation);
NTSTATUS wow64_native_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t * amd64_code, uint64_t *failed_operation);
void wow64_native_context_initialize(uint32_t context_offset, uint32_t nx_cpu_offset,
    uint32_t nx_flags_offset, uint64_t xstate, runtime_cpu_segment_t * amd64_code);
void wow64_native_memory_handler_init(void);
void wow64_native_trace(const char *format, ...);
__declspec(noreturn) void wow64_native_failure(const char *format, ...);
__declspec(noreturn) void wow64_native_failure_status(const char *operation, NTSTATUS status);
const BYTE *wow64_native_tls_module(void);
extern WORD wow64_native_cs;
extern void (NTAPI *wow64_rtl_raise_status)(NTSTATUS);
bool wow64_context_veh_register(void);
/* AMD64 VEH 已认领的受管 NX。source 和本线程模块 TLS 只在此调用借用。 */
void wow64_context_capture_nx(CONTEXT *source, const BYTE *block);
ULONG wow64_context_length(void);
DWORD wow64_context_flags(void);
CONTEXT *wow64_context_initialize_storage(void *storage, DWORD flags);
void wow64_context_guest_export(const runtime_cpu_state_t *cpu, CONTEXT *target);
void wow64_context_cpu_read(runtime_cpu_state_t *cpu, const CONTEXT *source);
void *wow64_context_active_avx(CONTEXT *context);
/* Enter AMD64 GUEST on a prepared SDK target. Borrow cpu for NX output and work
 * from the active WoW64 ABI frame until HOST resumes. */
void wow64_context_run_guest(runtime_cpu_state_t *cpu, context_teb_views_t *views,
    gaddr_t *environment, const uint64_t *work, CONTEXT *target);
/* AMD64 GUEST operation completed normally. Return to its saved AMD64 HOST continuation. */
__declspec(noreturn) void wow64_context_return_host(void);
extern NTSTATUS (NTAPI *wow64_rtl_copy_context)(PCONTEXT, ULONG, PCONTEXT);

/* Fixed calls to PE32 HOST owners, on the original PE32-addressable stack. */
void * wow64_x86_alloc(uint64_t size);
void wow64_x86_free(void * allocation);
void wow64_x86_memory_release(gaddr_t address, uint64_t size);
void wow64_x86_cache_invalidate(gaddr_t address, uint64_t size);
void wow64_x86_cache_flush(void);
void wow64_x86_thread_suspend(HANDLE thread);
void wow64_x86_thread_resume(HANDLE thread);
void *wow64_x86_thread_uc(HANDLE thread);
void wow64_x86_thread_cpu_get(void *uc, runtime_cpu_state_t *cpu, uint64_t *debug);
void wow64_x86_thread_cpu_set(void *uc, const runtime_cpu_state_t *cpu, const uint64_t *debug);
#endif
