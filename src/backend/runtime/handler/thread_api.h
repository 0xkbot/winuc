#ifndef WINUC_THREAD_API_H
#define WINUC_THREAD_API_H
#include <windows.h>
#include <winternl.h>

NTSYSAPI NTSTATUS NTAPI NtSuspendThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtResumeThread(HANDLE thread, PULONG previous_count);
NTSYSAPI NTSTATUS NTAPI NtGetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI NTSTATUS NTAPI NtSetContextThread(HANDLE thread, PCONTEXT context);
NTSYSAPI PVOID NTAPI RtlAddVectoredExceptionHandler(ULONG first, PVECTORED_EXCEPTION_HANDLER handler);

#endif
