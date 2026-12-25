#ifndef WINUC_MEMORY_API_H
#define WINUC_MEMORY_API_H

#include <windows.h>
#include <winternl.h>

/* System prototypes shared by the handler entries and the signature generator. */
typedef enum _MEMORY_INFORMATION_CLASS {
    MemoryBasicInformation = 0,
} MEMORY_INFORMATION_CLASS;

WINBASEAPI PVOID WINAPI VirtualAlloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI PVOID WINAPI VirtualAllocFromApp(PVOID address, SIZE_T size, ULONG type, ULONG protect);
WINBASEAPI PVOID WINAPI VirtualAlloc2FromApp(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI BOOL WINAPI VirtualProtectFromApp(PVOID address, SIZE_T size, ULONG protect, PULONG previous);
NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemoryEx(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtProtectVirtualMemory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous);
NTSYSAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type);
NTSYSAPI NTSTATUS NTAPI NtFlushInstructionCache(HANDLE process, PVOID address, SIZE_T size);
NTSYSAPI NTSTATUS NTAPI NtQueryVirtualMemory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
WINBASEAPI PVOID WINAPI MapViewOfFile3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI PVOID WINAPI MapViewOfFile3FromApp(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
WINBASEAPI PVOID WINAPI MapViewOfFileFromApp(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size);
WINBASEAPI PVOID WINAPI MapViewOfFileNuma2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node);
WINBASEAPI BOOL WINAPI UnmapViewOfFile2(HANDLE process, PVOID address, ULONG flags);
WINBASEAPI BOOL WINAPI UnmapViewOfFileEx(PVOID address, ULONG flags);
NTSYSAPI NTSTATUS NTAPI NtMapViewOfSection(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
NTSYSAPI NTSTATUS NTAPI NtMapViewOfSectionEx(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSYSAPI NTSTATUS NTAPI NtUnmapViewOfSection(HANDLE process, PVOID address);
NTSYSAPI NTSTATUS NTAPI NtUnmapViewOfSectionEx(HANDLE process, PVOID address, ULONG flags);
NTSYSAPI NTSTATUS NTAPI NtWriteVirtualMemory(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written);

/* Ordinary and instruction entries shared by the carrier and native AMD64. */
#define MEMORY_NT_HANDLERS(X) \
    X(ALLOCATE_VIRTUAL_MEMORY, NtAllocateVirtualMemory, hook_ntdll_nt_allocate_virtual_memory, \
      (HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, \
       ULONG protect), 6, 2) \
    X(ALLOCATE_VIRTUAL_MEMORY_EX, NtAllocateVirtualMemoryEx, hook_ntdll_nt_allocate_virtual_memory_ex, \
      (HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, \
       MEM_EXTENDED_PARAMETER *parameters, ULONG count), 7, 3) \
    X(PROTECT_VIRTUAL_MEMORY, NtProtectVirtualMemory, hook_ntdll_nt_protect_virtual_memory, \
      (HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous), 5, 1) \
    X(FREE_VIRTUAL_MEMORY, NtFreeVirtualMemory, hook_ntdll_nt_free_virtual_memory, \
      (HANDLE process, PVOID *address, PSIZE_T size, ULONG type), 4, 0) \
    X(FLUSH_INSTRUCTION_CACHE, NtFlushInstructionCache, hook_ntdll_nt_flush_instruction_cache, \
      (HANDLE process, PVOID address, SIZE_T size), 3, 0) \
    X(QUERY_VIRTUAL_MEMORY, NtQueryVirtualMemory, hook_ntdll_nt_query_virtual_memory, \
      (HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, \
       SIZE_T length, PSIZE_T returned), 6, 2) \
    X(MAP_VIEW_OF_SECTION, NtMapViewOfSection, hook_ntdll_nt_map_view_of_section, \
      (HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, \
       PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect), 10, 6) \
    X(MAP_VIEW_OF_SECTION_EX, NtMapViewOfSectionEx, hook_ntdll_nt_map_view_of_section_ex, \
      (HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, \
       ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count), 9, 5) \
    X(UNMAP_VIEW_OF_SECTION, NtUnmapViewOfSection, hook_ntdll_nt_unmap_view_of_section, \
      (HANDLE process, PVOID address), 2, 0) \
    X(UNMAP_VIEW_OF_SECTION_EX, NtUnmapViewOfSectionEx, hook_ntdll_nt_unmap_view_of_section_ex, \
      (HANDLE process, PVOID address, ULONG flags), 3, 0) \
    X(WRITE_VIRTUAL_MEMORY, NtWriteVirtualMemory, hook_ntdll_nt_write_virtual_memory, \
      (HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written), 5, 1)

#endif
