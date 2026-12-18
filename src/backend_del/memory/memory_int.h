/* memory 私有：固定 NT 薄入口与 HOST 所有的唯一绑定数组。 */
#ifndef UC_WIN_MEMORY_INT_H
#define UC_WIN_MEMORY_INT_H
#include "memory.h"
#include "backend/runtime/syscall.h"

/* GUEST 原调用已完成、无项目锁/VEH；参数借用至同步 HOST 操作返回。 */
bool memory_commit_protection_guest(gaddr_t base, uint64_t size, DWORD protection) UC_ABI(memory_commit_protection_guest);
bool memory_add_mapped_guest(gaddr_t base, uint64_t size) UC_ABI(memory_add_mapped_guest);
/* 实际 MEM_RELEASE 已成功；一次 HOST 调用移除脚本归属与 region。 */
void memory_release_guest(gaddr_t base, uint64_t size) UC_ABI(memory_release_guest);
/* GUEST 实际写入/内存变更已完成；同步 HOST 发布翻译失效，不访问 Uc。 */
void memory_cache_invalidate_guest(gaddr_t base, uint64_t size) UC_ABI(memory_cache_invalidate_guest);
void memory_cache_flush_guest(void) UC_ABI(memory_cache_flush_guest);

/* 原调用已返回，本次 handler/线程，无项目锁/VEH；完整地址与长度只借用至返回。
 * HOST 拥有本次文件/缓冲，所有 GUEST ABI 同步切换该所有者；实际失败终止。 */
void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success) UC_ABI(memory_archive_write);

#define MEMORY_NT_BINDINGS(X) \
    X(FLUSH, flush, "NtFlushInstructionCache", memory_nt_flush_instruction_cache, \
      (HANDLE process, PVOID address, SIZE_T size), (process, address, size)) \
    X(ALLOCATE, allocate, "NtAllocateVirtualMemory", memory_nt_allocate_virtual_memory, \
      (HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect), \
      (process, address, zero_bits, size, type, protect)) \
    X(ALLOCATE_EX, allocate_ex, "NtAllocateVirtualMemoryEx", memory_nt_allocate_virtual_memory_ex, \
      (HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count), \
      (process, address, size, type, protect, parameters, count)) \
    X(PROTECT, protect, "NtProtectVirtualMemory", memory_nt_protect_virtual_memory, \
      (HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous), \
      (process, address, size, protect, previous)) \
    X(FREE, free, "NtFreeVirtualMemory", memory_nt_free_virtual_memory, \
      (HANDLE process, PVOID *address, PSIZE_T size, ULONG type), \
      (process, address, size, type)) \
    X(QUERY, query, "NtQueryVirtualMemory", memory_nt_query_virtual_memory, \
      (HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned), \
      (process, address, info_class, info, length, returned)) \
    X(MAP, map, "NtMapViewOfSection", memory_nt_map_view_of_section, \
      (HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, \
       PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect), \
      (section, process, address, zero_bits, commit_size, offset, view_size, inherit, type, protect)) \
    X(MAP_EX, map_ex, "NtMapViewOfSectionEx", memory_nt_map_view_of_section_ex, \
      (HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, \
       MEM_EXTENDED_PARAMETER *parameters, ULONG count), \
      (section, process, address, offset, view_size, type, protect, parameters, count)) \
    X(UNMAP, unmap, "NtUnmapViewOfSection", memory_nt_unmap_view_of_section, \
      (HANDLE process, PVOID address), (process, address)) \
    X(UNMAP_EX, unmap_ex, "NtUnmapViewOfSectionEx", memory_nt_unmap_view_of_section_ex, \
      (HANDLE process, PVOID address, ULONG flags), (process, address, flags)) \
    X(WRITE, write, "NtWriteVirtualMemory", memory_nt_write_virtual_memory, \
      (HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written), \
      (process, address, buffer, size, written))

typedef enum memory_binding_index {
#define MEMORY_INDEX(id, symbol, name, implementation, parameters, arguments) MEMORY_BINDING_##id,
    MEMORY_NT_BINDINGS(MEMORY_INDEX)
#undef MEMORY_INDEX
    MEMORY_BINDING_COUNT
} memory_binding_index_t;

#if defined(UC_WIN_NATIVE64)
extern api_export_t memory_nt_bindings[MEMORY_BINDING_COUNT];
#define MEMORY_ENTRY(id, symbol, name, implementation, parameters, arguments) \
    NTSTATUS NTAPI memory_entry_##symbol parameters UC_ABI(memory_entry_##symbol); \
    NTSTATUS NTAPI memory_entry_##symbol##_syscall(SYSCALL_PARAMETERS) UC_ABI(memory_entry_##symbol##_syscall);
    MEMORY_NT_BINDINGS(MEMORY_ENTRY)
#undef MEMORY_ENTRY
#elif !defined(_WIN64)
#define MEMORY_ENTRY(id, symbol, name, implementation, parameters, arguments) \
    void memory_entry_##symbol##_abi64(void); \
    void memory_entry_##symbol##_syscall_abi64(void);
    MEMORY_NT_BINDINGS(MEMORY_ENTRY)
#undef MEMORY_ENTRY
#endif
#endif
