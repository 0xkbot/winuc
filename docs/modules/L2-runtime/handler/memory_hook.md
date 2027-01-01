# 内存 API 与写入归档

本页定义 `src/backend/runtime/handler/memory_hook.c` 的内存 API 干预、流程和完整声明。内存协作接口归 `memory/memory.h`，API 登记接口归 `api/registration.h`，同原型入口和本帧辅助类型由本文件私有持有；所属共同边界见 [handler 共同边界](handler.md)。

## 用途与登记接口

内存 handler 消费 Windows 的实际操作结果，向 runtime 的 region、脚本 reservation 与缓存模块提交效果；调用和资源时序见[控制流图](#内存函数控制流交接图)。loader 构造和公开 UC 接口仍在各自调用方的上下文中执行。原目标与静态登记遵循[共同边界](handler.md)，由实际 ABI 所属定义项的 `function->target` 取得。

具体导出与 handler 的对应关系见[导出名称记录](#导出名称记录)。导出入口为跳转桩时，仍以该入口地址绑定。Zw* 与 Nt* 为 ntdll 同址别名，经 [api_match_address](../api.md#注册与填表) 命中同一导出函数项；[syscall 监控](../api.md#同原型-hook-完成一次调用)按实际服务号查询，必要参数适配归实际 ABI 调用点，并进入同一 handler；不以函数地址匹配服务号。

`memory_hook.c` 按产品的承载 ABI 编译。PE32 的 AMD64 原生 ntdll 在 `wow64/handler/memory_hook.c` 登记本篇的十一项 NT 入口。两处入口按实际原型解释参数、输出和 `SIZE_T`，内部地址与范围保持 `gaddr_t` 和 `uint64_t`。syscall 在实际 ABI 调用点消费原参数并进入该 ABI 的同一 handler。同一受监控 API 的分配、NX、输出、日志及归档在该 handler 的实际 GUEST 调用帧完成。

### 内存职责

```mermaid
flowchart LR
    api[Windows 分配 / 改权 / 释放 / 映射 / 查询] --> hook[同原型内存 HOOK：直接调用与结果消费]
    hook --> region[region：guest 归属 / 可见 X]
    windows[Windows：提交 / R/W / guard / 文件与 section] --> guest[guest 实际访问语义]
    region --> guest
    module[普通模块自身写入与改权] --> windows
```

登记来源与取指归属归 [region](../memory/region.md#归属与登记)，缓存发布契约归[变更失效发布](../memory/memory.md#变更失效发布)。

PE32 的 AMD64 handler 用本进程原生 ntdll 的实际 NT 原型调用系统。改权与映射按本位数的系统区段处理，region 在同一次调用中按实际范围分表。低表更新交 PE32 持有者，高表更新由 AMD64 持有者完成。翻译缓存的失效和脚本 reservation 的释放经固定 ABI 交给 PE32 持有者，地址和长度保留完整宽度。系统操作及 GUEST 内容访问在项目锁外执行。

```c
/* wow64/handler/memory_hook.c。AMD64 HOST 初始化，在绑定本进程原生 ntdll 后调用。 */
void wow64_amd64_memory_handler_init(void);
```

## 实际同原型 API 入口

```c
/* memory_hook.c 文件私有入口，按当前构建的 Windows ABI 调用。 */
static LPVOID WINAPI hook_kernel32_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID WINAPI hook_kernelbase_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID WINAPI hook_kernel32_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID WINAPI hook_kernel32_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node);
static LPVOID WINAPI hook_kernelbase_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node);
static BOOL WINAPI hook_kernel32_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL WINAPI hook_kernelbase_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL WINAPI hook_kernel32_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL WINAPI hook_kernelbase_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL WINAPI hook_kernel32_virtual_free(LPVOID address, SIZE_T size, DWORD type);
static BOOL WINAPI hook_kernelbase_virtual_free(LPVOID address, SIZE_T size, DWORD type);
static BOOL WINAPI hook_kernel32_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type);
static BOOL WINAPI hook_kernelbase_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type);
static BOOL WINAPI hook_kernel32_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size);
static BOOL WINAPI hook_kernelbase_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size);
static SIZE_T WINAPI hook_kernel32_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static SIZE_T WINAPI hook_kernelbase_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static SIZE_T WINAPI hook_kernel32_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static SIZE_T WINAPI hook_kernelbase_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static PVOID WINAPI hook_kernelbase_virtual_alloc2(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static PVOID WINAPI hook_kernelbase_virtual_alloc_from_app(PVOID address, SIZE_T size, ULONG type, ULONG protect);
static PVOID WINAPI hook_kernelbase_virtual_alloc2_from_app(HANDLE process, PVOID address, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static BOOL WINAPI hook_kernelbase_virtual_protect_from_app(PVOID address, SIZE_T size, ULONG protect, PULONG previous);
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
static NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous);
static NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory(HANDLE process, PVOID *address, PSIZE_T size, ULONG type);
static NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache(HANDLE process, PVOID address, SIZE_T size);
static NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
static LPVOID WINAPI hook_kernel32_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size);
static LPVOID WINAPI hook_kernelbase_map_view_of_file(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size);
static LPVOID WINAPI hook_kernel32_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address);
static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address);
static LPVOID WINAPI hook_kernel32_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node);
static LPVOID WINAPI hook_kernelbase_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node);
static BOOL WINAPI hook_kernel32_unmap_view_of_file(LPCVOID address);
static BOOL WINAPI hook_kernelbase_unmap_view_of_file(LPCVOID address);
static PVOID WINAPI hook_kernelbase_map_view_of_file3(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static PVOID WINAPI hook_kernelbase_map_view_of_file3_from_app(HANDLE mapping, HANDLE process, PVOID address, ULONG64 offset, SIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static PVOID WINAPI hook_kernelbase_map_view_of_file_from_app(HANDLE mapping, ULONG access, ULONG64 offset, SIZE_T size);
static PVOID WINAPI hook_kernelbase_map_view_of_file_numa2(HANDLE mapping, HANDLE process, ULONG64 offset, PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node);
static BOOL WINAPI hook_kernelbase_unmap_view_of_file2(HANDLE process, PVOID address, ULONG flags);
static BOOL WINAPI hook_kernelbase_unmap_view_of_file_ex(PVOID address, ULONG flags);
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
static NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section(HANDLE process, PVOID address);
static NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex(HANDLE process, PVOID address, ULONG flags);
static BOOL WINAPI hook_kernel32_write_process_memory(HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written);
static BOOL WINAPI hook_kernelbase_write_process_memory(HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written);
static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written);
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_instruction(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_allocate_virtual_memory_ex_instruction(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_protect_virtual_memory_instruction(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_free_virtual_memory_instruction(HANDLE process, PVOID *address, PSIZE_T size, ULONG type);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_flush_instruction_cache_instruction(HANDLE process, PVOID address, SIZE_T size);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_query_virtual_memory_instruction(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_instruction(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_map_view_of_section_ex_instruction(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_instruction(HANDLE process, PVOID address);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_unmap_view_of_section_ex_instruction(HANDLE process, PVOID address, ULONG flags);
static __attribute__((used, naked)) NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory_instruction(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written);
```

`memory_api.h` 交付承载 ABI 和 PE32 内 AMD64 共用的 NT 声明。两个实现单元分别展开该声明，交付自己的普通定义、原目标访问函数、指令入口和 syscall 定义。实际 ABI 的主体通过下列原目标访问函数在当前 GUEST 帧调用普通定义绑定的原目标。指令入口的机器槽数由同一声明给出。 [共享登记规则](api_exports.md#同时干预普通-nt-调用和直接-syscall)

```c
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

API_NT_HANDLERS(MEMORY_NT_HANDLERS);
static inline __typeof__(&NtAllocateVirtualMemory) hook_ntdll_nt_allocate_virtual_memory_original(void);
static inline __typeof__(&NtAllocateVirtualMemoryEx) hook_ntdll_nt_allocate_virtual_memory_ex_original(void);
static inline __typeof__(&NtProtectVirtualMemory) hook_ntdll_nt_protect_virtual_memory_original(void);
static inline __typeof__(&NtFreeVirtualMemory) hook_ntdll_nt_free_virtual_memory_original(void);
static inline __typeof__(&NtFlushInstructionCache) hook_ntdll_nt_flush_instruction_cache_original(void);
static inline __typeof__(&NtQueryVirtualMemory) hook_ntdll_nt_query_virtual_memory_original(void);
static inline __typeof__(&NtMapViewOfSection) hook_ntdll_nt_map_view_of_section_original(void);
static inline __typeof__(&NtMapViewOfSectionEx) hook_ntdll_nt_map_view_of_section_ex_original(void);
static inline __typeof__(&NtUnmapViewOfSection) hook_ntdll_nt_unmap_view_of_section_original(void);
static inline __typeof__(&NtUnmapViewOfSectionEx) hook_ntdll_nt_unmap_view_of_section_ex_original(void);
static inline __typeof__(&NtWriteVirtualMemory) hook_ntdll_nt_write_virtual_memory_original(void);
```

### 导出名称记录

kernel32 与 kernelbase 的同名导出各保留导出名称与普通定义。真实地址不同的入口各自从所属 DLL 的普通定义取得原函数，再进入下表的共享处理函数。同址及可解析转发沿 API 索引选择实际目标的绑定。kernelbase 独有的导出（VirtualAlloc2、VirtualAllocFromApp、VirtualAlloc2FromApp、VirtualProtectFromApp、MapViewOfFile3、MapViewOfFile3FromApp、MapViewOfFileFromApp、MapViewOfFileNuma2、UnmapViewOfFile2、UnmapViewOfFileEx）以及 ntdll 的 Nt*/Zw* 导出各由本页同名 handler 处理。

| 导出名称记录（两模块） | 共享处理函数 |
|---|---|
| kernel32!VirtualAlloc、kernelbase!VirtualAlloc | memory_virtual_alloc |
| kernel32!VirtualAllocEx、kernelbase!VirtualAllocEx | memory_virtual_alloc_ex |
| kernel32!VirtualAllocExNuma、kernelbase!VirtualAllocExNuma | memory_virtual_alloc_ex_numa |
| kernel32!VirtualProtect、kernelbase!VirtualProtect | memory_virtual_protect |
| kernel32!VirtualProtectEx、kernelbase!VirtualProtectEx | memory_virtual_protect_ex |
| kernel32!VirtualFree、kernelbase!VirtualFree | memory_virtual_free |
| kernel32!VirtualFreeEx、kernelbase!VirtualFreeEx | memory_virtual_free_ex |
| kernel32!FlushInstructionCache、kernelbase!FlushInstructionCache | memory_flush_instruction_cache |
| kernel32!VirtualQuery、kernelbase!VirtualQuery | memory_virtual_query |
| kernel32!VirtualQueryEx、kernelbase!VirtualQueryEx | memory_virtual_query_ex |
| kernel32!MapViewOfFile、kernelbase!MapViewOfFile | memory_map_view_of_file |
| kernel32!MapViewOfFileEx、kernelbase!MapViewOfFileEx | memory_map_view_of_file_ex |
| kernel32!MapViewOfFileExNuma、kernelbase!MapViewOfFileExNuma | memory_map_view_of_file_ex_numa |
| kernel32!UnmapViewOfFile、kernelbase!UnmapViewOfFile | memory_unmap_view_of_file |
| kernel32!WriteProcessMemory、kernelbase!WriteProcessMemory | memory_write_process_memory |

### 函数指针声明（memory_hook.c）

```c
typedef __typeof__(&VirtualAlloc) virtual_alloc_t;
typedef __typeof__(&VirtualAllocEx) virtual_alloc_ex_t;
typedef __typeof__(&VirtualAllocExNuma) virtual_alloc_ex_numa_t;
typedef PVOID(WINAPI *virtual_alloc_from_app_t)(PVOID, SIZE_T, ULONG, ULONG);
typedef PVOID(WINAPI *virtual_alloc2_t)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *virtual_alloc2_from_app_t)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef __typeof__(&VirtualProtect) virtual_protect_t;
typedef __typeof__(&VirtualProtectEx) virtual_protect_ex_t;
typedef BOOL(WINAPI *virtual_protect_from_app_t)(PVOID, SIZE_T, ULONG, PULONG);
typedef __typeof__(&VirtualFree) virtual_free_t;
typedef __typeof__(&VirtualFreeEx) virtual_free_ex_t;
typedef __typeof__(&FlushInstructionCache) flush_instruction_cache_t;
typedef __typeof__(&VirtualQuery) virtual_query_t;
typedef __typeof__(&VirtualQueryEx) virtual_query_ex_t;
typedef __typeof__(&MapViewOfFile) map_view_of_file_t;
typedef __typeof__(&MapViewOfFileEx) map_view_of_file_ex_t;
typedef __typeof__(&MapViewOfFileExNuma) map_view_of_file_ex_numa_t;
typedef PVOID(WINAPI *map_view_of_file_from_app_t)(HANDLE, ULONG, ULONG64, SIZE_T);
typedef PVOID(WINAPI *map_view_of_file3_t)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                           MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *map_view_of_file3_from_app_t)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                                    MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *map_view_of_file_numa2_t)(HANDLE, HANDLE, ULONG64, PVOID, SIZE_T, ULONG, ULONG, ULONG);
typedef __typeof__(&UnmapViewOfFile) unmap_view_of_file_t;
typedef BOOL(WINAPI *unmap_view_of_file_ex_t)(PVOID, ULONG);
typedef BOOL(WINAPI *unmap_view_of_file2_t)(HANDLE, PVOID, ULONG);
typedef __typeof__(&WriteProcessMemory) write_process_memory_t;
```

### 同名普通定义的位置

同名项在 kernel32 表中从首项开始，kernelbase 的专有项在同名项之前。实际入口按所属表引用对应静态定义。

```c
enum {
    MEMORY_VIRTUAL_ALLOC,
    MEMORY_VIRTUAL_ALLOC_EX,
    MEMORY_VIRTUAL_ALLOC_EX_NUMA,
    MEMORY_VIRTUAL_PROTECT,
    MEMORY_VIRTUAL_PROTECT_EX,
    MEMORY_VIRTUAL_FREE,
    MEMORY_VIRTUAL_FREE_EX,
    MEMORY_FLUSH_INSTRUCTION_CACHE,
    MEMORY_VIRTUAL_QUERY,
    MEMORY_VIRTUAL_QUERY_EX,
    MEMORY_MAP_VIEW_OF_FILE,
    MEMORY_MAP_VIEW_OF_FILE_EX,
    MEMORY_MAP_VIEW_OF_FILE_EX_NUMA,
    MEMORY_UNMAP_VIEW_OF_FILE,
    MEMORY_WRITE_PROCESS_MEMORY,
    MEMORY_SHARED_EXPORTS,
};

enum {
    KERNELBASE_VIRTUAL_ALLOC2,
    KERNELBASE_VIRTUAL_ALLOC_FROM_APP,
    KERNELBASE_VIRTUAL_ALLOC2_FROM_APP,
    KERNELBASE_VIRTUAL_PROTECT_FROM_APP,
    KERNELBASE_MAP_VIEW_OF_FILE3,
    KERNELBASE_MAP_VIEW_OF_FILE3_FROM_APP,
    KERNELBASE_MAP_VIEW_OF_FILE_FROM_APP,
    KERNELBASE_MAP_VIEW_OF_FILE_NUMA2,
    KERNELBASE_UNMAP_VIEW_OF_FILE2,
    KERNELBASE_UNMAP_VIEW_OF_FILE_EX,
    KERNELBASE_MEMORY_FIRST,
};
static api_export_define_t kernel32_exports[MEMORY_SHARED_EXPORTS];
static api_export_define_t kernelbase_exports[KERNELBASE_MEMORY_FIRST + MEMORY_SHARED_EXPORTS];
```

### 两模块共源处理

共享处理接收本次入口取得的原函数及原实参。它消费真实调用的结果并在实际返回前完成各自的内存干预。原函数类型来自 Windows SDK，借用期限为本次调用帧。

```c
static LPVOID memory_virtual_alloc(virtual_alloc_t original,
    LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID memory_virtual_alloc_ex(virtual_alloc_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID memory_virtual_alloc_ex_numa(virtual_alloc_ex_numa_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node);
static BOOL memory_virtual_protect(virtual_protect_t original,
    LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL memory_virtual_protect_ex(virtual_protect_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL memory_virtual_free(virtual_free_t original,
    LPVOID address, SIZE_T size, DWORD type);
static BOOL memory_virtual_free_ex(virtual_free_ex_t original,
    HANDLE process, LPVOID address, SIZE_T size, DWORD type);
static BOOL memory_flush_instruction_cache(flush_instruction_cache_t original,
    HANDLE process, LPCVOID address, SIZE_T size);
static SIZE_T memory_virtual_query(virtual_query_t original,
    LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static SIZE_T memory_virtual_query_ex(virtual_query_ex_t original,
    HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static LPVOID memory_map_view_of_file(map_view_of_file_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size);
static LPVOID memory_map_view_of_file_ex(map_view_of_file_ex_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address);
static LPVOID memory_map_view_of_file_ex_numa(map_view_of_file_ex_numa_t original,
    HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node);
static BOOL memory_unmap_view_of_file(unmap_view_of_file_t original,
    LPCVOID address);
static BOOL memory_write_process_memory(write_process_memory_t original,
    HANDLE process, LPVOID address, LPCVOID buffer, SIZE_T size, SIZE_T *written);
```

## 内存函数控制流交接图

```mermaid
flowchart TD
    ENTRY[GUEST：实际模块的同原型入口取本次绑定] --> CALL[GUEST：共享处理按原参数调用原函数]
    CALL --> RESULT{实际结果}
    RESULT -->|失败| RETURN[保留原返回值与错误值]
    RESULT -->|异常| UNWIND[Windows 分派与展开]
    RESULT -->|成功| KIND{操作}
    KIND -->|分配| ALLOC[memory_commit_allocation：撤 X、登记及失效发布]
    KIND -->|改权| PROTECT[memory_commit_protection：撤 X、更新元数据并修正旧保护]
    KIND -->|查询| QUERY[memory_query_view：修正 Protect / AllocationProtect / RegionSize]
    KIND -->|映射| MAP[memory_commit_mapping：按实际保护撤 X 并登记]
    KIND -->|release| FREE[memory_release：撤销脚本归属、移除 region]
    KIND -->|解除映射| UNMAP[region_remove]
    KIND -->|decommit| DECOMMIT[保留 region 与 reservation]
    ALLOC --> INVALIDATE[发布实际范围缓存失效]
    PROTECT --> INVALIDATE
    MAP --> INVALIDATE
    FREE --> INVALIDATE
    UNMAP --> INVALIDATE
    DECOMMIT --> INVALIDATE
    INVALIDATE --> LOG[记录实际干预并返回原结果]
    QUERY --> RETURN
    KIND -->|本进程 FlushInstructionCache| FLUSH[runtime_cache_flush 发布范围或全清事件]
    FLUSH --> RETURN
    LOG --> RETURN
```

```mermaid
flowchart TD
    WRITE[GUEST WriteProcessMemory / NtWriteVirtualMemory] --> ORIGINAL[原 Windows 写入 API]
    ORIGINAL -->|异常| BEFORE[Windows 原帧分派与展开；不开始归档]
    ORIGINAL -->|正常返回，成功或失败| SELF{本进程？}
    SELF -->|是| INVALIDATE[runtime_cache_invalidate：请求范围]
    SELF -->|否，size 大于 0x100| ARCHIVE[memory_archive_write]
    SELF -->|否，size 不大于 0x100| RETURN[原 BOOL / NTSTATUS 返回]
    ARCHIVE --> NAME[查询目标映像名，取得路径与缓冲]
    NAME --> FILE[创建 dumps 文件，取得文件句柄]
    FILE --> WRITEFILE[按请求 size 从源 buffer 写入文件]
    WRITEFILE --> CLEAN[关闭句柄、记录路径；finally 释放 chunk / path / name_buffer]
    WRITEFILE -->|普通源读取异常| EXCLEAN[finally 关闭仍持有的文件句柄，释放 chunk / path / name_buffer]
    EXCLEAN --> UNWIND[继续 Windows 原展开，保留已产生的部分文件]
    CLEAN --> RETURN
    INVALIDATE --> RETURN
    NAME -->|系统调用失败| FATAL[common 诊断日志并终止]
    FILE -->|系统调用失败| FATAL
    WRITEFILE -->|系统调用失败| FATAL
    CLEAN -->|关闭句柄失败| FATAL
    EXCLEAN -->|关闭句柄失败| FATAL
    FATAL --> RECLAIM[Windows 终止进程并回收剩余系统资源]
```

归档消费请求源缓冲、请求长度与原调用成功标记；不以实际写入字节数截断归档，也不以归档完成改变原 API 结果。准确产物与失败边界见[跨进程写入归档](#跨进程写入归档)。region、脚本 reservation 与缓存事件的所有权见 [memory 函数控制流交接图](../memory/memory.md#函数控制流交接图)。

## 内存 API 处理

Windows 结果槽在原调用成功后由本处原生指针按实际外部 ABI 读取，再扩展为内部地址和长度；页面对齐使用系统页大小计算。当前进程身份通过本次调用 ABI 的私有 `NtCompareObjects` 判断。只读查询在各 ABI 的原生 `MEMORY_BASIC_INFORMATION` 输出中修正保护与区间长度。



| API 组 | 实际效果的消费方式 |
|---|---|
| VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex) | 按原保护真实分配，仅原请求含 X 的提交成功后撤 X，成功后登记原 guest X；NT 使用系统回写范围，Win32 使用返回地址、请求及必要查询 |
| VirtualProtect(Ex) / NtProtectVirtualMemory | 先以原请求调用，成功后按[改权](#改权)更新既有块、撤 X 及登记结果带 X 的缺口；返回前收束我方旧保护差异 |
| VirtualFree(Ex) / NtFreeVirtualMemory | release 成功后按实际范围撤销 region；decommit 成功后按实际范围发布缓存失效，不改变 region 表或逻辑 X |
| 堆 API | 堆页由[改权](#改权)完成处理登记。堆内部的 decommit 沿 Windows 流程执行，已登记页之后的取指与访问按实际页状态处理（未提交即按[页面语义](../memory/access.md#页面语义)投递 AV） |
| MapViewOfFile* / NtMapViewOfSection(Ex) / 解除映射 | 普通映射按干预边界处理保护实参；SEC_IMAGE 只对需要我方接管的实际映像页去 X，返回前提交 region；解除映射按实际范围清理 |
| WriteProcessMemory / NtWriteVirtualMemory | 原参数交 Windows；请求大小大于 `0x100` 且目标不是本进程时，原调用返回后按真实结果归档完整源缓冲区，见[跨进程写入归档](#跨进程写入归档) |
| VirtualQuery(Ex) / NtQueryVirtualMemory | 只改基本信息的可见 Protect / AllocationProtect，按这两个最终值及 region 归属截断 RegionSize，见[基本查询](#基本查询) |

### 本进程判定与共同步骤

带进程句柄的入口使用本次实际 ABI 的私有 `NtCompareObjects(process, 当前进程伪句柄)` 判定是否为本进程。命中本进程时，按各操作章节处理；其余请求以原实参调用原函数，不提交 region。跨进程写入仅执行[归档策略](#跨进程写入归档)，其它组不打印干预行。不带进程句柄的入口作用于本进程。VirtualAlloc2 / VirtualAlloc2FromApp 的 process 为 NULL 时，本模块同样走本进程处理分支；当前进程伪句柄仍交同一对象身份接口判断。

分配、改权、映射的成功收尾按实际 ABI 编译同一份逻辑，见 [内存变更完成](../memory/memory.md#变更完成的共源实现)。HOST 的承载 ABI 路径用 `VirtualProtect` 改权，用 `NtQueryVirtualMemory` 取得页面属性及实际查询状态。GUEST 原生帧按本次真实 ABI 调用所需入口，完整地址和长度沿既有内存接口交付。承载 ABI 的 `allocation_range` 只交付查询状态、基址和长度，并保留调用前的 `LastErrorValue` 与 `LastStatusValue`。需要在操作前取范围时，handler 先保存查询结果，再调用原系统入口。原调用失败直接交付原结果。原调用成功后才消费查询结果，所需范围的查询失败沿内部致命边界。

撤 X 的实际失败在发现处记录系统错误、地址与长度并沿 [致命终止](../../L1-common/trace.md#致命终止) 结束。承载内存入口记录 DOS 错误，PE32 的 AMD64 原生 handler 记录 NTSTATUS。Nt 入口在原调用成功后按本次 ABI 读取系统回写的基址与长度，普通读取异常沿 Windows 调用帧分派。

本模块所称的“实际范围”按操作取得。Nt 入口读取系统回写的基址和长度；Win32 Protect 与非零长度 release 将请求覆盖范围按页对齐。Win32 分配以实际返回地址为起点，以请求地址（为 NULL 时取返回地址）加请求长度向上按页对齐为末尾。映射与零长度 release 按[映射](#映射)与[释放](#释放)中的规则取得完整分配范围。

### 分配

| 条件 | 原调用的保护实参 | 成功后 |
|---|---|---|
| type 不含 `MEM_COMMIT` 与 `MEM_RESERVE`（`MEM_RESET` 等） | 原请求 | 无提交 |
| 只含 `MEM_RESERVE` | 原请求 | 登记实际范围与原 X，不撤 X |
| 含 `MEM_COMMIT`，原保护不含 X | 原请求 | 登记实际范围，不改保护或 CFG |
| 含 `MEM_COMMIT`，原保护含 X | 原请求，包括 CFG 标志 | 成功后仅撤 X，再登记实际范围 |

HOOK 在原调用成功后将实际范围、分配类型及保护交 `memory_commit_allocation`。含 `MEM_RESERVE` 时按新保留范围登记。仅提交且带 X 时，既有块当前 X 的更新和缺口登记在同一表版本中一并发布。原调用失败直接返回原结果。登记规则见 [region](../memory/region.md#写参数与登记接口)。

分配撤 X 时，在本次提交后经 `trace_log`（格式见[干预行为日志的输出约定](../api.md#干预行为日志的输出约定)）打印原请求保护与撤 X 后的实际保护，例如 `VirtualAlloc 保护改写：请求=0x40，实际=0x4`；返回值由真实返回后的统一 API 日志记录。

### 释放

| 入口与类型 | 范围取得 | 成功后 |
|---|---|---|
| Win32 `MEM_RELEASE`，长度为零 | 调用前通过本次实际 ABI 的私有 `NtQueryVirtualMemory` 取得请求地址所在分配的 AllocationBase，再从该基址累加 AllocationBase 相同的连续区段，将查询状态和范围保存在本次调用栈；请求地址为 `MEM_FREE` 时范围为空 | 消费查询结果，随后由 `memory_release` 撤销归属、移除 region 并发布失效 |
| Win32 `MEM_RELEASE`，长度非零（占位符拆分） | 实际范围 | `memory_release` 撤销归属、移除 region 并发布失效 |
| Win32 `MEM_DECOMMIT`，长度非零 | Windows 按原请求处理；取请求实际覆盖的页对齐范围 | `runtime_cache_invalidate(实际范围)`，不改变 region 表 |
| Win32 `MEM_DECOMMIT`，长度为零 | 原调用成功后，复用 `allocation_range`，通过本次实际 ABI 的私有 `NtQueryVirtualMemory` 取得仍保留的分配基址，并累加 AllocationBase 相同的连续区段 | `runtime_cache_invalidate(完整分配范围)`，不改变 region 表 |
| Nt，FreeType 含 `MEM_RELEASE` | 系统回写范围 | `memory_release` 撤销归属、移除 region 并发布失效 |
| Nt，FreeType 含 `MEM_DECOMMIT` | 系统回写范围 | `runtime_cache_invalidate(回写范围)`，不改变 region 表 |

`VirtualFree` 及目标为本进程的 `VirtualFreeEx` 按原实参调用本次绑定的原函数。地址为原分配基址且长度为零的 `MEM_DECOMMIT` 会取消提交整个原分配范围；成功后 reservation 仍存在，因此范围查询在原调用成功后完成，不提前查询或保存范围。`allocation_range` 以 Windows 的真实 AllocationBase 为依据，覆盖同一分配内原有不同提交状态或保护的区段；不从 region 或脚本归属记录推算长度。本次 handler 仅用 `gaddr_t` 基址和 `uint64_t` 长度局部值向 `runtime_cache_invalidate` 发布一次范围失效，由各 Uc 的既有 HOST 同步边界清理相交 TB 与对应 TLB。decommit 保留 region、逻辑 X 及 reservation 归属。原调用失败或异常时，不执行该完成查询，也不发布失效。零长度的系统语义见 [VirtualFree](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

内部查询失败（而非 `MEM_FREE`）属于后端缺陷，沿来源修复，不转换为“范围为空”或默认值。原生 x64 后端的 `NtFreeVirtualMemory` 同样消费成功后的系统回写范围，不在调用前查询整个 reservation。原 NT 调用在真实 AMD64 帧中返回 STATUS_SUCCESS 后，共源策略在本帧按 AMD64 指针和 SIZE_T 宽度读取两个输出槽，再按该模块的权威布局直接更新同一份元数据；不传递原参数槽，也不按承载位数收窄实际 guest 范围。

真实 release 后在当前 GUEST 帧调用 [memory_release(base, size)](../memory/memory.md#脚本分配归属)，完成脚本归属撤销、region 移除及缓存事件发布。NT 槽由当前 handler 在原调用成功后以本处原生指针和 memcpy 按外部槽宽度读取，读取结果供本帧的释放收尾使用。

成功 release 将实际回写范围交给脚本归属清理与 region；decommit 仅按实际范围发布缓存失效，不改变 region 表。原调用失败或异常时不读取输出、不提交元数据，原结果或异常沿 Windows 调用帧处理，不回滚或补造完成范围。两个 in/out 参数返回实际释放基址和大小的系统语义见 [NtFreeVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntfreevirtualmemory)。

真实 `MEM_RELEASE` 成功时，同时移除被释放范围的[脚本 reservation 归属](../memory/memory.md#脚本分配归属)，防止所属实例关闭时重复释放；decommit 保留该归属。Windows 原调用及其结果不变。

### 映射

原调用使用原实参。MapViewOfFile、Ex、ExNuma 与 FromApp 入口以 `FILE_MAP_*` 访问权表达请求；MapViewOfFile3、3FromApp 与 Numa2 使用保护常量。原请求带 X 时，视图由 Windows 按 X 建立，完成 [CFG 有效调用目标](#cfg-有效调用目标)的第一步。

Win32 原调用返回非 NULL 且目标为本进程时，将返回地址交给 `memory_commit_mapped_view`。该操作查询所属 `AllocationBase`，普通视图在同一分配内逐段查询并立即登记。Nt 原调用满足 `NT_SUCCESS`（含 `STATUS_IMAGE_NOT_AT_BASE` 等信息状态）且目标为本进程时，将系统回写的基址和长度交给 `memory_commit_mapping`。

两条路径均以 PE 头部 `SizeOfImage` 限定映像视图。每个区段使用实际保护登记 region 再撤 X，未提交段登记为无 X。视图处理完成后发布一次实际范围失效。Win32 视图的辅助查询和提交保留原调用交付的线程错误值。

### 解除映射

目标为本进程时，HOOK 在调用前以与 Win32 release 相同的方式取得视图范围，并在当前帧保留查询状态。地址为 `MEM_FREE` 时范围为空。随后按原实参执行原系统入口。原调用失败时直接返回其结果。原调用成功后，HOOK 消费查询状态和范围，调用 `region_remove` 并按[变更失效发布](../memory/memory.md#变更失效发布)发布该范围失效。`MEM_PRESERVE_PLACEHOLDER` 使视图变回占位符时，也撤销对应 region 并发布失效。

### 改权

两种 ABI 的 NT HOOK 都在原调用成功后读取系统回写槽和首页的旧 region 分类，再完成保护变更。Win32 HOOK 从原请求的地址和大小计算页范围，也在原调用成功后读首页的旧 region 分类。首页受管且 `host_x` 为 false 时，使用该次读取的 `current_x` 修正旧保护输出。

`memory_commit_protection` 先按完整实际生效范围更新既有块的当前执行分类，保留 `allocation_x` 和 `host_x`。随后每轮在系统区段、region 块或缺口和请求范围中取最早的末端，处理撤 X 与缺口登记，再从该地址继续。各路径由实际 ABI 调用系统改权，Windows 按页施加权限。完成后对完整实际生效范围发布一次缓存失效。Win32 入口根据原请求对齐范围，NT 入口读取系统回写的基址和长度。

| 请求 | 原调用 | 成功后 |
|---|---|---|
| 含 X | 原请求（第一次调用） | 完整范围的 `region_protect(范围, true)` 更新既有块。随后按[系统区段及 region 边界](../memory/region.md#拓扑写入与登记推进)推进。实际带 X 的既有块按 `host_x` 决定是否撤 X。实际已提交且带 X 的缺口中，`MEM_IMAGE` 页置 `host_x` 并保留宿主 X，其余页撤 X 后登记 |
| 不含 X | 原请求 | 完整范围的 `region_protect(范围, false)` 更新既有块，不登记缺口 |

旧保护输出取 Windows 回报的首页旧保护。首页属于 region 内非 `host_x` 块且旧保护可访问时，HOOK 按发布前的 `current_x` 修正样本可见值。真实 `PAGE_NOACCESS` 沿系统结果。第一次调用失败时，HOOK 直接返回原结果。

撤 X 或修正旧保护时，在本次提交后经 `trace_log`（格式见[干预行为日志的输出约定](../api.md#干预行为日志的输出约定)）打印本次请求保护、最终宿主保护与样本可见旧保护，例如 `VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20`；返回值由真实返回后的统一 API 日志记录。本次调用既未撤 X、也未修正旧保护输出时，不打印干预行，结果仍由统一 API 日志记录。

`memory_commit_protection` 返回的 `removed` 只表示本次真实撤 X。仅登记 `MEM_IMAGE` 并保留宿主 X 时，沿原规则根据是否修正旧保护决定是否打印干预行。

### 基本查询

VirtualQuery(Ex) 返回非零，或 NtQueryVirtualMemory 以 `MemoryBasicInformation` 成功后，HOOK 对 `MEM_FREE` 输出保持原样。对于其余基本查询输出，两种 ABI 共用 `memory_query_view`，直接处理各自原生布局的 `MEMORY_BASIC_INFORMATION`。函数保留本次 Windows 返回的原始 Protect / AllocationProtect，以 BaseAddress 为首个采样页，在原生区段内跳到每个 region 块或缺口末端对应的下一采样页。每段都使用同一对原始保护值计算最终可见值。

| 当前页归属 | 可见 Protect | 可见 AllocationProtect |
|---|---|---|
| region 内 | 保留真实 `PAGE_NOACCESS`，其余 `Protect` 按 `current_x` 修正 | 去除执行阶段 CFG 位后，将原始 AllocationProtect 与 `allocation_x` 交 `memory_guest_protection` |
| region 外 | 原始 Protect | 原始 AllocationProtect |

本次输出以首页的归属和可见保护值为准。遇到 region 归属或上述任一最终可见值不同的首个页时，HOOK 把 RegionSize 截断至该页起点。非页对齐的 region 边界推进至下一采样页，不作字节截断。AllocationProtect 按登记 X 收束我方撤 X 的查询视图，不改写非 X 原请求的系统结果。其它信息类原样返回，查询修正不打印干预行。

分区依据来自当前状态契约：映射完成路径（见[映射](#映射)）按映像各原生保护区段登记，因此相邻段的 `allocation_x` 可以不同；之后跨段 Protect 只统一 `current_x`、保留 `allocation_x`。当同一个原生查询输出覆盖这些段时，仅比较 `current_x` 无法保证最终 AllocationProtect 相同。

```mermaid
flowchart LR
    native[Windows 成功返回基本信息] --> raw[保留原始保护对及原生区段末尾]
    raw --> first[按首页归属计算并输出可见保护对]
    first --> sample[沿 region 块或缺口的边界推进至下一采样页]
    sample --> compare{归属或最终保护对与首页不同？}
    compare -->|是| cut[截断 RegionSize 至该页起点]
    compare -->|否，仍有页| sample
    compare -->|否，区段完成| done[保留 Windows 返回的 RegionSize]
```

### CFG 有效调用目标

原请求含 X 时，先让 Windows 按原参数建立或更新执行保护及 CFG，再撤掉我方 X。非 X 请求保持原实参及返回结果，不为未来可能执行提前建立有效目标。[Windows 保护常量](https://learn.microsoft.com/en-us/windows/win32/memory/memory-protection-constants)规定，普通 VirtualProtect 转为 X 默认将调用目标设为有效；PAGE_TARGETS_NO_UPDATE 保留既有 CFG 信息，PAGE_TARGETS_INVALID 与 NO_UPDATE 分别用于其对应的执行保护阶段。

| 实际入口 | 执行顺序 |
|---|---|
| 分配 | 原保护完整交 Windows；仅原请求含 X 且提交成功后撤 X；非 X 请求不额外改变保护或 CFG |
| 改权 | 原请求完整交 Windows；含 X 且需要我方接管时成功后撤 X，保留系统已建立的 CFG；旧保护来自第一次真实调用并按影子 X 规则修正 |
| 普通映射和脚本 map | 原请求含 X 时先按原请求建立再撤 X，非 X 保持原请求 |

撤 X 使用不含执行阶段 CFG 高位的非 X 保护，不再次标记有效目标。原请求中的 INVALID、NO_UPDATE 和显式有效目标仍交 Windows；后端不保存或重建 CFG 位图。第一次系统调用失败按原结果返回；成功后我方撤 X 实际失败沿既有后端致命边界处理。两次调用间的 X 窗口仍由样本按真实 Windows 对象同步前提使用，不另加调度。

x64 CFG 宿主中的 Unicorn 执行循环使用[自有跳转实现](../../L0-patches/unicorn/tcg.md#代码缓冲区与-host-续行)，不经 CRT 或主动展开。

## 指令缓存同步

生成或修改代码后，样本沿 Windows 的[指令缓存一致性契约](../../../windows/memory.md#动态代码与指令缓存)同步。内存模块接管原型如下；Win32 入口登记在 kernel32/kernelbase，NT 入口登记在 ntdll，并沿原 syscall 路径处理：

handler 在 GUEST 的真实调用帧调用原目标，不改参数、返回值或失败语义。本进程请求成功后，在当前 GUEST 帧发布 UC 翻译失效事件：HOOK 以请求范围的实际映射类型判断，整进程请求（`lpBaseAddress == NULL`）或范围含 `MEM_IMAGE` / `MEM_MAPPED` 区段（存在同一 section 的执行别名）时发布明确全清事件，各接管实例在自身 HOST 执行边界清除全部 TB；其余普通私有内存按请求范围发布范围事件，超过页数上限时由 cache 升级为全清。所属 Uc 在原 HOST 执行边界消费；其它进程请求仍由 Windows 完成，不修改本进程 UC。消费、线程归属和生命周期由[跨实例变更与所有权](../memory/cache.md#跨实例变更与所有权)定义；系统缓存刷新不能替代 UC 缓存失效。

普通写 API 的本进程目标在实际返回边界发布写入范围失效；失败可能已有部分效果时，不读取系统未承诺有效的完成量，不把失败报告为成功。跨进程请求继续按[跨进程写入归档](#跨进程写入归档)处理。普通 API 返回及 callback 不触发全量代码核对。

## 跨进程写入归档

`WriteProcessMemory`（kernel32 / kernelbase 的导出分别按实际入口地址绑定，共用 `memory_write_process_memory` 处理逻辑）与 `NtWriteVirtualMemory` 共用归档规则，受监控 NT 入口覆盖其实际 ABI 的 Zw 同址别名与 syscall 门。先按原参数完成真实 Windows 调用，包括原完成量指针及 NULL；随后只在请求大小严格大于 `0x100` 且进程对象不是本进程时归档。Win32 返回非零对应 `True`，NT 使用 `NT_SUCCESS(status)` 对应 `True`，其余对应 `False`；失败和部分完成的失败状态同样保存全部请求数据，不根据完成量裁剪。

归档内容为本次源缓冲区 `[buffer, buffer + size)`，不回读目标进程，不替换、读取或补写完成量输出。调用抛出异常而未正常返回时，沿 Windows 原帧分派与展开，没有返回状态，不归档该次调用。源缓冲区和目标句柄在 handler 返回前的寿命、同步由样本维持。

Win32 `WriteProcessMemory` 的 handler 在原调用返回后保存当时的 `LastErrorValue` 和 `LastStatusValue`，在完成本进程失效发布或跨进程归档后、交付原 `BOOL` 前恢复。归档使用本次调用 ABI 的 `HANDLE` 和源缓冲指针。

原调用返回后，归档以相对路径 `dumps` 和 `dumps\文件名` 创建目录及文件，使用各次文件操作时进程的当前工作目录，不保存调用开始时的目录。`CreateDirectoryW` 失败且 `GetLastError() == ERROR_ALREADY_EXISTS` 时沿用已有目录。文件名为 `目标进程映像文件名_0x地址_0x请求大小_True或False.bin`，进程名保留扩展名，地址及大小使用无前导零的小写十六进制，例如 `notepad.exe_0x12340000_0x101_False.bin`。进程名从真实 `NtQueryInformationProcess(ProcessImageFileName)` 的路径末段取得，不使用样本主模块身份替换。

同名文件以 `CREATE_ALWAYS` 覆盖。

```c
/* memory_hook.c 文件私有。process 和 buffer 使用当前调用 ABI 的原生类型。
 * 原 API 已正常返回；success 只决定产物命名，失败调用也按请求范围归档。 */
static void memory_archive_write(HANDLE process, gaddr_t address, const void *buffer,
    uint64_t size, bool success);
```

目标名称使用当前查询 ABI 的系统 `UNICODE_STRING`，源读取使用本处原生指针与 `memcpy`。PE32 的 AMD64 handler 在本次原生帧内解析相对 DOS 路径，用 x64 ntdll 的 `NtCreateFile`、`NtWriteFile` 和 `NtClose` 完成同一归档。AMD64 handler 在同一帧分配、写入和释放路径日志的 UTF-8 缓冲。文件和缓冲资源按[归档流程图](#内存函数控制流交接图)取得与释放。

进程名查询、目录/文件创建、写入及关闭发生实际系统调用失败时，在发现处向初始化已预开的 `trace/runtime-fault.log` 记录一次原始错误；写入失败还记录该块的源地址、请求大小与实际已写字节数。随后按 [common 致命终止](../../L1-common/trace.md#致命终止)结束；已经产生的部分文件保留，不静默漏档，不把归档失败伪装为原 API 的错误。普通源数据读取使用本处原生指针和 memcpy，原生访存异常交 Windows，不另设复制故障转换与终止分支。不能以未知进程名替代查询失败。Windows 完成进程终止时回收尚未释放的资源。

原调用与查询字段依据：[WriteProcessMemory](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-writeprocessmemory)、[NtQueryInformationProcess 的 ProcessImageFileName](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntqueryinformationprocess)。该归档是已确认的跨进程写入采集策略；其它脱壳、OEP、导入恢复与 dump 仍由仓库外代码承担。

写入行为不改变执行归属。归属由样本装载、分配/映射、改为 X 及 UC 对应接口决定；代码修改按[代码一致性](../memory/cache.md#代码一致性)的变更驱动失效处理，不以每个 TB 核对字节作为写入通知的替代。不在 region 的普通模块或宿主 X 页，不因样本发起写请求而自动变成 guest；需要按 guest 执行时由脚本的 UC 改权接口或样本实际 Protect(X) 明确登记。Windows 内部写入不据此解释为样本显式 API 行为。

## 本文件私有声明与局部常量

```c
/* runtime/handler/memory_hook.c 的文件私有声明。 */
static void alloc_commit(DWORD type, DWORD protect, gaddr_t base, uint64_t size);
/* Win32 成功路径将请求覆盖范围换算为从实际返回基址起算的跨度，再提交。 */
static void win32_alloc_commit(DWORD type, DWORD protect, const void *address,
    const void *result, SIZE_T size);
static void win32_protection_commit(const char *name, gaddr_t address, uint64_t size, DWORD protect,
    DWORD *previous);
/* 原缓存刷新已经成功；按请求的实际映射类型发布范围或全清事件。
 * 内部查询失败沿 common。 */
static void cache_flush_request(const void *address, SIZE_T size);
/* memory_query_view.h 共源，依据实际映射类型选择全清或范围失效。
 * query 由当前 ABI 提供已成功取得的页信息，实际失败由该调用帧处理。 */
static inline bool memory_flush_entire(gaddr_t address, uint64_t size,
    void (*query)(gaddr_t, MEMORY_BASIC_INFORMATION *));
static void cache_flush_page(gaddr_t address, MEMORY_BASIC_INFORMATION *info);
/* memory_allocation.h：两种 ABI 以本机 NtQueryVirtualMemory 查询当前进程的分配范围。 */
typedef struct allocation_range {
    NTSTATUS status;
    gaddr_t base;
    uint64_t size;
} allocation_range_t;
static allocation_range_t memory_allocation_range(gaddr_t address);
/* 本次 GUEST handler 帧查询同一 AllocationBase 的连续范围，保留线程错误值，无项目锁、非 VEH。
 * 零长度 release 和解除映射在原调用前取得结果；零长度 decommit 在原调用成功后查询。 */
static allocation_range_t allocation_range(gaddr_t address);
/* 仅在原系统操作成功且提交实际范围时消费查询状态。 */
static void allocation_range_require(NTSTATUS status);
/* 原 Win32 本进程释放或取消提交成功后取得实际范围并发布。 */
static void memory_virtual_free_commit(gaddr_t address, SIZE_T size, DWORD type,
    allocation_range_t range);
/* Win32 与 NT 原写入返回后共用，按进程身份选择本地缓存或跨进程归档。 */
static void memory_complete_write(HANDLE process, gaddr_t address, const void *buffer,
    uint64_t size, bool succeeded);
/* 原解除映射成功后消费原先捕获的映射范围。 */
static void memory_unmap_commit(allocation_range_t range);
```

```c
/* 两个 handler 单元编译的 memory_query_view.h。 */
/* 原系统调用成功后，按各 ABI 的本机布局修正保护值和 RegionSize。 */
static void memory_query_view(MEMORY_BASIC_INFORMATION *info);
```

```c
/* 局部常量的匿名枚举。 */
enum { NAME_BYTES = 0x10000, WRITE_CHUNK = 0x10000 };
```

```c
/* wow64/handler/memory_hook.c 的本机 GUEST 助手。地址及长度以完整数值交付。 */
static bool memory_is_current_process(HANDLE process);
static void memory_query(gaddr_t address, MEMORY_BASIC_INFORMATION *info);
static void memory_unmap_commit(allocation_range_t range);
static void memory_allocation_commit(gaddr_t base, uint64_t size, DWORD type, DWORD protection);
static void memory_flush_request(gaddr_t address, uint64_t size);
static void memory_archive_close(HANDLE file);
static NTSTATUS memory_archive_open(const wchar_t *path, HANDLE *file, ACCESS_MASK access,
    ULONG disposition, ULONG options);
static void memory_archive_write(HANDLE process, gaddr_t address, const void *buffer,
    uint64_t size, bool success);
enum { ARCHIVE_NAME_BYTES = 0x10000, ARCHIVE_WRITE_CHUNK = 0x10000 };
```

AMD64 解除映射先取得原分配范围。原函数按原参数执行，成功后消费范围并更新 region 和缓存。失败沿原函数的返回值继续。

## 失败边界

| 实际失败 | 处理与边界 |
|---|---|
| Windows 原调用失败（分配、改权、释放、映射、查询） | 原返回值、错误值或异常沿 Windows 调用帧交样本；不提交 region、NX 或脚本归属，不修正输出；零长度 decommit 不查询完成范围、不发布缓存失效 |
| 我方撤 X 或恢复保护实际失败 | 在发现处记录实际系统错误并沿 [common 致命终止](../../L1-common/trace.md#致命终止) 结束 |
| 本进程写入后需要发布失效 | 成功与失败可能已有部分效果相同，均按实际尝试范围发布；不读取系统未承诺的完成量 |
| 归档查询、目录/文件创建、写入或关闭的实际系统调用失败 | 在发现处写入 `trace/runtime-fault.log` 后按 common 致命终止；部分文件保留；不改变原 API 返回值 |
| 原调用成功后消费的范围查询失败，或实际内部页状态查询、读取失败 | 后端缺陷，沿来源修复。`MEM_FREE` 仍按 Windows 结果处理 |
| 原调用抛出异常而未正常返回 | 沿 Windows 原帧分派与展开；不归档该次调用，不提交元数据 |
| 归档以外的普通跨进程请求 | 只执行原 Windows 调用，不提交 region、不打印干预行 |
