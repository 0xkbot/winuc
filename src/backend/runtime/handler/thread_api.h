#ifndef WINUC_THREAD_API_H
#define WINUC_THREAD_API_H
#include <windows.h>
#include <winternl.h>

NTSYSAPI NTSTATUS NTAPI NtSuspendThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtResumeThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtGetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI NTSTATUS NTAPI NtSetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);

/* Ordinary and instruction entries shared by the carrier and native AMD64. */
#define THREAD_NT_HANDLERS(X) \
    X(SUSPEND_THREAD, NtSuspendThread, hook_ntdll_nt_suspend_thread, \
      (HANDLE thread, PULONG previous_count), 2, 0) \
    X(RESUME_THREAD, NtResumeThread, hook_ntdll_nt_resume_thread, \
      (HANDLE thread, PULONG previous_count), 2, 0) \
    X(GET_CONTEXT_THREAD, NtGetContextThread, hook_ntdll_nt_get_context_thread, \
      (HANDLE thread, PCONTEXT context), 2, 0) \
    X(SET_CONTEXT_THREAD, NtSetContextThread, hook_ntdll_nt_set_context_thread, \
      (HANDLE thread, PCONTEXT context), 2, 0)

#endif
