# 内存 API 与写入归档

本页对应 `src/backend/runtime/handler/memory_hook.c`，属于 runtime 内同一个 handler 模块；按源文件说明流程和完整声明，不另拆 API handler。内存协作接口归 `memory/memory.h`，API 登记接口归 `api/api.h`，同原型入口和本帧辅助类型由本文件私有持有；所属共同边界见 [handler 共同边界](../runtime.md)。

## 用途与登记接口

内存 handler 在样本经 Windows 调用内存 API 时，于 GUEST 的真实调用帧中按真实原型执行原目标，消费实际结果后向 memory/region 提交登记与权限，并由完成点发布缓存失效；它不持有第二套内存状态。region 表和脚本 reservation 均由 runtime 唯一维护，handler 使用统一内部布局在当前 GUEST 调用中直接更新它们，资源归属不要求访问者进入 HOST 或切换 ABI；不复制表、锁、归属记录或 Uc。外部系统调用在实际原型与布局边界处理，不为访问内部状态建立跨位数调用。loader 构造和公开 UC 接口仍在各自调用方的上下文中执行。

登记与入口：`memory_hook.c` 直接持有本页完整同原型入口和所属 DLL 的静态 handler 表，在原线程、GUEST 环境和样本栈中完成原 Windows 调用、NX 干预、结果消费与日志；期间不持项目锁，也不在 VEH 中运行。原函数从所属静态 handler 定义项的 `function->target` 按真实原型取得，不经另一层同名 API 策略转发。本文件以 `API_EXPORT` 宏按所属 DLL 静态登记实际 ABI 对应的 handler 与生成签名（见[实际同原型 API 入口](#实际同原型-api-入口)）；DLL 装载由 `api_register_module` 遍历原生模块并建立导出函数项，按 DLL 名和导出函数名匹配静态表并回填定义项的 `function` 指针，卸载时清除。共享布局在两种 ABI 下相同；导出函数项不保存 `binding_address` / `target_address` 转发描述，原请求、旧保护和结果只在真实调用栈有效，不建立 prepare / committed 回传或通用收尾协议。

具体导出与 handler 的对应关系见[导出名称记录](#导出名称记录)。导出入口为跳转桩时，仍以该入口地址绑定。Zw* 与 Nt* 为 ntdll 同址别名，经 [api_match](../api.md#注册与填表) 命中同一导出函数项；[syscall 监控](../api.md#同原型-hook-完成一次调用)按实际服务号查询，必要参数适配归实际 ABI 调用点，并进入同一 handler；不以函数地址匹配服务号。

memory_hook.c 只按承载 ABI 编译业务策略：WoW64 为 x86，原生 x64 后端为 AMD64。受监控入口按实际原型解释参数、输出和 SIZE_T，内部地址与范围保持 gaddr_t / uint64_t。syscall 在实际 ABI 调用点消费原参数并进入同一 handler，不另设策略层或返回协议。同一受监控 API 的分配、NX、输出、日志及归档仍由一个完整 handler 完成。

### 内存职责

```mermaid
flowchart LR
    api[Windows 分配 / 改权 / 释放 / 映射 / 查询] --> hook[同原型内存 HOOK：直接调用与结果消费]
    hook --> region[region：guest 归属 / 可见 X]
    windows[Windows：提交 / R/W / guard / 文件与 section] --> guest[guest 实际访问语义]
    region --> guest
    module[普通模块自身写入与改权] --> windows
```

内存 HOOK 以真实原型调用 Windows，消费实际结果后向 [region](../memory/region.md) 提交登记与权限，并由完成点按[变更失效发布](../memory/memory.md#变更失效发布)发布缓存失效。普通模块定义、登记来源与取指归属归 [memory 归属与登记](../memory/region.md#归属与登记)。

## 实际同原型 API 入口

```c
/* src/backend/runtime/handler/memory_hook.c：实际同原型API入口，调用方为runtime分发，当前真实线程的GUEST帧。
 * 调用时无项目锁、非VEH；形参、系统输出及回调按实际外部ABI处理。
 * 普通入口从所属静态定义的 function 取得导出函数项，再取其 target；定义项的 function 在模块装载匹配时回填、卸载时清除。
 * 原调用、全部干预、结果日志和自有资源收尾由同一handler完成；Windows处理正常返回和展开。
 * Windows操作失败保留原结果；成功后在返回前提交实际范围、NX和region/缓存效果。
 * 跨进程写入正常返回后按归档契约保存原请求数据，输出完成量仍由Windows填写。
 */
static LPVOID WINAPI hook_kernel32_virtual_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID WINAPI hook_kernel32_virtual_alloc_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static LPVOID WINAPI hook_kernel32_virtual_alloc_ex_numa(HANDLE process, LPVOID address, SIZE_T size, DWORD type, DWORD protect, DWORD node);
static BOOL WINAPI hook_kernel32_virtual_protect(LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL WINAPI hook_kernel32_virtual_protect_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
static BOOL WINAPI hook_kernel32_virtual_free(LPVOID address, SIZE_T size, DWORD type);
static BOOL WINAPI hook_kernel32_virtual_free_ex(HANDLE process, LPVOID address, SIZE_T size, DWORD type);
static BOOL WINAPI hook_kernel32_flush_instruction_cache(HANDLE process, LPCVOID address, SIZE_T size);
static SIZE_T WINAPI hook_kernel32_virtual_query(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
static SIZE_T WINAPI hook_kernel32_virtual_query_ex(HANDLE process, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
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
static LPVOID WINAPI hook_kernel32_map_view_of_file_ex(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address);
static LPVOID WINAPI hook_kernel32_map_view_of_file_ex_numa(HANDLE mapping, DWORD access, DWORD offset_high, DWORD offset_low, SIZE_T size, LPVOID address, DWORD node);
static BOOL WINAPI hook_kernel32_unmap_view_of_file(LPCVOID address);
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
static NTSTATUS NTAPI hook_ntdll_nt_write_virtual_memory(HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written);
```

### 系统调用的本地 ABI 入口

下列入口由[编译期入口模板](api_exports.md#handler-指令-abi-入口模板)展开，只由本次原指令的 GUEST 现场进入，不供普通 C 调用；形参类型与其实际调用的同原型主体一致。原参数从实际指令 ABI 读取，登记引用该入口，业务仍由上列唯一 handler 完成。共同帧与展开契约见[handler 自身的指令 ABI 帧](handler.md#handler-自身的指令-abi-帧)。

```c
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_allocate_virtual_memory_instruction(HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_allocate_virtual_memory_ex_instruction(HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_protect_virtual_memory_instruction(HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_free_virtual_memory_instruction(HANDLE process, PVOID *address, PSIZE_T size, ULONG type);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_flush_instruction_cache_instruction(HANDLE process, PVOID address, SIZE_T size);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_query_virtual_memory_instruction(HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_map_view_of_section_instruction(HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_map_view_of_section_ex_instruction(HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_unmap_view_of_section_instruction(HANDLE process, PVOID address);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_unmap_view_of_section_ex_instruction(HANDLE process, PVOID address, ULONG flags);
static __attribute__((used, naked)) NTSTATUS NTAPI memory_nt_write_virtual_memory_instruction(HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written);
```

本文件的实际模板登记明确给出主体、形参及两个 ABI 的固定机器槽布局：

```c
HANDLER_INSTRUCTION_ENTRY(memory_nt_allocate_virtual_memory_instruction,
    hook_ntdll_nt_allocate_virtual_memory, (HANDLE process, PVOID *address, ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect), 6, 2)
HANDLER_INSTRUCTION_ENTRY(memory_nt_allocate_virtual_memory_ex_instruction,
    hook_ntdll_nt_allocate_virtual_memory_ex, (HANDLE process, PVOID *address, PSIZE_T size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count), 7, 3)
HANDLER_INSTRUCTION_ENTRY(memory_nt_protect_virtual_memory_instruction,
    hook_ntdll_nt_protect_virtual_memory, (HANDLE process, PVOID *address, PSIZE_T size, ULONG protect, PULONG previous), 5, 1)
HANDLER_INSTRUCTION_ENTRY(memory_nt_free_virtual_memory_instruction,
    hook_ntdll_nt_free_virtual_memory, (HANDLE process, PVOID *address, PSIZE_T size, ULONG type), 4, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_flush_instruction_cache_instruction,
    hook_ntdll_nt_flush_instruction_cache, (HANDLE process, PVOID address, SIZE_T size), 3, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_query_virtual_memory_instruction,
    hook_ntdll_nt_query_virtual_memory, (HANDLE process, PVOID address, MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length, PSIZE_T returned), 6, 2)
HANDLER_INSTRUCTION_ENTRY(memory_nt_map_view_of_section_instruction,
    hook_ntdll_nt_map_view_of_section, (HANDLE section, HANDLE process, PVOID *address, ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect), 10, 6)
HANDLER_INSTRUCTION_ENTRY(memory_nt_map_view_of_section_ex_instruction,
    hook_ntdll_nt_map_view_of_section_ex, (HANDLE section, HANDLE process, PVOID *address, PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count), 9, 5)
HANDLER_INSTRUCTION_ENTRY(memory_nt_unmap_view_of_section_instruction,
    hook_ntdll_nt_unmap_view_of_section, (HANDLE process, PVOID address), 2, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_unmap_view_of_section_ex_instruction,
    hook_ntdll_nt_unmap_view_of_section_ex, (HANDLE process, PVOID address, ULONG flags), 3, 0)
HANDLER_INSTRUCTION_ENTRY(memory_nt_write_virtual_memory_instruction,
    hook_ntdll_nt_write_virtual_memory, (HANDLE process, PVOID address, PVOID buffer, SIZE_T size, PSIZE_T written), 5, 1)
```

上述普通入口与同名 NT 服务监控由 `memory_hook.c` 登记；共同规则见[静态登记宏](api_exports.md#静态登记宏)及[handler 调用链](handler.md#功能链路图)。

### 导出名称记录

kernel32 与 kernelbase 的同名导出各保留一条导出名称记录，下表列出其共用的 handler。kernelbase 独有的导出（VirtualAlloc2、VirtualAllocFromApp、VirtualAlloc2FromApp、VirtualProtectFromApp、MapViewOfFile3、MapViewOfFile3FromApp、MapViewOfFileFromApp、MapViewOfFileNuma2、UnmapViewOfFile2、UnmapViewOfFileEx）以及 ntdll 的 Nt*/Zw* 导出各由本页同名 handler 处理。

| 导出名称记录（两模块） | 共用 handler |
|---|---|
| kernel32!VirtualAlloc、kernelbase!VirtualAlloc | hook_kernel32_virtual_alloc |
| kernel32!VirtualAllocEx、kernelbase!VirtualAllocEx | hook_kernel32_virtual_alloc_ex |
| kernel32!VirtualAllocExNuma、kernelbase!VirtualAllocExNuma | hook_kernel32_virtual_alloc_ex_numa |
| kernel32!VirtualProtect、kernelbase!VirtualProtect | hook_kernel32_virtual_protect |
| kernel32!VirtualProtectEx、kernelbase!VirtualProtectEx | hook_kernel32_virtual_protect_ex |
| kernel32!VirtualFree、kernelbase!VirtualFree | hook_kernel32_virtual_free |
| kernel32!VirtualFreeEx、kernelbase!VirtualFreeEx | hook_kernel32_virtual_free_ex |
| kernel32!FlushInstructionCache、kernelbase!FlushInstructionCache | hook_kernel32_flush_instruction_cache |
| kernel32!VirtualQuery、kernelbase!VirtualQuery | hook_kernel32_virtual_query |
| kernel32!VirtualQueryEx、kernelbase!VirtualQueryEx | hook_kernel32_virtual_query_ex |
| kernel32!MapViewOfFile、kernelbase!MapViewOfFile | hook_kernel32_map_view_of_file |
| kernel32!MapViewOfFileEx、kernelbase!MapViewOfFileEx | hook_kernel32_map_view_of_file_ex |
| kernel32!MapViewOfFileExNuma、kernelbase!MapViewOfFileExNuma | hook_kernel32_map_view_of_file_ex_numa |
| kernel32!UnmapViewOfFile、kernelbase!UnmapViewOfFile | hook_kernel32_unmap_view_of_file |
| kernel32!WriteProcessMemory、kernelbase!WriteProcessMemory | hook_kernel32_write_process_memory |

### 函数指针声明（memory_hook.c）

```c
typedef LPVOID(WINAPI *virtual_alloc_t)(LPVOID, SIZE_T, DWORD, DWORD);
typedef LPVOID(WINAPI *virtual_alloc_ex_t)(HANDLE, LPVOID, SIZE_T, DWORD, DWORD);
typedef LPVOID(WINAPI *virtual_alloc_ex_numa_t)(HANDLE, LPVOID, SIZE_T, DWORD, DWORD, DWORD);
typedef PVOID(WINAPI *virtual_alloc_from_app_t)(PVOID, SIZE_T, ULONG, ULONG);
typedef PVOID(WINAPI *virtual_alloc2_t)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *virtual_alloc2_from_app_t)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef NTSTATUS(NTAPI *nt_allocate_t)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
typedef NTSTATUS(NTAPI *nt_allocate_ex_t)(HANDLE, PVOID *, PSIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
typedef BOOL(WINAPI *virtual_protect_t)(LPVOID, SIZE_T, DWORD, PDWORD);
typedef BOOL(WINAPI *virtual_protect_ex_t)(HANDLE, LPVOID, SIZE_T, DWORD, PDWORD);
typedef BOOL(WINAPI *virtual_protect_from_app_t)(PVOID, SIZE_T, ULONG, PULONG);
typedef NTSTATUS(NTAPI *nt_protect_t)(HANDLE, PVOID *, PSIZE_T, ULONG, PULONG);
typedef BOOL(WINAPI *virtual_free_t)(LPVOID, SIZE_T, DWORD);
typedef BOOL(WINAPI *virtual_free_ex_t)(HANDLE, LPVOID, SIZE_T, DWORD);
typedef NTSTATUS(NTAPI *nt_free_t)(HANDLE, PVOID *, PSIZE_T, ULONG);
typedef BOOL(WINAPI *flush_instruction_cache_t)(HANDLE, LPCVOID, SIZE_T);
typedef NTSTATUS(NTAPI *nt_flush_t)(HANDLE, PVOID, SIZE_T);
typedef SIZE_T(WINAPI *virtual_query_t)(LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
typedef SIZE_T(WINAPI *virtual_query_ex_t)(HANDLE, LPCVOID, PMEMORY_BASIC_INFORMATION, SIZE_T);
typedef NTSTATUS(NTAPI *nt_query_t)(HANDLE, PVOID, MEMORY_INFORMATION_CLASS, PVOID, SIZE_T, PSIZE_T);
typedef LPVOID(WINAPI *map_view_of_file_t)(HANDLE, DWORD, DWORD, DWORD, SIZE_T);
typedef LPVOID(WINAPI *map_view_of_file_ex_t)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID);
typedef LPVOID(WINAPI *map_view_of_file_ex_numa_t)(HANDLE, DWORD, DWORD, DWORD, SIZE_T, LPVOID, DWORD);
typedef PVOID(WINAPI *map_view_of_file_from_app_t)(HANDLE, ULONG, ULONG64, SIZE_T);
typedef PVOID(WINAPI *map_view_of_file3_t)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                           MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *map_view_of_file3_from_app_t)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG,
                                                    MEM_EXTENDED_PARAMETER *, ULONG);
typedef PVOID(WINAPI *map_view_of_file_numa2_t)(HANDLE, HANDLE, ULONG64, PVOID, SIZE_T, ULONG, ULONG, ULONG);
typedef NTSTATUS(NTAPI *nt_map_t)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG,
                                  ULONG);
typedef NTSTATUS(NTAPI *nt_map_ex_t)(HANDLE, HANDLE, PVOID *, PLARGE_INTEGER, PSIZE_T, ULONG, ULONG,
                                     MEM_EXTENDED_PARAMETER *, ULONG);
typedef BOOL(WINAPI *unmap_view_of_file_t)(LPCVOID);
typedef BOOL(WINAPI *unmap_view_of_file_ex_t)(PVOID, ULONG);
typedef BOOL(WINAPI *unmap_view_of_file2_t)(HANDLE, PVOID, ULONG);
typedef NTSTATUS(NTAPI *nt_unmap_t)(HANDLE, PVOID);
typedef NTSTATUS(NTAPI *nt_unmap_ex_t)(HANDLE, PVOID, ULONG);
typedef BOOL(WINAPI *write_process_memory_t)(HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T *);
typedef NTSTATUS(NTAPI *nt_write_virtual_memory_t)(HANDLE, PVOID, PVOID, SIZE_T, PSIZE_T);
```

## 内存函数控制流交接图

内存 handler 在 GUEST 真实调用帧执行原 API 与保护干预，元数据写入、缓存通知和归档在本次 GUEST 帧中普通执行。图示设计边界；原调用失败保留原返回结果，不经过成功完成点。

```mermaid
flowchart TD
    ALLOC["GUEST：hook_kernel32_virtual_alloc / hook_kernel32_virtual_alloc_ex / hook_kernel32_virtual_alloc_ex_numa<br/>hook_kernelbase_virtual_alloc2 / hook_kernelbase_virtual_alloc_from_app / hook_kernelbase_virtual_alloc2_from_app<br/>hook_ntdll_nt_allocate_virtual_memory / hook_ntdll_nt_allocate_virtual_memory_ex<br/>→ 原 Windows 分配 API"] --> ARESULT{"实际成功？"}
    ARESULT -->|否| RETURN["原结果返回真实调用方"]
    ARESULT -->|是| COMMIT["当前 handler 直接消费返回值 → alloc_commit<br/>需要时调用 memory_protect_host 撤 X"]
    COMMIT --> META["region_allocate 更新 region<br/>完成点 runtime_cache_invalidate 发布实际范围失效"]
    META --> LOG["记录实际干预 → 返回原 handler"]
    LOG --> RETURN
    PROTECT["hook_kernel32_virtual_protect / hook_kernel32_virtual_protect_ex / hook_kernelbase_virtual_protect_from_app<br/>hook_ntdll_nt_protect_virtual_memory<br/>调用前借用 region 首页事实 → 原 Windows 改权 API"] --> PRESULT{"实际成功？"}
    PRESULT -->|否| RETURN
    PRESULT -->|是| PCOMMIT["memory_commit_protection<br/>本次普通调用完成撤 X、元数据与范围失效发布"]
    PCOMMIT --> FINISH["本帧直接处理旧保护输出<br/>修正我方影子旧保护；记录干预"]
    FINISH --> RETURN
    QUERY["hook_kernel32_virtual_query / hook_kernel32_virtual_query_ex / hook_ntdll_nt_query_virtual_memory<br/>原 Windows 基本查询成功"] --> QCOMMIT["query_view<br/>修正可见 Protect / AllocationProtect 并截断 RegionSize"]
    QCOMMIT --> RETURN
    MAP["hook_kernel32_map_view_of_file / _ex / _ex_numa<br/>hook_kernelbase_map_view_of_file3 / _3_from_app / _from_app / _numa2<br/>hook_ntdll_nt_map_view_of_section / _ex<br/>原 Windows 映射成功"] --> MCOMMIT["当前 handler 直接消费实际映射范围 → memory_mapping_prepare / memory_mapping_publish<br/>按真实保护撤 X、登记范围并发布实际范围失效"]
    MCOMMIT --> RETURN
    FREE["hook_kernel32_virtual_free / hook_kernel32_virtual_free_ex / hook_ntdll_nt_free_virtual_memory<br/>或 hook_kernel32_unmap_view_of_file / hook_kernelbase_unmap_view_of_file2 / hook_kernelbase_unmap_view_of_file_ex<br/>hook_ntdll_nt_unmap_view_of_section / hook_ntdll_nt_unmap_view_of_section_ex<br/>原 Windows 释放或解除映射成功"] --> REMOVE["memory_release：撤销归属、移除 region 并发布范围失效<br/>解除映射：region_remove 后发布范围失效<br/>decommit：仅发布实际范围失效 → 返回"]
    REMOVE --> RETURN
    FLUSH["hook_kernel32_flush_instruction_cache / hook_ntdll_nt_flush_instruction_cache<br/>本进程原调用成功"] --> CACHE["runtime_cache_flush<br/>本帧直接发布事件 → 原调用方"]
```

```mermaid
flowchart TD
    WRITE["GUEST：hook_kernel32_write_process_memory<br/>或 hook_ntdll_nt_write_virtual_memory"] --> ORIGINAL["原 Windows 写入 API<br/>取得真实返回结果"]
    ORIGINAL --> SELF{"是否本进程？"}
    SELF -->|是| INVALIDATE["runtime_cache_invalidate<br/>当前帧发布请求范围"]
    SELF -->|否且请求 size 大于 0x100| ARCHIVE["memory_archive_write<br/>普通类型化实参"]
    SELF -->|否且不归档| RETURN["原结果返回调用方"]
    ARCHIVE --> LOCAL["本次 GUEST handler 在 memory_archive_write 内完成归档<br/>内部数据访问保持当前执行环境"]
    LOCAL --> IO["查询目标映像名 → 创建 dumps 文件<br/>按请求 size 读取源 buffer → WriteFile<br/>关闭文件、记录路径、释放临时资源"]
    IO --> BACK["在当前 GUEST 帧返回 handler<br/>结束归档参数借用"]
    BACK --> RETURN
    INVALIDATE --> RETURN
    IO -->|归档实际失败| FATAL["common_failure_fatal<br/>写诊断日志并终止"]
```

归档消费请求源缓冲、请求长度与原调用成功标记；不以实际写入字节数截断归档，也不以归档完成改变原 API 结果。准确产物与失败边界见[跨进程写入归档](#跨进程写入归档)。region、脚本 reservation 与缓存事件的所有权见 [memory 函数控制流交接图](../memory/memory.md#函数控制流交接图)。

## 内存 API 处理

本次 HOOK 使用真实形参与局部值保存所需的原请求、原 X 和返回值；下文按操作定义完整的提交时序。分配、Protect、释放和映射的同原型 handler 在原 Windows 调用返回后直接消费本次结果，不经过 win32/NT 两套 done 函数。Windows 结果槽按实际外部 ABI 的宽度用本处原生指针和 memcpy 读取，再扩展为统一内部地址及长度；页面对齐直接使用系统页大小计算。当前进程身份在实际调用点直接使用私有 `NtCompareObjects`，不增加身份判断包装。只读查询先形成同一 `MEMORY_BASIC_INFORMATION64` 内部视图，修正影子 X 后在实际输出边界转换为调用方布局。

```mermaid
flowchart LR
    INPUT["真实 API 输入及 Windows 输出"] --> USE["在正确位数与 GUEST 帧直接消费"]
    USE --> WINDOWS["Windows 决定实际操作与错误"]
    WINDOWS --> RESULT["按真实结果完成干预与元数据发布"]
```

| API 组 | 实际效果的消费方式 |
|---|---|
| VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex) | 按原保护真实分配，仅原请求含 X 的提交成功后撤 X，成功后登记原 guest X；NT 使用系统回写范围，Win32 使用返回地址、请求及必要查询 |
| VirtualProtect(Ex) / NtProtectVirtualMemory | 需要我方 NX 干预时先以原请求调用、再撤 X（见 [CFG 有效调用目标](#cfg-有效调用目标)），`host_x` 块及其余请求保留原请求；返回前收束我方旧保护差异，既有块经 region_protect 更新，不在 region 内且结果带 X 的页经 [memory_track_code](../memory/memory.md#真实内存公共声明) 登记 |
| VirtualFree(Ex) / NtFreeVirtualMemory | release 成功后按实际范围撤销 region；decommit 成功后按实际范围发布缓存失效，不改变 region 表或逻辑 X |
| 堆 API | 不注册 HOOK，不登记堆对象或堆返回范围；堆页只经上列改权（[memory_track_code](../memory/memory.md#真实内存公共声明)）登记。堆内部的 decommit 不经 HOOK，已登记页之后的取指与访问按 Windows 实际页状态处理（未提交即按[页面语义](../memory/access.md#页面语义)投递 AV） |
| MapViewOfFile* / NtMapViewOfSection(Ex) / 解除映射 | 普通映射按干预边界处理保护实参；SEC_IMAGE 只对需要我方接管的实际映像页去 X，返回前提交 region；解除映射按实际范围清理 |
| WriteProcessMemory / NtWriteVirtualMemory | 原参数交 Windows；请求大小大于 `0x100` 且目标不是本进程时，原调用返回后按真实结果归档完整源缓冲区，见[跨进程写入归档](#跨进程写入归档) |
| VirtualQuery(Ex) / NtQueryVirtualMemory | 只改基本信息的可见 Protect / AllocationProtect，按这两个最终值及 region 归属截断 RegionSize，见[基本查询](#基本查询) |

### 本进程判定与共同步骤

带进程句柄的入口使用本次实际 ABI 的私有 `NtCompareObjects(process, 当前进程伪句柄)` 判定是否为本进程。命中本进程时，按各操作章节处理；其余请求以原实参调用原函数，不提交 region。跨进程写入仅执行[归档策略](#跨进程写入归档)，其它组不打印干预行。不带进程句柄的入口作用于本进程。VirtualAlloc2 / VirtualAlloc2FromApp 的 process 为 NULL 时，本模块同样走本进程处理分支；当前进程伪句柄仍交同一对象身份接口判断。

我方撤 X 统一使用 `memory_protect_host`，region 与定制内存接口也消费这一实际改权结果。HOST 可由承载 ABI 表达的改权和基本查询直接使用 VirtualProtect / VirtualQuery，不为统一使用 NT 表而切换位数；GUEST 原生帧按本次真实 ABI 调用所需入口，完整地址不能截断后交给 x86 原型，见 [common 的实际调用边界](../../L1-common/core.md#初始化与状态)。Win32 release 在释放前取得原分配范围。内部地址与长度保留 64 位，不随调用方 ABI 收窄。分配成功后的 region 保护与缺口登记在本次 GUEST 调用中完成；MEM_RELEASE 成功后的脚本归属和 region 移除也在本帧普通完成，不建立 HOST 业务服务或通用位数转换包。handler 的原函数取自本次绑定，内部操作不能因样本进入 x64 而改写既有 x86 绑定。

撤 X 返回失败状态属于我方 NX 干预实际失败，按[致命终止](../../L1-common/trace.md#致命终止)记录 `operation=NtProtectVirtualMemory`、实际状态、地址与长度后终止。Nt 入口在原调用成功后按本次 ABI 直接读取系统回写的基址与长度；普通读取异常交 Windows，不另设复制故障或终止协议。

本模块所称的“实际范围”按操作取得。Nt 入口读取系统回写的基址和长度；Win32 Protect 与非零长度 release 将请求覆盖范围按页对齐。Win32 分配以实际返回地址为起点，以请求地址（为 NULL 时取返回地址）加请求长度向上按页对齐为末尾。映射与零长度 release 按[映射](#映射)与[释放](#释放)中的规则取得完整分配范围。

### 分配

| 条件 | 原调用的保护实参 | 成功后 |
|---|---|---|
| type 不含 `MEM_COMMIT` 与 `MEM_RESERVE`（`MEM_RESET` 等） | 原请求 | 无提交 |
| 只含 `MEM_RESERVE` | 原请求 | 登记实际范围与原 X，不撤 X |
| 含 `MEM_COMMIT`，原保护不含 X | 原请求 | 登记实际范围，不改保护或 CFG |
| 含 `MEM_COMMIT`，原保护含 X | 原请求，包括 CFG 标志 | 成功后仅撤 X，再登记实际范围 |

登记 region 时，HOOK 在本次调用中直接调用 [region_allocate](../memory/region.md#写参数与登记接口)`(实际范围, type, memory_has_x(protect))`；该接口按分配类型处理：含 `MEM_RESERVE` 的新保留范围直接登记，仅提交路径先对完整实际范围更新既有块的当前 X（保留 `allocation_x` 和 `host_x`），再遍历跳过既有块、仅对尚未登记的缺口登记。原调用失败时，将原返回值交给样本，不提交变更。登记范围与保护/去 X 的分步规则归 [memory 受管范围与发布](../memory/region.md)。

分配撤 X 时，在本次提交后经 `trace_log`（格式见[干预行为日志的输出约定](../api.md#干预行为日志的输出约定)）打印原请求保护与撤 X 后的实际保护，例如 `VirtualAlloc 保护改写：请求=0x40，实际=0x4`；返回值由真实返回后的统一 API 日志记录。

### 释放

| 入口与类型 | 范围取得 | 成功后 |
|---|---|---|
| Win32 `MEM_RELEASE`，长度为零 | 调用前通过本次实际 ABI 的私有 `NtQueryVirtualMemory` 取得请求地址所在分配的 AllocationBase，再从该基址累加 AllocationBase 相同的连续区段，将范围保存在本次调用栈；请求地址为 `MEM_FREE`（不在任何分配内）时范围为空，原调用按 Windows 返回失败 | 成功时由 `memory_release` 撤销归属、移除 region 并发布失效 |
| Win32 `MEM_RELEASE`，长度非零（占位符拆分） | 实际范围 | `memory_release` 撤销归属、移除 region 并发布失效 |
| Win32 `MEM_DECOMMIT`，长度非零 | Windows 按原请求处理；取请求实际覆盖的页对齐范围 | `runtime_cache_invalidate(实际范围)`，不改变 region 表 |
| Win32 `MEM_DECOMMIT`，长度为零 | 原调用成功后，复用 `allocation_range`，通过本次实际 ABI 的私有 `NtQueryVirtualMemory` 取得仍保留的分配基址，并累加 AllocationBase 相同的连续区段 | `runtime_cache_invalidate(完整分配范围)`，不改变 region 表 |
| Nt，FreeType 含 `MEM_RELEASE` | 系统回写范围 | `memory_release` 撤销归属、移除 region 并发布失效 |
| Nt，FreeType 含 `MEM_DECOMMIT` | 系统回写范围 | `runtime_cache_invalidate(回写范围)`，不改变 region 表 |

`VirtualFree` 及目标为本进程的 `VirtualFreeEx` 按原实参调用本次绑定的原函数。地址为原分配基址且长度为零的 `MEM_DECOMMIT` 会取消提交整个原分配范围；成功后 reservation 仍存在，因此范围查询在原调用成功后完成，不提前查询或保存范围。`allocation_range` 以 Windows 的真实 AllocationBase 为依据，覆盖同一分配内原有不同提交状态或保护的区段；不从 region 或脚本归属记录推算长度。本次 handler 仅用 `gaddr_t` 基址和 `uint64_t` 长度局部值向 `runtime_cache_invalidate` 发布一次范围失效，由各 Uc 的既有 HOST 同步边界清理相交 TB 与对应 TLB。decommit 保留 region、逻辑 X 及 reservation 归属。原调用失败或异常时，不执行该完成查询，也不发布失效。零长度的系统语义见 [VirtualFree](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

内部查询失败（而非 `MEM_FREE`）属于后端缺陷，沿来源修复，不转换为“范围为空”或默认值。原生 x64 后端的 `NtFreeVirtualMemory` 同样消费成功后的系统回写范围，不在调用前查询整个 reservation。原 NT 调用在真实 AMD64 帧中返回 STATUS_SUCCESS 后，共源策略在本帧按 AMD64 指针和 SIZE_T 宽度读取两个输出槽，再按该模块的权威布局直接更新同一份元数据；不传递原参数槽，也不按承载位数收窄实际 guest 范围。

真实 release 后在当前 GUEST 帧调用 `memory_release(base, size)`，完成脚本归属撤销、region 移除及缓存事件发布；完整释放收尾只调用 [memory.md 声明的 memory_release](../memory/memory.md#脚本分配归属)，不另设脚本归属撤销包装。NT 槽由当前 handler 在原调用成功后以本处原生指针和 memcpy 按外部槽宽度读取，不跨接口传递参数槽。

成功 release 将实际回写范围交给脚本归属清理与 region；decommit 仅按实际范围发布缓存失效，不改变 region 表。原调用失败或异常时不读取输出、不提交元数据，原结果或异常沿 Windows 调用帧处理，不回滚或补造完成范围。两个 in/out 参数返回实际释放基址和大小的系统语义见 [NtFreeVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntfreevirtualmemory)。

真实 `MEM_RELEASE` 成功时，同时移除被释放范围的[脚本 reservation 归属](../memory/memory.md#脚本分配归属)，防止所属实例关闭时重复释放；decommit 保留该归属。Windows 原调用及其结果不变。

### 映射

原调用使用原实参。MapViewOfFile、Ex、ExNuma 与 FromApp 入口以 `FILE_MAP_*` 访问权表达请求；MapViewOfFile3、3FromApp 与 Numa2 使用保护常量。原请求带 X 时，视图由 Windows 按 X 建立，完成 [CFG 有效调用目标](#cfg-有效调用目标)的第一步。

Win32 原调用返回非 NULL，或 Nt 原调用满足 `NT_SUCCESS`（含 `STATUS_IMAGE_NOT_AT_BASE` 等信息状态），且目标为本进程后，HOOK 取得实际视图范围：Nt 入口为系统回写的基址与视图大小；Win32 入口先查询返回地址所属的 AllocationBase，再从该基址经 本次实际 ABI 的私有 `NtQueryVirtualMemory` 累加 AllocationBase 相同的连续区段（请求大小可为 0，表示整个 section）。

映像视图（首页 `MEM_IMAGE`）的范围取头部 `SizeOfImage`，不将该范围之外的相邻页纳入映像登记或撤 X。

取得范围后，HOOK 顺序调用 `memory_mapping_prepare` 与 `memory_mapping_publish`：按 Windows 实际区段推进至请求范围末尾，已提交段使用实际保护，未提交段按无 X 处理。带 X 的段以 `memory_protect_host` 撤 X，再以原 X 调用 `region_add`；其余段登记为不可执行。SEC_IMAGE 视图与普通视图使用同一路径。

### 解除映射

目标为本进程时，HOOK 在调用前以与 Win32 release 相同的方式（先查询地址所属的 AllocationBase，再从该基址累加同属此分配的连续区段）取得视图范围，并保存在局部变量中；地址为 `MEM_FREE`（不属于任何分配）时范围为空。原调用成功后，HOOK 对该范围调用 `region_remove`，并按[变更失效发布](../memory/memory.md#变更失效发布)发布该范围失效。`MEM_PRESERVE_PLACEHOLDER` 使视图变回占位符时，也撤销对应 region 并发布失效。调用失败时不提交变更；内部查询失败属于后端缺陷，沿来源修复，不转换为“范围为空”。

### 改权

调用前，HOOK 用 `region_lookup` 读取首页状态。如果首页在 region 内且 `host_x` 为 false，HOOK 会在本次调用栈上保存该块的 `current_x`，用于在成功后修正旧保护输出。原调用前只保留“需要修正旧保护”和原 `current_x` 两个局部标量，不建立准备对象或跨调用收尾协议；输入事实仍来自唯一 region，局部值在本次原调用正常返回或展开后失效。

原 Windows 调用成功后，`memory_commit_protection` 先对完整实际生效范围调用一次 `region_protect`，更新既有块的当前 X、保留 `allocation_x` 和 `host_x`，再遍历处理各块撤 X 与缺口登记，最后对完整实际生效范围发布一次缓存失效。Win32 入口根据原请求对齐范围；NT 入口读取系统回写的基址和长度。

| 请求 | 原调用 | 成功后 |
|---|---|---|
| 含 X | 原请求（第一次调用） | 完整范围的 `region_protect(范围, true)` 已更新既有块；非 `host_x` 块以 `memory_host_protection(protect)` 撤 X，`host_x` 块保留宿主 X；不在 region 内的页经 `memory_track_code`（`MEM_IMAGE` 页置 `host_x` 保留宿主 X，其余页撤 X 并登记） |
| 不含 X | 原请求 | 完整范围的 `region_protect(范围, false)` 更新既有块，不登记缺口 |

旧保护输出取 Windows 回报的首页旧保护。首页属于 region 内非 `host_x` 块时，HOOK 将其修正为 `memory_guest_protection(旧保护, 调用前 current_x)`；否则保持原样。第一次调用失败时，HOOK 将原返回值交给样本，不提交变更，也不修正输出。

撤 X 或修正旧保护时，在本次提交后经 `trace_log`（格式见[干预行为日志的输出约定](../api.md#干预行为日志的输出约定)）打印本次请求保护、最终宿主保护与样本可见旧保护，例如 `VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20`；返回值由真实返回后的统一 API 日志记录。本次调用既未撤 X、也未修正旧保护输出时，不打印干预行，结果仍由统一 API 日志记录。

`memory_track_code` 的 bool 结果只表示本次真实撤 X，Protect 完成处理把各段是否真实撤 X 合并为 `removed`，据此决定是否打印干预行。仅登记 `MEM_IMAGE` 并保留宿主 X 时，不按撤 X 打印保护改写；旧保护确有修正时仍沿原规则报告。

### 基本查询

VirtualQuery(Ex) 返回非零，或 NtQueryVirtualMemory 以 `MemoryBasicInformation` 成功后，HOOK 对 `MEM_FREE` 输出保持原样。对于其余基本查询输出，HOOK 先保留本次 Windows 返回的原始 Protect / AllocationProtect，再从 BaseAddress 开始，在该原生区段内按系统页查询 region；遇到已登记块时直接推进至块末尾。每段都使用同一对原始保护值计算最终可见值，不能用已修正的首页输出计算后续段。

| 当前页归属 | 可见 Protect | 可见 AllocationProtect |
|---|---|---|
| region 内 | `memory_guest_protection(原始 Protect, current_x)` | `memory_guest_protection(memory_host_protection(原始 AllocationProtect), allocation_x)` |
| region 外 | 原始 Protect | 原始 AllocationProtect |

本次输出以首页的归属和可见保护值为准。遇到 region 归属或上述任一最终可见值不同的首个页时，HOOK 把 RegionSize 截断至该页起点。非页对齐的 region 边界推进至下一采样页，不作字节截断。AllocationProtect 按登记 X 收束我方撤 X 的查询视图，不改写非 X 原请求的系统结果。其它信息类原样返回，查询修正不打印干预行。

分区依据来自当前状态契约：映射完成路径（见[映射](#映射)）按映像各原生保护区段登记，因此相邻段的 `allocation_x` 可以不同；之后跨段 Protect 只统一 `current_x`、保留 `allocation_x`。当同一个原生查询输出覆盖这些段时，仅比较 `current_x` 无法保证最终 AllocationProtect 相同。

```mermaid
flowchart LR
    native[Windows 成功返回基本信息] --> raw[保留原始保护对及原生区段末尾]
    raw --> first[按首页归属计算并输出可见保护对]
    first --> sample[在原生区段内按 region 块与系统页推进]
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

x64 CFG 宿主中的 Unicorn 执行循环使用[自有跳转实现](../execute.md#x64-跳转缓冲区)，不经 CRT 或主动展开。

## 指令缓存同步

生成或修改代码后，样本沿 Windows 的[指令缓存一致性契约](../../../windows/memory.md#动态代码与指令缓存)同步。内存模块接管原型如下；Win32 入口登记在 kernel32/kernelbase，NT 入口登记在 ntdll，并沿原 syscall 路径处理：

handler 在 GUEST 的真实调用帧调用原目标，不改参数、返回值或失败语义。本进程请求成功后，在当前 GUEST 帧发布 UC 翻译失效事件：HOOK 以请求范围的实际映射类型判断，整进程请求（`lpBaseAddress == NULL`）或范围含 `MEM_IMAGE` / `MEM_MAPPED` 区段（存在同一 section 的执行别名）时发布明确全清事件，各接管实例在自身 HOST 执行边界清除全部 TB；其余普通私有内存按请求范围发布范围事件，超过页数上限时由 cache 升级为全清。所属 Uc 在原 HOST 执行边界消费；其它进程请求仍由 Windows 完成，不修改本进程 UC。消费、线程归属和生命周期由[跨实例变更与所有权](../memory/cache.md#跨实例变更与所有权)定义；系统缓存刷新不能替代 UC 缓存失效。

普通写 API 的本进程目标在实际返回边界发布写入范围失效；失败可能已有部分效果时，不读取系统未承诺有效的完成量，不把失败报告为成功。跨进程请求继续按[跨进程写入归档](#跨进程写入归档)处理。普通 API 返回及 callback 不触发全量代码核对。

## 跨进程写入归档

`WriteProcessMemory`（kernel32 / kernelbase 的导出分别按实际入口地址绑定，共用 `hook_kernel32_write_process_memory` 处理逻辑）与 `NtWriteVirtualMemory` 共用归档规则，受监控 NT 入口覆盖本承载 ABI 的 Zw 同址别名与 syscall 门。先按原参数完成真实 Windows 调用，包括原完成量指针及 NULL；随后只在请求大小严格大于 `0x100` 且进程对象不是本进程时归档。Win32 返回非零对应 `True`，NT 使用 `NT_SUCCESS(status)` 对应 `True`，其余对应 `False`；失败和部分完成的失败状态同样保存全部请求数据，不根据完成量裁剪。

归档内容为本次源缓冲区 `[buffer, buffer + size)`，不回读目标进程，不替换、读取或补写完成量输出。调用抛出异常而未正常返回时，沿 Windows 原帧分派与展开，没有返回状态，不归档该次调用。源缓冲区和目标句柄在 handler 返回前的寿命、同步由样本维持。

原调用返回后，归档以相对路径 `dumps` 和 `dumps\文件名` 创建目录及文件，使用各次文件操作时进程的当前工作目录，不保存调用开始时的目录。`CreateDirectoryW` 失败且 `GetLastError() == ERROR_ALREADY_EXISTS` 时沿用已有目录。文件名为 `目标进程映像文件名_0x地址_0x请求大小_True或False.bin`，进程名保留扩展名，地址及大小使用无前导零的小写十六进制，例如 `notepad.exe_0x12340000_0x101_False.bin`。进程名从真实 `NtQueryInformationProcess(ProcessImageFileName)` 的路径末段取得，不使用样本主模块身份替换。

同名文件以 `CREATE_ALWAYS` 覆盖；归档函数拥有本次文件句柄、路径和必要的读取缓冲，写完后关闭、释放，不建立进程名称缓存、文件索引或长期状态。

```c
/* 文件私有声明位于 memory_hook.c。原 API 已返回后，在当前 GUEST handler 帧调用；
 * 调用时不持项目锁，也不在 VEH 回调中执行。
 * 原参数、success 只借用至返回；process 保留完整句柄值，address/buffer/size 不按 HOST 位数收窄。
 * 本次真实 GUEST 归档帧取得并释放文件及缓冲，不转交 HOST，不保存跨端参数。
 * 查询与文件 IO 的实际系统调用失败沿 common 致命路径；普通源读取异常沿 Windows 原帧处理。 */
static void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success);
```

归档接收真实原型的 process/address/buffer/size/success 实参，沿当前 GUEST 调用帧查询名称、创建并写入文件、关闭句柄和释放缓冲；没有跨端参数结构或 owner 入口，源缓冲与句柄由样本保持本次有效期，文件和必要缓冲由归档取得方在本帧释放。目标名称使用当前查询 ABI 的系统 `UNICODE_STRING`，不维护跨 ABI 的名称布局副本；原生 x64 后端的查询使用 AMD64 入口和系统输出，不经过通用跨位数调用包。

归档辅助操作在当前 GUEST 帧完成，保留原 BOOL / NTSTATUS；外部辅助调用使用实际入口的真实原型与布局，不建立独立位数转换；源数据读取仍使用承载 ABI 的原生指针和 memcpy，不为读取切换位数。归档完成后打印包含实际文件路径的行为行；普通参数与结果日志仍沿原 dispatch 规则消费。进程名查询、目录/文件创建、写入及关闭发生实际系统调用失败时，在发现处向初始化已预开的 `trace/runtime-fault.log` 记录一次原始错误；写入失败还记录该块的源地址、请求大小与实际已写字节数。随后按 [common 致命终止](../../L1-common/trace.md#致命终止)结束；已经产生的部分文件保留，不静默漏档，不把归档失败伪装为原 API 的错误。普通源数据读取使用本处原生指针和 memcpy，原生访存异常交 Windows，不另设复制故障转换与终止分支。不能以未知进程名替代查询失败。Windows 完成进程终止时回收尚未释放的资源。

原调用与查询字段依据：[WriteProcessMemory](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-writeprocessmemory)、[NtQueryInformationProcess 的 ProcessImageFileName](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntqueryinformationprocess)。该归档是已确认的跨进程写入采集策略；其它脱壳、OEP、导入恢复与 dump 仍由仓库外代码承担。

写入行为不改变执行归属。归属由样本装载、分配/映射、改为 X 及 UC 对应接口决定；代码修改按[代码一致性](../memory/cache.md#代码一致性)的变更驱动失效处理，不以每个 TB 核对字节作为写入通知的替代。不在 region 的普通模块或宿主 X 页，不因样本发起写请求而自动变成 guest；需要按 guest 执行时由脚本的 UC 改权接口或样本实际 Protect(X) 明确登记。Windows 内部写入不据此解释为样本显式 API 行为。

## 本文件私有声明与局部常量

这些私有函数在本次真实 GUEST 内存 handler 或归档帧中消费系统结果，完成既定 NX、region、输出和日志处理。参数只借用至返回，样本 Windows 对象生命周期不转交后端；实际资源失败、保护恢复和归档失败按本章对应边界处理。

```c
/* runtime/handler/memory_hook.c 的文件私有声明。 */
static bool alloc_commit(DWORD type, DWORD protect, gaddr_t base, uint64_t n); /* 提交实际分配效果；返回是否发生我方 NX 干预供日志使用。 */
/* 当前调用帧中转换我方执行权限影子，无锁、分配或对象借用。 */
static DWORD memory_host_protection(DWORD protection);
static DWORD memory_guest_protection(DWORD protection, bool executable);
/* 原缓存刷新已经成功；按请求的实际映射类型发布范围或全清事件。
 * 只借用本次地址和长度，不取得映射所有权；内部查询失败沿 common。 */
static void cache_flush_request(const void *address, SIZE_T size);
/* 在当前 GUEST handler 帧查询同一 AllocationBase 的完整连续范围，不持项目锁、非 VEH。
 * release / 解除映射在原调用前使用；Win32 零长度 decommit 在原调用成功后使用仍保留的 reservation。
 * base/n 仅借用本次调用栈的输出槽，不取得分配所有权、不建立分配副本；查询失败沿本章内部失败边界。 */
static void allocation_range(gaddr_t address, gaddr_t *base, uint64_t *n);
static void query_view(MEMORY_BASIC_INFORMATION64 * info); /* 统一64位内部查询值修正；外部32位输出仅在实际API交付处转换，不改系统查询结果状态。 */
```

```c
/* 局部常量的匿名枚举。 */
enum { NAME_BYTES = 0x10000, WRITE_CHUNK = 0x10000 };
```

## 失败边界

| 实际失败 | 处理与边界 |
|---|---|
| Windows 原调用失败（分配、改权、释放、映射、查询） | 原返回值、错误值或异常沿 Windows 调用帧交样本；不提交 region、NX 或脚本归属，不修正输出；零长度 decommit 不查询完成范围、不发布缓存失效 |
| 我方撤 X 或恢复保护实际失败 | 按 [common 致命终止](../../L1-common/trace.md#致命终止)记录 `operation=NtProtectVirtualMemory`、实际状态、地址与长度后终止，不伪装为样本失败 |
| 本进程写入后需要发布失效 | 成功与失败可能已有部分效果相同，均按实际尝试范围发布；不读取系统未承诺的完成量 |
| 归档查询、目录/文件创建、写入或关闭的实际系统调用失败 | 在发现处写入 `trace/runtime-fault.log` 后按 common 致命终止；部分文件保留；不改变原 API 返回值 |
| 内部查询或读取失败（包括 release/解除映射前、零长度 decommit 成功后的分配范围查询及页状态查询） | 后端缺陷，沿来源修复；不转换为“范围为空”、默认值或不缓存结论（真实的 `MEM_FREE` 页面语义仍按 Windows 结果处理） |
| 原调用抛出异常而未正常返回 | 沿 Windows 原帧分派与展开；不归档该次调用，不提交元数据 |
| 归档以外的普通跨进程请求 | 只执行原 Windows 调用，不提交 region、不打印干预行 |
