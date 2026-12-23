/* Concrete imports consumed by the native NT handlers and their same-ABI
 * time/hardware helpers. Context owns its earlier imports, including NtClose,
 * NtCompareObjects, NtGet/SetContextThread and the extended CONTEXT routines. */
#define API_NATIVE_IMPORTS(X) \
    X(NtAllocateVirtualMemory) X(NtAllocateVirtualMemoryEx) \
    X(NtDelayExecution) X(NtFlushInstructionCache) X(NtFreeVirtualMemory) \
    X(NtMapViewOfSection) X(NtMapViewOfSectionEx) X(NtProtectVirtualMemory) \
    X(NtQueryKey) X(NtQueryPerformanceCounter) X(NtQuerySystemInformationEx) \
    X(NtQueryValueKey) X(NtResumeThread) X(NtSuspendThread) \
    X(NtUnmapViewOfSection) X(NtUnmapViewOfSectionEx) \
    X(NtWriteFile) X(NtWriteVirtualMemory) \
    X(RtlDosPathNameToNtPathName_U_WithStatus) \
    X(RtlMultiByteToUnicodeN) X(RtlUnicodeToMultiByteN) \
    X(_snwprintf) X(_wcsicmp) X(_wcsnicmp) \
    X(wcscpy) X(wcslen) X(wcschr) X(wcscat) X(strlen) \
    X(NtCreateFile) X(NtDeviceIoControlFile) X(NtQueryInformationProcess) \
    X(NtQuerySystemInformation) X(NtQuerySystemTime) \
    X(NtQueryVolumeInformationFile) X(RtlFreeUnicodeString)

/* These SDK declarations produce direct calls. The linker entry only jumps to
 * the same actual import slot; parameters, frame and return stay with the ABI. */
#define API_NATIVE_DIRECT_IMPORTS(X) \
    X(NtClose) X(NtCreateFile) X(NtDeviceIoControlFile) \
    X(NtQueryInformationProcess) X(NtQuerySystemInformation) \
    X(NtQuerySystemTime) X(NtQueryVolumeInformationFile) X(RtlFreeUnicodeString) \
    X(wcscpy) X(wcslen) X(wcschr) X(wcscat) X(strlen)
