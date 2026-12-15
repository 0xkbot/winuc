# memory：内存 API 的同原型 HOOK

本文定义分配、改权、释放、基本查询、映射、解除映射与写入的同原型 HOOK 契约，覆盖 Win32 / Ex / FromApp / Nt 入口。

[基本查询](#基本查询)按最终可见 Protect / AllocationProtect 与 region 归属分区；[region 登记范围推进](../region.md#登记范围推进)覆盖原生区段内的已登记块与缺口。

## 职责

```mermaid
flowchart LR
    api[Windows 分配 / 改权 / 释放 / 映射 / 查询] --> hook[同原型内存 HOOK：直接调用与结果消费]
    hook --> region[region：guest 归属 / 可见 X / 执行缓存版本]
    windows[Windows：提交 / R/W / guard / 文件与 section] --> guest[guest 实际访问语义]
    region --> guest
    module[普通模块自身写入与改权] --> windows
```

内存 HOOK 以真实原型调用 Windows，消费实际结果后向 [region](../region.md) 提交登记、权限与缓存变化；内部声明归 memory.h。普通模块定义、登记来源与取指归属归 [region](../region.md#职责)。

## handler 处理

| API 组 | 实际效果的消费方式 |
|---|---|
| VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex) | 按原保护真实分配，仅原请求含 X 的提交成功后撤 X，成功后登记原 guest X；NT 使用系统回写范围，Win32 使用返回地址、请求及必要查询 |
| VirtualProtect(Ex) / NtProtectVirtualMemory | 需要我方 NX 干预时先以原请求调用、再撤 X（见 [CFG 有效调用目标](#cfg-有效调用目标)），`host_x` 块及其余请求保留原请求；返回前收束我方旧保护差异，既有块经 region_protect 更新，不在 region 内且结果带 X 的页经 [memory_track_code](../region.md#接口与块结构) 登记 |
| VirtualFree(Ex) / NtFreeVirtualMemory | release 成功后按实际范围撤销 region；decommit 成功后只推进全局失效，不计算范围或改写逻辑 X |
| 堆 API | 不注册 HOOK，不登记堆对象或堆返回范围；堆页只经上列改权（[memory_track_code](../region.md#接口与块结构)）登记。堆内部的 decommit 不经 HOOK，已登记页之后的取指与访问按 Windows 实际页状态处理（未提交即按[页面语义](../region.md#页面语义)投递 AV） |
| MapViewOfFile* / NtMapViewOfSection(Ex) / 解除映射 | 普通映射按干预边界处理保护实参；SEC_IMAGE 只对需要我方接管的实际映像页去 X，返回前提交 region；解除映射按实际范围清理 |
| WriteProcessMemory / NtWriteVirtualMemory | 原参数交 Windows；请求大小大于 `0x100` 且目标不是本进程时，原调用返回后按真实结果归档完整源缓冲区，见[跨进程写入归档](#跨进程写入归档) |
| VirtualQuery(Ex) / NtQueryVirtualMemory | 只改基本信息的可见 Protect / AllocationProtect，按这两个最终值及 region 归属截断 RegionSize，见[基本查询](#基本查询) |

本次 HOOK 使用真实形参与局部值保存所需的原请求、原 X 和返回值；各组的提交时序见下文。

```mermaid
flowchart LR
    input[HOOK 本次必要输入观察] --> observe[common_observe_read]
    observe -->|观察未取得| original[保留 Windows 原调用]
    intervene[已承担我方 NX 干预] --> required[收束我方干预所需的输出读取 / 旧保护修正 / 系统查询]
    required -->|实际成功| publish[完成 region 登记或更新]
    required -->|实际失败或部分完成| fatal[记录实际参数与状态并终止交接]
```

## 接管入口

WoW64 的原生 AMD64 NT 内存入口在真实原型的薄入口中将本模块共享 binding 交给 memory_hook.c 的共源策略，就地执行原 NT 调用、NX 保护和查询视图。region 元数据及脚本 reservation 的唯一 HOST 所有者仍通过实际 ABI 桥写入；不再把整个策略拆成 prepare / committed 回传步骤。参数按实际 ABI 解释，不能用 x86 NT 入口代替原生调用。

PE32 memory 模块唯一持有十项原生 NT binding，启动时通过 memory_register_native / api_register_native 登记。绑定使用两种 ABI 一致的共享布局；原生薄入口把对应 binding 交给同源策略，经 API_ORIGINAL 就地取得原函数。不存在 binding_address / target_address 描述或 prepare / committed 收尾协议。原地址、长度、旧保护与结果只保存在真实调用栈，真实系统参数结构按当前 ABI 解释；元数据写入只跨到拥有 region / reservation 的 HOST 实现。

各入口的同原型 HOOK 是 api 的薄包装（[内置登记](../api.md#内置登记)），按所属绑定调用下列共享实现。共享实现以 `API_ORIGINAL(b, 原型)` 调用本绑定的原函数，形参与返回类型均与原函数相同。这些实现都在本承载线程的 GUEST 域和样本栈上运行，期间不持项目锁。Zw* 与 Nt* 为 ntdll 同一地址，经 [api_match](../api.md#注册与填表) 按地址命中同一绑定；[syscall 门](../syscall.md#门帧与适配)以 NT 目标进入同一 HOOK。

```c
/* 分配 */
LPVOID memory_virtual_alloc(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type, DWORD protect);
LPVOID memory_virtual_alloc_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size,
                               DWORD type, DWORD protect);
LPVOID memory_virtual_alloc_ex_numa(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size,
                                    DWORD type, DWORD protect, DWORD node);
PVOID memory_virtual_alloc_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG type, ULONG protect);
/* VirtualAlloc2 与 VirtualAlloc2FromApp 原型相同，共用本实现 */
PVOID memory_virtual_alloc2(const api_binding_t *b, HANDLE process, PVOID address, SIZE_T size, ULONG type,
                            ULONG protect, MEM_EXTENDED_PARAMETER *parameters, ULONG count);
NTSTATUS memory_nt_allocate_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address,
                                           ULONG_PTR zero_bits, PSIZE_T size, ULONG type, ULONG protect);
NTSTATUS memory_nt_allocate_virtual_memory_ex(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                              ULONG type, ULONG protect, MEM_EXTENDED_PARAMETER *parameters,
                                              ULONG count);
/* 改权 */
BOOL memory_virtual_protect(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
BOOL memory_virtual_protect_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD protect,
                               PDWORD previous);
BOOL memory_virtual_protect_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG protect,
                                     PULONG previous);
NTSTATUS memory_nt_protect_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                          ULONG protect, PULONG previous);
/* 释放 */
BOOL memory_virtual_free(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type);
BOOL memory_virtual_free_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type);
NTSTATUS memory_nt_free_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                       ULONG type);
/* 基本查询 */
SIZE_T memory_virtual_query(const api_binding_t *b, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
SIZE_T memory_virtual_query_ex(const api_binding_t *b, HANDLE process, LPCVOID address,
                               PMEMORY_BASIC_INFORMATION info, SIZE_T length);
NTSTATUS memory_nt_query_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
                                        MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length,
                                        PSIZE_T returned);
```

映射、解除映射与写入入口沿用同一形式：

```c
/* 映射 */
LPVOID memory_map_view_of_file(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                               DWORD offset_low, SIZE_T size);
LPVOID memory_map_view_of_file_ex(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                                  DWORD offset_low, SIZE_T size, LPVOID address);
LPVOID memory_map_view_of_file_ex_numa(const api_binding_t *b, HANDLE mapping, DWORD access, DWORD offset_high,
                                       DWORD offset_low, SIZE_T size, LPVOID address, DWORD node);
PVOID memory_map_view_of_file_from_app(const api_binding_t *b, HANDLE mapping, ULONG access, ULONG64 offset,
                                       SIZE_T size);
/* MapViewOfFile3 与 MapViewOfFile3FromApp 原型相同，共用本实现 */
PVOID memory_map_view_of_file3(const api_binding_t *b, HANDLE mapping, HANDLE process, PVOID address,
                               ULONG64 offset, SIZE_T size, ULONG type, ULONG protect,
                               MEM_EXTENDED_PARAMETER *parameters, ULONG count);
PVOID memory_map_view_of_file_numa2(const api_binding_t *b, HANDLE mapping, HANDLE process, ULONG64 offset,
                                    PVOID address, SIZE_T size, ULONG type, ULONG protect, ULONG node);
NTSTATUS memory_nt_map_view_of_section(const api_binding_t *b, HANDLE section, HANDLE process, PVOID *address,
                                       ULONG_PTR zero_bits, SIZE_T commit_size, PLARGE_INTEGER offset,
                                       PSIZE_T view_size, ULONG inherit, ULONG type, ULONG protect);
NTSTATUS memory_nt_map_view_of_section_ex(const api_binding_t *b, HANDLE section, HANDLE process, PVOID *address,
                                          PLARGE_INTEGER offset, PSIZE_T view_size, ULONG type, ULONG protect,
                                          MEM_EXTENDED_PARAMETER *parameters, ULONG count);
/* 解除映射 */
BOOL memory_unmap_view_of_file(const api_binding_t *b, LPCVOID address);
BOOL memory_unmap_view_of_file_ex(const api_binding_t *b, PVOID address, ULONG flags);
BOOL memory_unmap_view_of_file2(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
NTSTATUS memory_nt_unmap_view_of_section(const api_binding_t *b, HANDLE process, PVOID address);
NTSTATUS memory_nt_unmap_view_of_section_ex(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
/* 写入：原完成量指针不替换、不读取。 */
BOOL memory_write_process_memory(const api_binding_t *b, HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written);
NTSTATUS memory_nt_write_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written);
```

### 本进程判定与内部调用

带进程句柄的入口以 [common_same_object](../common.md#系统入口与对象身份)`(process, GetCurrentProcess())` 判定目标：true 按下列各组规则处理；false 以原实参调用原函数，不提交 region；跨进程写入仅执行[归档策略](#跨进程写入归档)，其它组不打印干预行。不带进程句柄的入口作用于本进程。当前进程伪句柄 `(HANDLE)-1` 作实参时 NtCompareObjects 返回相同对象（本机 Windows 11 26300 x64 与 WoW64 x86：ntdll 与 syscall 门入口以伪句柄调用，宿主侧确认已去 X 并登记）。

我方撤 X 统一使用 `memory_protect_host`（[保护转换](#保护转换)）。它经 common 的 `common_protect_guest` 以当前进程伪句柄 `(HANDLE)-1` 执行私有 NT 请求（[common](../common.md#初始化与状态)）；region 与定制内存接口也使用此函数撤 X。Win32 release 则经 [common_query_guest](../common.md#系统入口与对象身份) 取得原分配范围。内部地址与长度保留 64 位，不随调用方 ABI 收窄。这两类内部调用都不经过 guest 安装的 hook，也不改变当前错误值。

撤 X 返回失败状态属于我方 NX 干预实际失败，按[致命终止](../common.md#致命终止)记录 `operation=NtProtectVirtualMemory`、实际状态、地址与长度后终止。Nt 入口在原调用成功后经 `common_copy_required` 读取系统回写的基址与长度（实际读取失败同上终止）。

下文所称的“实际范围”，在 Nt 入口中是系统回写的 [基址, 基址+长度)；在 Win32 入口中是 [请求地址所在页起点, 请求地址+长度向上取整到页)。请求地址为 NULL 的分配以返回地址为起点。

### 分配

| 条件 | 原调用的保护实参 | 成功后 |
|---|---|---|
| type 不含 `MEM_COMMIT` 与 `MEM_RESERVE`（`MEM_RESET` 等） | 原请求 | 无提交 |
| 只含 `MEM_RESERVE` | 原请求 | 登记实际范围与原 X，不撤 X |
| 含 `MEM_COMMIT`，原保护不含 X | 原请求 | 登记实际范围，不改保护或 CFG |
| 含 `MEM_COMMIT`，原保护含 X | 原请求，包括 CFG 标志 | 成功后仅撤 X，再登记实际范围 |

登记 region 时，实际范围中尚未登记的页调用 `region_add(范围, memory_has_x(protect))`；已在 region 内的页（此前保留后提交）调用 `region_protect(范围, memory_has_x(protect))`，只更新当前 X。原调用失败时，将原返回值交给样本，不提交变更。

分配撤 X 时，在本次提交后经 [call_log_result](../trace.md#干预行为记录) 打印原请求保护、撤 X 后的实际保护与返回值，例如 `VirtualAlloc 保护改写：请求=0x40，实际=0x4，返回=0x1c9c06d0000`；Nt 入口的返回值为 NTSTATUS。

### 改权

调用前，HOOK 沿实际范围使用 `region_lookup` 把页分为三类，并把结果保存在本次局部变量中：region 内 `host_x` 为 false 的块（同时记下首页 `current_x`）、region 内的 `host_x` 块，以及不在 region 内的页。

| 请求 | 原调用 | 成功后 |
|---|---|---|
| 含 X | 原请求（第一次调用） | region 内非 `host_x` 块以 `memory_host_protection(protect)` 撤 X，并 `region_protect(块, true)`；不在 region 内的页经 `memory_track_code`（`MEM_IMAGE` 页置 `host_x` 保留宿主 X，其余页撤 X 并登记）；`host_x` 块不动 |
| 不含 X | 原请求 | region 内的块 `region_protect(块, false)` |

旧保护输出取 Windows 回报的首页旧保护。首页属于 region 内非 `host_x` 块时，HOOK 将其修正为 `memory_guest_protection(旧保护, 调用前 current_x)`；否则保持原样。第一次调用失败时，HOOK 将原返回值交给样本，不提交变更，也不修正输出。

撤 X 或修正旧保护时，在本次提交后经 [call_log_result](../trace.md#干预行为记录) 打印本次请求保护、最终宿主保护、样本可见旧保护与返回值，例如 `VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1`；Nt 入口的返回值为 NTSTATUS。本次调用既未撤 X、也未修正旧保护输出时，不打印干预行，结果仍由参数日志的结果行记录。

`memory_track_code` 的 bool 结果只表示本次真实撤 X，Protect 完成点按实际结果合并 `removed`。仅登记 `MEM_IMAGE` 并保留宿主 X 时，不按撤 X 打印保护改写；旧保护确有修正时仍沿原规则报告。

### 释放

| 入口与类型 | 范围取得 | 成功后 |
|---|---|---|
| Win32 `MEM_RELEASE`，长度为零 | 调用前以 `common_query_memory` 自请求地址起累加 AllocationBase 相同的连续区段，留局部；请求地址不在任何分配内（查询失败或 `MEM_FREE`）时范围为空，原调用按 Windows 返回失败 | `region_remove` |
| Win32 `MEM_RELEASE`，长度非零（占位符拆分） | 实际范围 | `region_remove` |
| Win32 `MEM_DECOMMIT` | 后端不计算；Windows 按原请求处理 | `region_decommit()`，仅全局失效 |
| Nt，FreeType 含 `MEM_RELEASE` | 系统回写范围 | `region_remove` |
| Nt，FreeType 含 `MEM_DECOMMIT` | 后端不读取回写范围 | `region_decommit()`，仅全局失效 |

原生 AMD64 `NtFreeVirtualMemory` 同样消费成功后的系统回写范围，不在调用前查询整个 reservation。原 NT 调用在真实 AMD64 帧中返回 STATUS_SUCCESS 后，共源策略在本帧按 AMD64 指针和 SIZE_T 宽度读取两个输出槽，再将实际范围交给唯一 HOST 元数据所有者；不传递原参数槽，不按承载位数收窄实际 guest 范围：

```c
/* 真实 release 后撤销脚本归属；原生编译版本仅桥接到唯一 HOST 列表所有者。
 * NT 槽已由本次 ABI 的 nt_range 在原调用成功后读取，不跨接口传递参数槽。 */
void memory_script_released(gaddr_t base, uint64_t size);
```

成功 release 将实际回写范围交给脚本归属清理与 region；decommit 仅推进版本。原调用失败或异常时不读取输出、不提交元数据，原结果或异常沿 Windows 调用帧处理，不回滚或补造完成范围。两个 in/out 参数返回实际释放基址和大小的系统语义见 [NtFreeVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntfreevirtualmemory)。

调用失败时，HOOK 不补造完成范围，也不提交变更。真实 `MEM_RELEASE` 成功时，同时移除被释放范围的[脚本 reservation 归属](../region.md#脚本分配归属)，防止所属实例关闭时重复释放；decommit 保留该归属。Windows 原调用及其结果不变。

### 基本查询

VirtualQuery(Ex) 返回非零，或 NtQueryVirtualMemory 以 `MemoryBasicInformation` 成功后，HOOK 对 `MEM_FREE` 输出保持原样。对于其余基本查询输出，HOOK 先保留本次 Windows 返回的原始 Protect / AllocationProtect，再从 BaseAddress 开始，在该原生区段内按系统页查询 region；遇到已登记块时直接推进至块末尾。每段都使用同一对原始保护值计算最终可见值，不能用已修正的首页输出计算后续段。

| 当前页归属 | 可见 Protect | 可见 AllocationProtect |
|---|---|---|
| region 内 | `memory_guest_protection(原始 Protect, current_x)` | `memory_guest_protection(memory_host_protection(原始 AllocationProtect), allocation_x)` |
| region 外 | 原始 Protect | 原始 AllocationProtect |

本次输出以首页的归属和可见保护值为准。遇到 region 归属或上述任一最终可见值不同的首个页时，HOOK 把 RegionSize 截断至该页起点。非页对齐的 region 边界推进至下一采样页，不作字节截断。AllocationProtect 按登记 X 收束我方撤 X 的查询视图，不改写非 X 原请求的系统结果。其它信息类原样返回，查询修正不打印干预行。

分区依据来自当前状态契约：`memory_add_mapped` 按映像各原生保护区段登记，因此相邻段的 `allocation_x` 可以不同；之后跨段 Protect 只统一 `current_x`、保留 `allocation_x`。当同一个原生查询输出覆盖这些段时，仅比较 `current_x` 无法保证最终 AllocationProtect 相同。Wine 11.0 x64 / 新 WoW64 x86 的 `version.dll` SEC_IMAGE 视图中，头部与首个代码页的原始 Protect 分别为 `0x2` / `0x20`，原生 AllocationProtect 均为 `0x80`；对前 `0x2000` 字节请求 PAGE_READWRITE 后，原生首页查询合并为 `0x2000`，Protect 为 `0x8`。按本模块登记的 `allocation_x` 还原后，两段可见 AllocationProtect 分别为 `0x8` / `0x80`，因此首页查询须在 `0x1000` 边界截断；当前 Protect 保留本次 Windows 返回值。

```mermaid
flowchart LR
    native[Windows 成功返回基本信息] --> raw[保留原始保护对及原生区段末尾]
    raw --> first[按首页归属计算并输出可见保护对]
    first --> sample[在原生区段内按 region 块与系统页推进]
    sample --> compare{归属或最终保护对与首页不同？}
    compare -->|是| cut[截断 RegionSize 至该页起点]
    compare -->|否，仍有页| sample
    compare -->|否，区段完成| done[保留原生 RegionSize]
```

### 映射

原调用使用原实参。Win32 映射以 `FILE_MAP_*` 访问权表达请求，带 X 的视图由 Windows 按 X 建立，完成 [CFG 有效调用目标](#cfg-有效调用目标)的第一步。

原调用以 `NT_SUCCESS` 成功（含 `STATUS_IMAGE_NOT_AT_BASE` 等信息状态）且目标为本进程后，取实际视图范围：Nt 入口为系统回写的基址与视图大小；Win32 入口以返回地址为起点，经 `common_query_memory` 累加 AllocationBase 相同的连续区段（请求大小可为 0，表示整个 section）。

映像视图（首页 `MEM_IMAGE`）的范围取头部 SizeOfImage：本机 Windows 11 26300 x64 上，SEC_IMAGE 视图在 SizeOfImage 之后另有一页已提交、可执行的系统附加页（version.dll：SizeOfImage 0xB000，视图 RVA 0xB000 一页 `PAGE_EXECUTE_READ`），对它改保护返回 `STATUS_NOT_COMMITTED`（Win32 `ERROR_INVALID_ADDRESS`），各节页面改保护均成功；该页不属于映像内容，不登记、不撤 X。WoW64 x86 未见此页。

取得范围后，HOOK 调用 [memory_add_mapped](../region.md#接口与块结构)：按系统页实际保护分段，带 X 的段以 `memory_protect_host` 撤 X 并登记为可执行，其余段登记为不可执行。SEC_IMAGE 视图与普通视图使用同一路径。

有段被撤 X 时，在提交后经 [call_log_result](../trace.md#干预行为记录) 打印视图范围与返回值，例如 `MapViewOfFile 映射去 X：基址=0x2a0000，长度=0x3000，返回=0x2a0000`；Nt 入口的返回值为 NTSTATUS。样本经 LoadLibrary 等装载的模块由 Windows 原生映射，不经本 HOOK，按普通模块原生执行。

### 解除映射

目标为本进程时，HOOK 在调用前以与 Win32 release 相同的方式（`common_query_memory` 累加 AllocationBase 相同的连续区段）取得视图范围，并保存在局部变量中；地址不在任何分配内时，范围为空。原调用成功后，HOOK 对该范围调用 `region_remove`。`MEM_PRESERVE_PLACEHOLDER` 使视图变回占位符时，也撤销对应 region。调用失败时不提交变更。

### 写入与行为日志

样本显式调用 WriteProcessMemory / NtWriteVirtualMemory 按真实入口、原参数交 Windows，包括原非 NULL 完成量指针与 NULL。普通 API 参数与返回日志沿 dispatch 的实际导出名、SDK 签名和真实返回记录保留；NtWriteVirtualMemory 的准确 NT 原型由签名输入声明。后端不替换完成量输出，不补写样本输出，不为跟踪而读取完成量，也不补救 Windows 自身的错误、异常或保护变化。

### 跨进程写入归档

`WriteProcessMemory`（kernel32 / kernelbase 的真实直接导出）与 `NtWriteVirtualMemory` 共用归档规则，NT 入口同时覆盖 Zw 同址别名、syscall 门及 WoW64 原生 AMD64。先按原参数完成真实 Windows 调用，包括原完成量指针及 NULL；随后只在请求大小严格大于 `0x100` 且进程对象不是本进程时归档。Win32 返回非零对应 `True`，NT 使用 `NT_SUCCESS(status)` 对应 `True`，其余对应 `False`；失败和部分完成的失败状态同样保存全部请求数据，不根据完成量裁剪。

归档内容为本次源缓冲区 `[buffer, buffer + size)`，不回读目标进程，不替换、读取或补写完成量输出。调用抛出异常而未正常返回时，沿 Windows 原帧分派与展开，没有返回状态，不归档该次调用。归档不依赖参数日志开关。源缓冲区和目标句柄在 handler 返回前的寿命、同步由样本维持。

归档目录为本次调用完成时进程当前工作目录下的 `dumps`；按实际需要调用 `CreateDirectoryW`，`ERROR_ALREADY_EXISTS` 表示目录已存在。文件名为 `目标进程映像文件名_0x地址_0x请求大小_True或False.bin`，进程名保留扩展名，地址及大小使用无前导零的小写十六进制，例如 `notepad.exe_0x12340000_0x101_False.bin`。进程名从真实 `NtQueryInformationProcess(ProcessImageFileName)` 的路径末段取得，不使用样本主模块身份替换。同名文件以 `CREATE_ALWAYS` 覆盖；归档函数拥有本次文件句柄、路径和必要的读取缓冲，写完后关闭、释放，不建立进程名称缓存、文件索引或长期状态。

```c
/* memory_int.h；本次真实 handler 调用，原 API 已返回；无项目锁/非 VEH。
 * 原参数、success 只借用至返回；process 保留完整句柄值，address/buffer/size 不按 HOST 位数收窄。
 * HOST 拥有本次文件及必要缓冲，native64 仅同步桥接到该 IO/私有堆所有者。
 * 保护当前错误值；必要查询、读取与文件 IO 实际失败沿 common 致命路径，不返回。 */
void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success);
```

归档辅助操作在自身边界保护 Windows 错误值，保留原 BOOL / NTSTATUS。归档完成后打印包含实际文件路径的行为行；普通参数与结果日志仍沿原 dispatch 规则消费。进程名查询、目录/文件创建、写入、关闭及必要的源读取发生实际失败时，在发现处向初始化已预开的 `trace/runtime-fault.log` 记录一次原始错误与必要地址、大小、已完成量，再按 [common 致命终止](../common.md#致命终止)结束；已经产生的部分文件保留，不静默漏档，不把归档失败伪装为原 API 的错误。不能以未知进程名替代查询失败。Windows 完成进程终止时回收尚未释放的资源。

原调用与查询字段依据：[WriteProcessMemory](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-writeprocessmemory)、[NtQueryInformationProcess 的 ProcessImageFileName](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntqueryinformationprocess)。该归档是已确认的跨进程写入采集策略；其它脱壳、OEP、导入恢复与 dump 仍由仓库外代码承担。

写入行为不改变执行归属。归属由样本装载、分配/映射、改为 X 及 UC 对应接口决定；已受管代码的修改由 [代码一致性](../runtime.md#代码一致性)消费实际字节，不需要写 API 通知。不在 region 的普通模块或宿主 X 页，不因样本发起写请求而自动变成 guest；需要按 guest 执行时由脚本的 UC 改权接口或样本实际 Protect(X) 明确登记。Windows 内部写入不据此解释为样本显式 API 行为。

## 保护转换

```c
/* memory 与 memory_track_code、memory_add_mapped 共用的保护转换；纯函数，任意线程。 */
DWORD memory_host_protection(DWORD p);
DWORD memory_guest_protection(DWORD p, bool x);
bool memory_has_x(DWORD p);
/* 我方撤 X：经 common_protect_guest 使用唯一 g_native_nt.protect 及当前进程伪句柄把本进程 [p, p+n) 设为 protection；不经 guest hook、
 * 不改变两个当前错误值。失败记录 operation=NtProtectVirtualMemory 与实际状态后终止。memory、region、env 定制内存接口共用。 */
void memory_protect_host(gaddr_t p, uint64_t n, DWORD protection);
```

| guest 基础保护 | 宿主基础保护 |
|---|---|
| EXECUTE | READONLY |
| EXECUTE_READ | READONLY |
| EXECUTE_READWRITE | READWRITE |
| EXECUTE_WRITECOPY | WRITECOPY |

`memory_host_protection` 撤 X 时清除仅适用于可执行阶段的 `PAGE_TARGETS_INVALID` / `PAGE_TARGETS_NO_UPDATE` 位，保留其余修饰标志；`memory_guest_protection` 只按影子 X 还原查询视图，不用于提前升级非 X 请求。PAGE_* 基础保护互斥。guest `EXECUTE` 映射为宿主 `PAGE_READONLY`：x64/x86 没有 execute-only 位，Windows 的 `PAGE_EXECUTE` 实际可读不可写；READONLY 既撤 X 供我方 NX 接管，又保持翻译器取指和原生读取可用。`PAGE_NOACCESS` 会让载体自身无法读取该页，不采用。此处只描述我方 NX 干预；样本自身设置的 guard、不可访问保护及其异常属于 Windows 行为，不因 region 存在或 X 为 true 就认领为我方 NX，也不为接管而改写或修补这些行为。

## 我方权限干预的收束

```mermaid
sequenceDiagram
    participant H as Protect HOOK / 样本栈
    participant W as 原 Windows Protect
    participant R as region
    H->>R: 查询本次必要原 X，留局部
    alt 本次需要我方 NX 干预
        H->>W: 以原请求保护调用，旧保护输出留局部
        H->>W: 成功后以去 X 保护再调用一次（CFG 有效目标已建立）
    else host_x 块、样本原有 guard / 不可访问保护或其它无需我方干预的请求
        H->>W: 原保护实参直接调用
    end
    W-->>H: 真实 BOOL / NTSTATUS 和输出
    opt 实际成功
        H->>H: NT 读取实际回写基址和长度
        H->>H: 只修正我方隐藏 X 导致的旧保护输出差异
        H->>R: 既有块提交新逻辑 X；不在 region 内且结果带 X 的页经 memory_track_code 登记
    end
    H-->>H: 按原 ABI 返回样本
```

返回样本前，HOOK 已将实际效果提交给 region。当前逻辑 X 是我方 NX 归属判断的输入，实际是否消费异常按 [runtime 的完整归属条件](../runtime.md#nx-交接)执行，不能只凭 X 或 region 归属接管样本原生异常。

HOOK 在本次权限和输出提交后，用 [call_log_result](../dispatch.md#干预结果标记) 打印我方保护实参改写或旧保护可见值修正的前后局部值及独立返回状态；普通系统模块的原始权限操作不作为我方改写。

```mermaid
sequenceDiagram
    participant H as SEC_IMAGE 映射 HOOK
    participant W as Windows
    participant R as region
    H->>W: 按真实原型执行映像映射
    W-->>H: 实际成功结果、基址和映射范围
    H->>H: 读取实际映像节布局与系统页原保护
    H->>W: 仅对需我方执行接管的映像页去 X，保留样本原生保护边界
    H->>R: 按实际范围记录原逻辑 X 与最终页状态
    H-->>H: 按原 ABI 返回样本
```

普通模块沿[取指归属判定](../region.md#取指归属判定)原生执行；解除映射由 Windows 按实际地址执行，不为后端自身所在的 Unicorn DLL 映像另设拒绝分支：样本对该映像发起解除映射属于样本自身行为，结果由 Windows 决定。

### CFG 有效调用目标

只有原请求为 X 时，后端先让 Windows 按原参数建立或更新执行权限及 CFG，再撤掉我方 X。非 X 请求保持原实参和原返回结果，不为未来可能执行提前建立有效目标。[Windows 保护常量](https://learn.microsoft.com/en-us/windows/win32/memory/memory-protection-constants)规定普通 VirtualProtect 转为 X 默认将目标设为有效，`PAGE_TARGETS_NO_UPDATE` 保留既有 CFG 信息；`PAGE_TARGETS_INVALID` 与 `PAGE_TARGETS_NO_UPDATE` 只适用于各自的可执行阶段。

| 入口 | 动作 |
|---|---|
| 分配（VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex)） | 原保护完整交 Windows；仅原请求含 X 且提交成功后撤 X。非 X 请求不额外改变保护或 CFG |
| 改保护（VirtualProtect(Ex) / NtProtectVirtualMemory） | 原请求完整交 Windows；原请求含 X 且需要接管时成功后撤 X，保留系统已建立的 CFG；旧保护取第一次调用输出并按既有规则修正 |
| 普通映射、脚本 map | 原请求含 X 时按原请求建立后撤 X；非 X 保持原请求 |

撤 X 使用不含执行阶段 CFG 高位的非 X 保护，不再次标记有效目标。原请求的 INVALID、NO_UPDATE 及显式有效目标由 Windows 决定；后端不保存或重建 CFG 位图。第一次真实调用失败按原结果返回；成功后的我方撤 X 失败沿 common 致命路径处理。两次调用之间的 X 窗口属于本次操作，跨线程访问由样本按 Windows 对象前提同步。

x64 CFG 宿主中的 Unicorn 执行循环使用不经 CRT 的跳转实现，机制见 [x64 跳转缓冲区](../runtime.md#x64-跳转缓冲区)。

## 两种 ABI 共用内存策略

memory_hook.c 中的真实原型与分配、改权、查询、映射、释放及解除映射策略共源编译。NT 参数槽按当前编译 ABI 读取，内部实际地址与范围使用 gaddr_t / uint64_t；普通共享绑定使用同一明确布局，不保存 binding_address / target_address 转发记录，不另建 native prepare / committed 收尾协议。memory_register_native 通过 api_register_native 一次登记十个共享 binding，薄入口仅提供正确原型和对应 binding，不保存另一套业务状态。

memory.c 的保护转换、真实范围查询及我方 NX 策略同样共源。region 的表发布和脚本 reservation 仍由取得私有堆与关联 Uc 的 HOST 实现唯一写入；原生读者直接访问同一固定宽度表，原生写入只在这些所有权边界同步调用实际 HOST 函数。桥只传本次调用所需的固定宽度参数，不复制 region 表、锁、脚本归属或实例。loader 临时映射链及 UC 脚本接口只编译 HOST 版本。

原生同原型入口只将本模块静态绑定交给共源 NT 策略，成功、部分完成、Windows 错误及异常时序保持本章既定契约；日志在真实调用帧中报告，不把策略或结果标记搬入另一套通用返回协议。
