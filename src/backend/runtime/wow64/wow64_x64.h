#ifndef WINUC_WOW64_X64_H
#define WINUC_WOW64_X64_H
#include "wow64.h"

#define WOW64_CURRENT_PROCESS ((HANDLE)(LONG_PTR)-1)

extern NTSTATUS (NTAPI *wow64_nt_query_vm)(HANDLE, PVOID, ULONG, PVOID, SIZE_T, PSIZE_T);
extern NTSTATUS (NTAPI *wow64_nt_allocate_vm)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
extern NTSTATUS (NTAPI *wow64_nt_protect_vm)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
extern NTSTATUS (NTAPI *wow64_nt_free_vm)(HANDLE, PVOID *, PSIZE_T, ULONG);
extern NTSTATUS (NTAPI *wow64_nt_flush_icache)(HANDLE, PVOID, SIZE_T);
extern void (NTAPI *wow64_rtl_acquire_lock)(SRWLOCK *);
extern void (NTAPI *wow64_rtl_release_lock)(SRWLOCK *);
extern void * wow64_c_specific_handler;
void * wow64_ntdll_export(const char * name);
/* The process loader owns the image for the lifetime of its observer. */
const BYTE * wow64_ntdll_image(void);
bool wow64_native_region_lookup(gaddr_t address, region_info_t * out);

/* Fixed calls to PE32 HOST owners, on the original PE32-addressable stack. */
void * wow64_x86_alloc(uint64_t size);
void wow64_x86_free(void * allocation);
__declspec(noreturn) void wow64_x86_failure(const char * operation, NTSTATUS status);
#endif
