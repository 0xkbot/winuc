# 内置 Windows API 策略

源码按模块收拢在 `src/backend/handlers/<模块>/`，模块间引用该目录的模块头，模块内部声明归同目录的 `_int.h`；时间模块使用 `time/h_time.h`。硬件画像与 DXGI 归 `hardware/`，WMI 子模块归 `hardware/wbem/`。各模块接口、状态所有者及真实调用帧的执行边界由下文完整定义。

本文集中定义内置 handler 的职责、真实接口、状态、执行时序与失败边界。各章注明相应 C 模块的声明、状态所有者和资源归属。

handler 以真实原型在原线程、样本环境和样本栈中完成既定干预、日志及自有资源收尾；正常返回、异常展开、Windows 对象的同步和生命周期仍由 Windows 与样本负责。公共调用与待返回日志规则见[调用设计](design/dispatch.md)，导出登记见[符号与绑定](design/api.md#内置登记)，内部辅助操作的错误值与失败规则见[公共能力](design/common.md)。

承载 ABI 与 WoW64 原生 AMD64 的业务算法共源编译，CPU 和资源仍由其所属模块唯一持有；各章只说明实际 ABI 差异，公共分工见[双 ABI 实现归属](design/architecture.md#两种执行-abi-的实现归属)。

[内存](#内存-api-与写入归档) · [线程](#线程控制) · [进程](#进程与反调试) · [时间](#时间视图与纯延时) · [硬件画像](#硬件画像与处理器) · [系统与设备查询](#系统与设备查询) · [WMI](#wmi-查询与对象) · [加密](#系统加密) · [UI](#ui-自动确认)

## 内存 API 与写入归档

### 内存职责

```mermaid
flowchart LR
    api[Windows 分配 / 改权 / 释放 / 映射 / 查询] --> hook[同原型内存 HOOK：直接调用与结果消费]
    hook --> region[region：guest 归属 / 可见 X / 执行缓存版本]
    windows[Windows：提交 / R/W / guard / 文件与 section] --> guest[guest 实际访问语义]
    region --> guest
    module[普通模块自身写入与改权] --> windows
```

内存 HOOK 以真实原型调用 Windows，消费实际结果后向 [region](design/memory.md) 提交登记、权限与缓存变化；内部声明归 memory.h。普通模块定义、登记来源与取指归属归 [region](design/memory.md#归属与登记)。

### 内存 API 处理

| API 组 | 实际效果的消费方式 |
|---|---|
| VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex) | 按原保护真实分配，仅原请求含 X 的提交成功后撤 X，成功后登记原 guest X；NT 使用系统回写范围，Win32 使用返回地址、请求及必要查询 |
| VirtualProtect(Ex) / NtProtectVirtualMemory | 需要我方 NX 干预时先以原请求调用、再撤 X（见 [CFG 有效调用目标](#cfg-有效调用目标)），`host_x` 块及其余请求保留原请求；返回前收束我方旧保护差异，既有块经 region_protect 更新，不在 region 内且结果带 X 的页经 [memory_track_code](design/memory.md#接口与块结构) 登记 |
| VirtualFree(Ex) / NtFreeVirtualMemory | release 成功后按实际范围撤销 region；decommit 成功后只推进全局失效，不计算范围或改写逻辑 X |
| 堆 API | 不注册 HOOK，不登记堆对象或堆返回范围；堆页只经上列改权（[memory_track_code](design/memory.md#接口与块结构)）登记。堆内部的 decommit 不经 HOOK，已登记页之后的取指与访问按 Windows 实际页状态处理（未提交即按[页面语义](design/memory.md#页面语义)投递 AV） |
| MapViewOfFile* / NtMapViewOfSection(Ex) / 解除映射 | 普通映射按干预边界处理保护实参；SEC_IMAGE 只对需要我方接管的实际映像页去 X，返回前提交 region；解除映射按实际范围清理 |
| WriteProcessMemory / NtWriteVirtualMemory | 原参数交 Windows；请求大小大于 `0x100` 且目标不是本进程时，原调用返回后按真实结果归档完整源缓冲区，见[跨进程写入归档](#跨进程写入归档) |
| VirtualQuery(Ex) / NtQueryVirtualMemory | 只改基本信息的可见 Protect / AllocationProtect，按这两个最终值及 region 归属截断 RegionSize，见[基本查询](#基本查询) |

本次 HOOK 使用真实形参与局部值保存所需的原请求、原 X 和返回值；下文按操作定义完整的提交时序。

```mermaid
flowchart LR
    input[HOOK 本次必要输入观察] --> observe[common_observe_read_guest]
    observe -->|观察未取得| original[保留 Windows 原调用]
    intervene[已承担我方 NX 干预] --> required[收束我方干预所需的输出读取 / 旧保护修正 / 系统查询]
    required -->|实际成功| publish[完成 region 登记或更新]
    required -->|实际失败或部分完成| fatal[记录实际参数与状态并终止交接]
```

### 内存接管入口

api 的同原型薄入口将本次静态 binding 交给 memory_hook.c 的共享策略，在原线程、GUEST 环境和样本栈中完成原 Windows 调用、NX 干预、结果消费与日志；期间不持项目锁，也不在 VEH 中运行。原函数经 `API_ORIGINAL(b, 原型)` 取得，形参与返回类型均与原函数相同。

memory_hook.c 的分配、改权、查询、映射、释放和解除映射策略，以及 memory.c 的保护转换、真实范围查询和 NX 策略，按两种 ABI 共源编译。原生 AMD64 NT 入口使用真实 AMD64 原型；参数结构、指针和 SIZE_T 按实际调用 ABI 解释，内部地址与范围使用 gaddr_t / uint64_t，不能以 x86 NT 入口替代原生调用。

PE32 memory 模块唯一持有十项原生 NT 导出，通过 memory_register_native / api_register_exports 在初始化时登记；共享布局在两种 ABI 下相同。binding 不保存 binding_address / target_address 转发描述；原请求、旧保护和结果只在真实调用栈有效，不建立 prepare / committed 回传或通用收尾协议。

region 表发布与脚本 reservation 由取得私有堆和关联 Uc 的 HOST 实现唯一写入；原生读者直接读取同一固定宽度表，写入只在这些所有权边界同步桥接本次固定宽度参数。桥不复制 region 表、锁、归属或实例。loader 临时映射链及 UC 脚本接口只编译 HOST 版本。

Zw* 与 Nt* 为 ntdll 同址别名，经 [api_match](design/api.md#注册与填表) 命中同一绑定；[syscall 门](design/syscall.md#门帧与适配)也以 NT 目标进入同一 HOOK。各操作的成功、部分完成、Windows 错误与异常按下文处理。

### 本进程判定与内部调用

带进程句柄的入口以 [common_same_object](design/common.md#系统入口与对象身份)`(process, GetCurrentProcess())` 判定目标：true 按各操作章节的规则处理；false 时以原实参调用原函数，不提交 region；跨进程写入仅执行[归档策略](#跨进程写入归档)，其它组不打印干预行。不带进程句柄的入口作用于本进程。VirtualAlloc2 / VirtualAlloc2FromApp 的 process 为 NULL 时，本模块同样走本进程处理分支；当前进程伪句柄仍交同一对象身份接口判断。

我方撤 X 统一使用 `memory_protect_host`（[保护转换](#保护转换)）。它经 common 的 `common_protect_guest` 以当前进程伪句柄 `(HANDLE)-1` 执行私有 NT 请求（[common](design/common.md#初始化与状态)）；region 与定制内存接口也使用此函数撤 X。Win32 release 则经 [common_query_guest](design/common.md#系统入口与对象身份) 取得原分配范围。内部地址与长度保留 64 位，不随调用方 ABI 收窄。这两类内部调用都不经过 guest 安装的 hook，也不改变当前错误值。

撤 X 返回失败状态属于我方 NX 干预实际失败，按[致命终止](design/common.md#致命终止)记录 `operation=NtProtectVirtualMemory`、实际状态、地址与长度后终止。Nt 入口在原调用成功后经 `common_copy_required` 读取系统回写的基址与长度（实际读取失败同上终止）。

本模块所称的“实际范围”按操作取得。Nt 入口读取系统回写的基址和长度；Win32 Protect 与非零长度 release 将请求覆盖范围按页对齐。Win32 分配以实际返回地址为起点，以请求地址（为 NULL 时取返回地址）加请求长度向上按页对齐为末尾。映射与零长度 release 按[分配与映射](#分配)中的规则取得完整分配范围。

### 分配

| 条件 | 原调用的保护实参 | 成功后 |
|---|---|---|
| type 不含 `MEM_COMMIT` 与 `MEM_RESERVE`（`MEM_RESET` 等） | 原请求 | 无提交 |
| 只含 `MEM_RESERVE` | 原请求 | 登记实际范围与原 X，不撤 X |
| 含 `MEM_COMMIT`，原保护不含 X | 原请求 | 登记实际范围，不改保护或 CFG |
| 含 `MEM_COMMIT`，原保护含 X | 原请求，包括 CFG 标志 | 成功后仅撤 X，再登记实际范围 |

登记 region 时，含 `MEM_RESERVE` 的新保留范围直接调用 `region_add(实际范围, memory_has_x(protect))`。仅提交路径先对完整实际范围调用一次 `region_protect`，只更新既有块的当前 X、保留 `allocation_x` 和 `host_x`；随后遍历跳过既有块，仅对尚未登记的缺口调用 `region_add`。原调用失败时，将原返回值交给样本，不提交变更。

分配撤 X 时，在本次提交后经 [call_log_result](design/trace.md#干预行为记录) 打印原请求保护、撤 X 后的实际保护与返回值，例如 `VirtualAlloc 保护改写：请求=0x40，实际=0x4，返回=0x1c9c06d0000`；Nt 入口的返回值为 NTSTATUS。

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
```

### 释放

| 入口与类型 | 范围取得 | 成功后 |
|---|---|---|
| Win32 `MEM_RELEASE`，长度为零 | 调用前以 `common_query_guest` 先取得请求地址所在分配的 AllocationBase，再从该基址累加 AllocationBase 相同的连续区段，将范围保存在本次调用栈；请求地址不在任何分配内（查询失败或 `MEM_FREE`）时范围为空，原调用按 Windows 返回失败 | `region_remove` |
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

真实 `MEM_RELEASE` 成功时，同时移除被释放范围的[脚本 reservation 归属](design/memory.md#脚本分配归属)，防止所属实例关闭时重复释放；decommit 保留该归属。Windows 原调用及其结果不变。

```c
/* 释放 */
BOOL memory_virtual_free(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type);
BOOL memory_virtual_free_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type);
NTSTATUS memory_nt_free_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                       ULONG type);
```

### 映射

原调用使用原实参。MapViewOfFile、Ex、ExNuma 与 FromApp 入口以 `FILE_MAP_*` 访问权表达请求；MapViewOfFile3、3FromApp 与 Numa2 使用保护常量。原请求带 X 时，视图由 Windows 按 X 建立，完成 [CFG 有效调用目标](#cfg-有效调用目标)的第一步。

Win32 原调用返回非 NULL，或 Nt 原调用满足 `NT_SUCCESS`（含 `STATUS_IMAGE_NOT_AT_BASE` 等信息状态），且目标为本进程后，HOOK 取得实际视图范围：Nt 入口为系统回写的基址与视图大小；Win32 入口先查询返回地址所属的 AllocationBase，再从该基址经 `common_query_guest` 累加 AllocationBase 相同的连续区段（请求大小可为 0，表示整个 section）。

映像视图（首页 `MEM_IMAGE`）的范围取头部 `SizeOfImage`，不将该范围之外的相邻页纳入映像登记或撤 X。

取得范围后，HOOK 调用 `memory_add_mapped`：按 Windows 实际区段推进至请求范围末尾，已提交段使用实际保护，未提交段按无 X 处理。带 X 的段以 `memory_protect_host` 撤 X，再以原 X 调用 `region_add`；其余段登记为不可执行。SEC_IMAGE 视图与普通视图使用同一路径。

```c
/* memory.h；本承载线程、无项目锁、非 VEH。Windows 映射已成功，范围为本次实际视图。
 * 查询页面并撤 X 后逐段发布 region；true 仅表示至少一段实际撤 X。
 * 查询或撤 X 的实际失败经 common 记录后终止；不转移映射资源所有权。 */
bool memory_add_mapped(gaddr_t base, uint64_t size) UC_ABI(memory_add_mapped);
```

有段被撤 X 时，在提交后经 [call_log_result](design/trace.md#干预行为记录) 打印视图范围与返回值，例如 `MapViewOfFile 映射去 X：基址=0x2a0000，长度=0x3000，返回=0x2a0000`；Nt 入口的返回值为 NTSTATUS。样本经 LoadLibrary 等装载的模块由 Windows 原生映射，不经本 HOOK，按普通模块原生执行。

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
```

### 解除映射

目标为本进程时，HOOK 在调用前以与 Win32 release 相同的方式（先查询地址所属的 AllocationBase，再从该基址累加同属此分配的连续区段）取得视图范围，并保存在局部变量中；地址不在任何分配内时，范围为空。原调用成功后，HOOK 对该范围调用 `region_remove`。`MEM_PRESERVE_PLACEHOLDER` 使视图变回占位符时，也撤销对应 region。调用失败时不提交变更。

```c
/* 解除映射 */
BOOL memory_unmap_view_of_file(const api_binding_t *b, LPCVOID address);
BOOL memory_unmap_view_of_file_ex(const api_binding_t *b, PVOID address, ULONG flags);
BOOL memory_unmap_view_of_file2(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
NTSTATUS memory_nt_unmap_view_of_section(const api_binding_t *b, HANDLE process, PVOID address);
NTSTATUS memory_nt_unmap_view_of_section_ex(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
```

### 改权

调用前，HOOK 用 `region_lookup` 读取首页状态。如果首页在 region 内且 `host_x` 为 false，HOOK 会在本次调用栈上保存该块的 `current_x`，用于在成功后修正旧保护输出。

原 Windows 调用成功后，`memory_commit_protection` 先对完整实际生效范围调用一次 `region_protect`，更新既有块的当前 X、保留 `allocation_x` 和 `host_x`，再遍历处理各块撤 X 与缺口登记。Win32 入口根据原请求对齐范围；NT 入口读取系统回写的基址和长度。

| 请求 | 原调用 | 成功后 |
|---|---|---|
| 含 X | 原请求（第一次调用） | 完整范围的 `region_protect(范围, true)` 已更新既有块；非 `host_x` 块以 `memory_host_protection(protect)` 撤 X，`host_x` 块保留宿主 X；不在 region 内的页经 `memory_track_code`（`MEM_IMAGE` 页置 `host_x` 保留宿主 X，其余页撤 X 并登记） |
| 不含 X | 原请求 | 完整范围的 `region_protect(范围, false)` 更新既有块，不登记缺口 |

旧保护输出取 Windows 回报的首页旧保护。首页属于 region 内非 `host_x` 块时，HOOK 将其修正为 `memory_guest_protection(旧保护, 调用前 current_x)`；否则保持原样。第一次调用失败时，HOOK 将原返回值交给样本，不提交变更，也不修正输出。

撤 X 或修正旧保护时，在本次提交后经 [call_log_result](design/trace.md#干预行为记录) 打印本次请求保护、最终宿主保护、样本可见旧保护与返回值，例如 `VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1`；Nt 入口的返回值为 NTSTATUS。本次调用既未撤 X、也未修正旧保护输出时，不打印干预行，结果仍由参数日志的结果行记录。

`memory_track_code` 的 bool 结果只表示本次真实撤 X，Protect 完成处理把各段是否真实撤 X 合并为 `removed`，据此决定是否打印干预行。仅登记 `MEM_IMAGE` 并保留宿主 X 时，不按撤 X 打印保护改写；旧保护确有修正时仍沿原规则报告。

```c
/* 改权 */
BOOL memory_virtual_protect(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD protect, PDWORD previous);
BOOL memory_virtual_protect_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD protect,
                               PDWORD previous);
BOOL memory_virtual_protect_from_app(const api_binding_t *b, PVOID address, SIZE_T size, ULONG protect,
                                     PULONG previous);
NTSTATUS memory_nt_protect_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                          ULONG protect, PULONG previous);
```

### 基本查询

VirtualQuery(Ex) 返回非零，或 NtQueryVirtualMemory 以 `MemoryBasicInformation` 成功后，HOOK 对 `MEM_FREE` 输出保持原样。对于其余基本查询输出，HOOK 先保留本次 Windows 返回的原始 Protect / AllocationProtect，再从 BaseAddress 开始，在该原生区段内按系统页查询 region；遇到已登记块时直接推进至块末尾。每段都使用同一对原始保护值计算最终可见值，不能用已修正的首页输出计算后续段。

| 当前页归属 | 可见 Protect | 可见 AllocationProtect |
|---|---|---|
| region 内 | `memory_guest_protection(原始 Protect, current_x)` | `memory_guest_protection(memory_host_protection(原始 AllocationProtect), allocation_x)` |
| region 外 | 原始 Protect | 原始 AllocationProtect |

本次输出以首页的归属和可见保护值为准。遇到 region 归属或上述任一最终可见值不同的首个页时，HOOK 把 RegionSize 截断至该页起点。非页对齐的 region 边界推进至下一采样页，不作字节截断。AllocationProtect 按登记 X 收束我方撤 X 的查询视图，不改写非 X 原请求的系统结果。其它信息类原样返回，查询修正不打印干预行。

分区依据来自当前状态契约：`memory_add_mapped` 按映像各原生保护区段登记，因此相邻段的 `allocation_x` 可以不同；之后跨段 Protect 只统一 `current_x`、保留 `allocation_x`。当同一个原生查询输出覆盖这些段时，仅比较 `current_x` 无法保证最终 AllocationProtect 相同。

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

```c
/* 基本查询 */
SIZE_T memory_virtual_query(const api_binding_t *b, LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
SIZE_T memory_virtual_query_ex(const api_binding_t *b, HANDLE process, LPCVOID address,
                               PMEMORY_BASIC_INFORMATION info, SIZE_T length);
NTSTATUS memory_nt_query_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
                                        MEMORY_INFORMATION_CLASS info_class, PVOID info, SIZE_T length,
                                        PSIZE_T returned);
```

### 保护转换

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

`memory_host_protection` 撤 X 时清除仅适用于可执行阶段的 `PAGE_TARGETS_INVALID` / `PAGE_TARGETS_NO_UPDATE` 位，保留其余修饰标志；`memory_guest_protection` 只按影子 X 还原查询视图，不用于提前升级非 X 请求。PAGE_* 基础保护互斥。

guest `EXECUTE` 映射为宿主 `PAGE_READONLY`，撤 X 后仍允许翻译器读取指令字节；不使用会阻止该读取的 `PAGE_NOACCESS`。此转换只服务我方 NX 干预，保留请求中的其它修饰位。原生执行 AV 是否被认领按 [NX 交接](design/runtime.md#nx-交接)的完整条件判断，不因 region 命中而恢复或修补样本保护。

### 我方权限干预的收束

```mermaid
sequenceDiagram
    participant S as 样本
    participant H as Protect HOOK / 样本栈
    participant W as Windows
    participant R as region
    S->>H: 请求修改页面保护
    H->>R: 读取首页是否需修正旧保护及其原逻辑 X
    H->>W: 将原请求和旧保护输出指针传给原 Protect
    W-->>H: BOOL / NTSTATUS；成功时回写输出
    alt 原调用失败
        H-->>S: 按原 ABI 返回原结果，不提交 region
    else 原调用成功
        H->>H: NT 入口读取系统回写范围；Win32 入口按请求对齐
        H->>R: 按实际范围区分既有块、host_x 块及缺口
        opt 原请求含 X 且本段需要我方 NX
            H->>W: 经私有 NT 入口撤 X，保留 guard 等其它修饰位
            W-->>H: 实际状态；失败沿 common 致命路径
        end
        H->>R: 更新既有块逻辑 X；需要时登记缺口
        H->>H: 按调用前首页逻辑 X 修正原旧保护输出槽
        H->>H: 有实际干预时记录局部结果
        H-->>S: 按原 ABI 返回原结果
    end
```

返回样本前，HOOK 已将实际效果提交给 region。当前逻辑 X 是我方 NX 归属判断的输入，实际是否消费异常按 [runtime 的完整归属条件](design/runtime.md#nx-交接)执行，不能只凭 X 或 region 归属接管样本原生异常。

HOOK 在本次权限和输出提交后，用 [call_log_result](design/dispatch.md#干预结果标记) 打印我方保护实参改写或旧保护可见值修正的前后局部值及独立返回状态；普通系统模块的原始权限操作不作为我方改写。

```mermaid
sequenceDiagram
    participant S as 样本
    participant H as SEC_IMAGE 映射 HOOK
    participant W as Windows
    participant R as region
    S->>H: 请求映射 SEC_IMAGE
    H->>W: 按真实原型执行映像映射
    W-->>H: 实际成功结果、基址和映射范围
    H->>H: 读取 SizeOfImage 与各系统页实际保护
    H->>W: 仅对需我方执行接管的映像页去 X，保留样本原生保护边界
    H->>R: 按实际页保护登记原逻辑 X
    H-->>S: 按原 ABI 返回映射结果
```

普通模块沿[取指归属判定](design/memory.md#取指归属判定)原生执行；解除映射由 Windows 按实际地址执行，不为后端自身所在的 Unicorn DLL 映像另设拒绝分支：样本对该映像发起解除映射属于样本自身行为，结果由 Windows 决定。

#### CFG 有效调用目标

只有原请求为 X 时，后端先让 Windows 按原参数建立或更新执行权限及 CFG，再撤掉我方 X。非 X 请求保持原实参和原返回结果，不为未来可能执行提前建立有效目标。[Windows 保护常量](https://learn.microsoft.com/en-us/windows/win32/memory/memory-protection-constants)规定普通 VirtualProtect 转为 X 默认将目标设为有效，`PAGE_TARGETS_NO_UPDATE` 保留既有 CFG 信息；`PAGE_TARGETS_INVALID` 与 `PAGE_TARGETS_NO_UPDATE` 只适用于各自的可执行阶段。

| 入口 | 动作 |
|---|---|
| 分配（VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex)） | 原保护完整交 Windows；仅原请求含 X 且提交成功后撤 X。非 X 请求不额外改变保护或 CFG |
| 改保护（VirtualProtect(Ex) / NtProtectVirtualMemory） | 原请求完整交 Windows；原请求含 X 且需要接管时成功后撤 X，保留系统已建立的 CFG；旧保护取第一次调用输出并按既有规则修正 |
| 普通映射、脚本 map | 原请求含 X 时按原请求建立后撤 X；非 X 保持原请求 |

撤 X 使用不含执行阶段 CFG 高位的非 X 保护，不再次标记有效目标。原请求的 INVALID、NO_UPDATE 及显式有效目标由 Windows 决定；后端不保存或重建 CFG 位图。第一次真实调用失败按原结果返回；成功后的我方撤 X 失败沿 common 致命路径处理。两次调用之间的 X 窗口属于本次操作，跨线程访问由样本按 Windows 对象前提同步。

x64 CFG 宿主中的 Unicorn 执行循环使用不经 CRT 的跳转实现，机制见 [x64 跳转缓冲区](design/translation.md#x64-跳转缓冲区)。

### 写入与行为日志

样本显式调用 WriteProcessMemory / NtWriteVirtualMemory 按真实入口、原参数交 Windows，原完成量指针非 NULL 时不替换，为 NULL 时也原样传入。普通 API 参数与返回日志沿 dispatch 的实际导出名、SDK 签名和真实返回记录保留；NtWriteVirtualMemory 的准确 NT 原型由签名输入声明。后端不替换完成量输出，不补写样本输出，不为跟踪而读取完成量，也不补救 Windows 自身的错误、异常或保护变化。

```c
/* 写入：原完成量指针不替换、不读取。 */
BOOL memory_write_process_memory(const api_binding_t *b, HANDLE process, LPVOID address,
    LPCVOID buffer, SIZE_T size, SIZE_T *written);
NTSTATUS memory_nt_write_virtual_memory(const api_binding_t *b, HANDLE process, PVOID address,
    PVOID buffer, SIZE_T size, PSIZE_T written);
```

### 跨进程写入归档

`WriteProcessMemory`（kernel32 / kernelbase 的真实直接导出）与 `NtWriteVirtualMemory` 共用归档规则，NT 入口同时覆盖 Zw 同址别名、syscall 门及 WoW64 原生 AMD64。先按原参数完成真实 Windows 调用，包括原完成量指针及 NULL；随后只在请求大小严格大于 `0x100` 且进程对象不是本进程时归档。Win32 返回非零对应 `True`，NT 使用 `NT_SUCCESS(status)` 对应 `True`，其余对应 `False`；失败和部分完成的失败状态同样保存全部请求数据，不根据完成量裁剪。

归档内容为本次源缓冲区 `[buffer, buffer + size)`，不回读目标进程，不替换、读取或补写完成量输出。调用抛出异常而未正常返回时，沿 Windows 原帧分派与展开，没有返回状态，不归档该次调用。归档不依赖参数日志开关。源缓冲区和目标句柄在 handler 返回前的寿命、同步由样本维持。

原调用返回后，归档以相对路径 `dumps` 和 `dumps\文件名` 创建目录及文件，使用各次文件操作时进程的当前工作目录，不保存调用开始时的目录。`CreateDirectoryW` 失败且 `GetLastError() == ERROR_ALREADY_EXISTS` 时沿用已有目录。文件名为 `目标进程映像文件名_0x地址_0x请求大小_True或False.bin`，进程名保留扩展名，地址及大小使用无前导零的小写十六进制，例如 `notepad.exe_0x12340000_0x101_False.bin`。进程名从真实 `NtQueryInformationProcess(ProcessImageFileName)` 的路径末段取得，不使用样本主模块身份替换。

同名文件以 `CREATE_ALWAYS` 覆盖；归档函数拥有本次文件句柄、路径和必要的读取缓冲，写完后关闭、释放，不建立进程名称缓存、文件索引或长期状态。

```c
/* memory_int.h；本次真实 handler 调用，原 API 已返回；无项目锁/非 VEH。
 * 原参数、success 只借用至返回；process 保留完整句柄值，address/buffer/size 不按 HOST 位数收窄。
 * HOST 拥有本次文件及必要缓冲，native64 仅同步桥接到该 IO/私有堆所有者。
 * 保护当前错误值；必要查询、读取与文件 IO 实际失败沿 common 致命路径，不返回。 */
void memory_archive_write(uint64_t process, gaddr_t address, gaddr_t buffer,
    uint64_t size, bool success);
```

归档辅助操作在自身边界保护 Windows 错误值，保留原 BOOL / NTSTATUS。归档完成后打印包含实际文件路径的行为行；普通参数与结果日志仍沿原 dispatch 规则消费。进程名查询、目录/文件创建、写入、关闭及必要的源读取发生实际失败时，在发现处向初始化已预开的 `trace/runtime-fault.log` 记录一次原始错误；写入失败还记录该块的源地址、请求大小与实际已写字节数。随后按 [common 致命终止](design/common.md#致命终止)结束；已经产生的部分文件保留，不静默漏档，不把归档失败伪装为原 API 的错误。不能以未知进程名替代查询失败。Windows 完成进程终止时回收尚未释放的资源。

原调用与查询字段依据：[WriteProcessMemory](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-writeprocessmemory)、[NtQueryInformationProcess 的 ProcessImageFileName](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntqueryinformationprocess)。该归档是已确认的跨进程写入采集策略；其它脱壳、OEP、导入恢复与 dump 仍由仓库外代码承担。

写入行为不改变执行归属。归属由样本装载、分配/映射、改为 X 及 UC 对应接口决定；已受管代码的修改由 [代码一致性](design/translation.md#代码一致性)消费实际字节，不需要写 API 通知。不在 region 的普通模块或宿主 X 页，不因样本发起写请求而自动变成 guest；需要按 guest 执行时由脚本的 UC 改权接口或样本实际 Protect(X) 明确登记。Windows 内部写入不据此解释为样本显式 API 行为。

## 线程控制

线程创建 API 成功后，handler 登记真实线程对象；Suspend/Resume 则直接调用 Windows。对于受管线程，本模块的 Get/Set 直接操作实际绑定 Uc 的虚拟 CPU。系统 CONTEXT 仅作为本次调用栈上的输入输出格式，后端不保存线程期镜像。

### 线程职责

样本负责目标线程的暂停、调用顺序和生命周期。handler 不检查是否已暂停，不处理未同步 Get/Set 的行为，不建立软件计数、协作等待、修改组掩码或待应用请求。

虚拟 CPU 不是承载线程的实时 HOST/JIT 现场。Get/Set 不恢复任意 HOST 暂停点，不额外要求目标先退出仿真。Uc CPU 同时服务公开寄存器接口、hook 和实际执行；本模块不另建权威副本。原生现场交接归 [runtime](design/runtime.md#环境切换)。

依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) 要求先暂停目标才取得有效上下文；[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) 明确运行中 Set 的结果不可预测。

这些是样本调用前提，不是后端预检。挂起计数和实际暂停/恢复结果归 [SuspendThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-suspendthread) 与 [ResumeThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-resumethread)。

### 线程接口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void thread_register_native(void);
```

api_exports.c 的 Suspend/Resume 同原型入口直接调用各自的原 Windows 绑定，不经过空转发。创建与 Get/Set 的共享实现如下。这些实现均在本承载线程、样本栈和样本环境中运行，不持后端数据锁，也不在 VEH 中执行。创建返回的原句柄仍归样本，runtime 只持有自己的副本：

```c
struct _PS_ATTRIBUTE_LIST;
typedef NTSTATUS (NTAPI *thread_start_t)(PVOID parameter);
HANDLE thread_create(const api_binding_t *b, LPSECURITY_ATTRIBUTES security, SIZE_T stack_size,
    LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id);
HANDLE thread_create_remote(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags, LPDWORD id);
HANDLE thread_create_remote_ex(const api_binding_t *b, HANDLE process, LPSECURITY_ATTRIBUTES security,
    SIZE_T stack_size, LPTHREAD_START_ROUTINE start, LPVOID parameter, DWORD flags,
    LPPROC_THREAD_ATTRIBUTE_LIST attributes, LPDWORD id);
NTSTATUS thread_nt_create_ex(const api_binding_t *b, PHANDLE handle, ACCESS_MASK access,
    POBJECT_ATTRIBUTES object_attributes, HANDLE process, thread_start_t start, PVOID parameter,
    ULONG flags, SIZE_T zero_bits, SIZE_T commit, SIZE_T reserve, struct _PS_ATTRIBUTE_LIST *attributes);
uintptr_t thread_begin_ex(const api_binding_t *b, void *security, unsigned stack_size,
    unsigned (__stdcall *start)(void *), void *parameter, unsigned flags, unsigned *id);
BOOL thread_get_thread_context(const api_binding_t *b, HANDLE thread, CONTEXT *context);
BOOL thread_set_thread_context(const api_binding_t *b, HANDLE thread, const CONTEXT *context);
NTSTATUS thread_nt_get_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context);
NTSTATUS thread_nt_set_context_thread(const api_binding_t *b, HANDLE thread, CONTEXT *context);
```

handler 通过 `runtime_thread_cpu` 取得按线程对象身份定位的实际绑定 Uc；定位和锁归 runtime，handler 在锁外完成转换和 CPU 读写。没有实际 Uc 绑定的目标调用原 Windows 入口。真实线程与实际执行调用维持记录及执行资源的有效期，样本负责操作时的同步；后端不为错误的生命周期使用建立引用或额外拒绝。

### 控制流操作时序

```mermaid
sequenceDiagram
    participant S as 样本调用方
    participant H as 同原型 handler
    participant V as 目标 Uc 虚拟 CPU
    participant W as Windows
    S->>H: SuspendThread / NtSuspendThread
    H->>W: 原型直接调用
    W-->>S: 原始计数或失败
    S->>H: GetThreadContext
    H->>V: 读取虚拟寄存器
    H-->>S: 按请求组写出 CONTEXT
    S->>H: SetThreadContext
    H->>V: 合入请求组并直接写入
    Note over H,V: PC 写入复用 Unicorn 原有寄存器写入语义
    H-->>S: 本次写入结果
    S->>H: ResumeThread / NtResumeThread
    H->>W: 原型直接调用
    W-->>S: 原始计数或失败
```

Get 在调用栈上使用临时 CONTEXT，从目标虚拟 CPU 导出 GPR、PC、EFlags、x87/SSE、AVX 和虚拟调试寄存器，再按 guest 请求的寄存器组写出。Set 从同一虚拟 CPU 取得未请求的组，把本次 guest 请求的组复制到临时 CONTEXT，并在本次 handler 返回前直接写回目标。局部寄存器组选择只用于本次复制，不存入线程或实例；后端不在后台发布现场，也不等到未来执行边界再合并。

x86 的浮点权威格式为 FXSAVE：Get 的 FLOATING_POINT 请求转换为 FNSAVE，Set 仅选择 FLOATING_POINT 时将 x87 合入现有 FXSAVE，同时选择 EXTENDED_REGISTERS 时以后者为准。x64 顶层 MxCsr 随 FP 寄存器组一并处理。AVX 组件定位和复制使用系统 CONTEXT/XSTATE 布局，规则归 [common](design/context.md#context-访问)。Dr0/1/2/3/6/7 读写目标 Uc 的虚拟寄存器，不安装到硬件、不触发仿真硬件断点。

读取 ContextFlags 和复制 CONTEXT/AVX 输出均直接访问本进程指针；读取 ContextFlags 或复制 CONTEXT 载荷时发生的实际访问违例、分页读失败，在本次 CONTEXT 转换的 SEH 边界内转为访问失败结果。系统布局与本次输入消费直接使用局部 CONTEXT，不经 NtReadVirtualMemory / NtWriteVirtualMemory；handler 不预查参数、权限或挂起状态。受管 Get/Set 按 NT 状态返回结果，Win32 入口使用 RtlNtStatusToDosError 与 SetLastError 转换，成功时保留当前错误值。未受管入口原样调用 Windows。该结果边界不包围普通原生调用或其它异常。

### 线程入口、回调与生命周期

CreateThread、当前进程的 CreateRemoteThread / CreateRemoteThreadEx、NtCreateThreadEx、_beginthreadex 的同原型 handler 以原参数调用 Windows，实际成功后把返回的真实线程对象交 runtime_thread_created。kernel32 / kernelbase 的直接导出、ntdll、ucrtbase / msvcrt 由各自绑定承接。创建标志、入口、参数、返回值和错误值保持原 API 行为，不改写为暂停创建；远程进程的请求仍只由 Windows 执行。

```mermaid
sequenceDiagram
    participant S as 样本
    participant H as 创建 handler
    participant W as Windows
    participant T as runtime 私有样本线程索引
    S->>H: 原创建参数
    H->>W: 真实创建调用
    opt 子线程先运行
        W->>T: 首次样本 NX 登记身份并补本线程资源
    end
    W-->>H: 原句柄 / NT 状态及输出
    H->>T: 成功后按真实对象登记或合并身份
    H-->>S: 原 API 结果
```

runtime_thread_created 借用创建结果，并独立取得身份句柄，后端按真实对象合并，不保留第二份创建线程列表。NtCreateThreadEx 的输出仅在系统调用成功后按既有 guest 读取边界取得。_beginthreadex 的句柄由调用方关闭；_beginthread 的返回句柄会由 CRT 自动关闭，不把它按 _beginthreadex 方式登记，仍保留其原生调用与 runtime 接入路径。依据：[CRT 线程入口](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/beginthread-beginthreadex)。

APC、线程池、计时器、等待和 TLS/FLS 的原始入口、通知和资源均保留，并交 Windows 管理。实际样本 NX 接入与创建成功后的登记共同维护样本暂停索引。Python 公开调用取得承载资源不构成样本登记；同一线程只有一份 runtime 记录，见 [runtime](design/runtime.md#线程登记与回收)。

RaiseException、NtRaiseException、NtContinue、RtlRestoreContext、RtlUnwind[Ex]、线程退出及终止沿真实原帧进入 Windows。仿真故障与 TLS 收尾分别见[异常交接](design/exception.md)和 [TLS 处理器](design/loader.md#静态-tls-与真实线程通知)。

AddVectoredExceptionHandler 的真实登记和我方 NX 链首维护仍由 runtime 的同原型入口完成，RemoveVectoredExceptionHandler 与 VCH 交 Windows；不改变既定异常认领范围。

### 线程的 WoW64 原生入口

WoW64 native64 NtCreateThreadEx、NtGetContextThread、NtSetContextThread 使用真实 AMD64 原型。native64 NtSuspendThread / NtResumeThread 直接进入 Windows，日志使用普通导出识别，不登记空转发 HOOK。受管 Get/Set 通过当前帧固定布局 CPU/虚拟调试寄存器临时值同步访问唯一 Uc 状态，不缓存线程 CONTEXT。

原生 64 位调用帧以[原生现场接口](design/context.md#wow64-原生-amd64-适配契约)建立临时 AMD64 系统布局，共用 runtime 的 CPU 字段映射。Get 从 Uc 导出临时现场，由 RtlCopyContext 按调用方请求复制基础组；AVX 按调用方请求的 XSTATE 特性掩码定位，保留调用方的布局及压缩掩码，并补充顶层 MxCsr。Set 先从 Uc 建立完整临时现场，再由 RtlCopyContext 合入请求组，转换后在本次 handler 返回前写回同一 Uc。

原 NTSTATUS 直接作为线程接口结果；实际参数访问 AV / 分页失败只在本次复制边界转为 STATUS_ACCESS_VIOLATION，原 Windows 调用、系统布局建立和 Uc 访问均在该边界之外。依据：[CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)。

RtlAddVectoredExceptionHandler 在真实注册成功且 First 非零后，由本次 ABI 的真实调用帧直接调用 runtime_veh_rehead，将所属 Windows 链上的后端 VEH 重新置首。两种 ABI 共用 context_veh.c 的算法，各自持有链句柄和叶锁；内部 Add/Remove 的实际失败在锁外经 common_failure_fatal 记录并终止。辅助操作保留原 guest 注册后的错误值，原注册失败或 First 为零时直接返回原结果。

Windows 对非零 First 及实际返回值的定义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

```c
bool thread_cpu_read_owner(uint64_t handle, uint64_t packet);
void thread_cpu_write_owner(uint64_t handle, uint64_t packet, uint32_t flags);
```

thread_int.h 中的 thread_cpu_packet_t 由本次 AMD64 调用帧拥有，固定布局为 `runtime_cpu_state_t cpu; uint64_t debug[6];`，debug 顺序为 DR0/1/2/3/6/7。thread_cpu_read_owner 在目标线程没有绑定 Uc 时返回 false，由调用方使用原 Windows 接口；thread_cpu_write_owner 只在同一调用帧的读取成功后提交本次请求的寄存器组。两函数通过 runtime_thread_cpu 按完整句柄匹配目标线程；样本维持调用时的同步。packet 仅借用至函数返回，调用时不持项目锁，也不在 VEH 中执行。写入接口的 flags 不含当前架构标记，只保留本次请求的寄存器组，用于虚拟调试寄存器与 PC / 段缓存的实际 UC 写入语义。

原生 AMD64 的 Get/Set 与承载 ABI 共用请求组、实际 guest 访存和结果处理算法。调用实际 C32 Unicorn 的 CPU 获取、提交及线程登记仍通过同步实际 ABI 桥完成；局部 CONTEXT 和 XSTATE 操作使用当前真实调用帧的 Windows 布局。CPU/debug packet 是本次借用的固定布局，不建立第二份 CPU 或延迟应用状态。

### 线程范围之外

不模拟系统调度、完整子进程环境或真实远程注入。

## 进程与反调试

process 通过同原型 HOOK 处理[主模块身份与路径](#初始化样本的主模块身份)、进程查询和反调试，Windows 管理实际线程、对象及资源。[子进程](#子进程)与[执行策略边界](#执行策略边界)不注册 HOOK。共享实现在 `process.c`，内部声明归 `process.h`；状态见[进程状态](#进程状态)，导出登记见 [api](design/api.md#内置登记)。

### 初始化样本的主模块身份

[loader](design/loader.md#职责) 在 EXE 初始化时把 PEB.ImageBaseAddress 写为样本基址，关闭初始化实例时恢复；DLL 初始化不替换主模块。下表定义主模块身份处理与路径 HOOK 的范围：

| 入口 | 当前处理 |
|---|---|
| `GetModuleHandleW(NULL)`、`GetModuleHandleExW(…, NULL, …)` | 不注册 HOOK，由 Windows 消费当前进程的模块身份 |
| `FindResourceW(NULL, …)`、`FindResourceExW(NULL, …)`、`LoadResource(NULL, …)` | 不注册 HOOK，资源查找交 Windows |
| `LoadStringA/W(NULL, …)`、`K32GetModuleBaseNameW(GetCurrentProcess(), NULL, …)` | 不注册 HOOK，使用原 Windows 入口 |
| `LoadIconW(NULL, …)` | 不注册 HOOK；NULL 实例的系统预定义图标语义见 [LoadIconW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-loadiconw) |
| `GetModuleFileNameA/W(NULL, …)` | HOOK：NULL 视同当前 PEB.ImageBaseAddress 所指模块；该模块为样本模块时，按下文样本模块路径处理 |
| `GetModuleFileNameA/W(样本模块, …)` | HOOK：返回 `loader_path()` 的原路径，不暴露[指定基址](design/loader.md#指定基址)副本路径，不受样本是否正在执行影响 |
| `K32GetModuleFileNameExA/W`、psapi 的 `GetModuleFileNameExA/W` | HOOK：进程参数为本进程（`common_same_object`）且模块按上两行的规则为样本模块时同上；同址别名沿 api 的实际地址匹配 |

直接导出登记见 [api](design/api.md#内置登记)。

对于样本模块路径，HOOK 写出 `loader_path()` 的原路径；A 版本先以 `CP_ACP` 整体转换，再按字节截断。两组入口的当前输出契约如下：

| 情形（`len` 为不含 NUL 的路径长度） | `GetModuleFileNameA/W` | `K32GetModuleFileNameExA/W` |
|---|---|---|
| `size > len` | 写入路径与 NUL，返回 `len`，LastError 置 0 | 写入路径与 NUL，返回 `len`，LastError 不变 |
| `0 < size <= len` | 截断为 `size - 1` 个字符加 NUL，返回 `size`，LastError 为 `ERROR_INSUFFICIENT_BUFFER` | 截断为 `size - 1` 个字符加 NUL，返回 `size - 1`，LastError 不变 |
| `size == 0` | 不写，返回 0，LastError 为 `ERROR_INSUFFICIENT_BUFFER` | 同左 |

系统接口的缓冲语义见 [GetModuleFileNameW](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulefilenamew)及 [GetModuleFileNameExW](https://learn.microsoft.com/en-us/windows/win32/api/psapi/nf-psapi-getmodulefilenameexw)，样本路径输出按上表执行。其余参数情形，以及 module 为 NULL 但当前 PEB.ImageBaseAddress 不指向样本模块的情形，均按原形参调用原目标。

```c
/* 调用方为 api_exports.c 的薄包装：本承载线程、样本环境与原调用帧，Unicorn 已停，无项目锁，非 VEH。 */
DWORD process_get_module_file_name_w(const api_binding_t *b, HMODULE module, LPWSTR name, DWORD size);
DWORD process_get_module_file_name_a(const api_binding_t *b, HMODULE module, LPSTR name, DWORD size);
DWORD process_get_module_file_name_ex_w(const api_binding_t *b, HANDLE process, HMODULE module,
                                        LPWSTR name, DWORD size);
DWORD process_get_module_file_name_ex_a(const api_binding_t *b, HANDLE process, HMODULE module,
                                        LPSTR name, DWORD size);
```

### 进程状态

process 不持有运行期可变状态。样本模块和路径分别借用 [loader](design/loader.md#状态) 的 `loader_module()` 与 `loader_path()`；runtime 沿原 Unicorn 生命周期处理停止与继续。

### 进程查询入口

本模块使用 `common_same_object` 判断本进程身份，反调试结果见下一节。GetProcessAffinityMask 仅对当前进程将 system_mask 写为硬件画像，并在实际改写后记录画像行；process_mask 与调用返回值取 Windows 结果。其它进程保留原查询输出及普通返回日志，不记录画像干预。后端初始化第 7 步由 process_init 清零 PEB.BeingDebugged / NtGlobalFlag。

```c
void process_init(void);
BOOL process_is_debugger_present(const api_binding_t *b);
BOOL process_check_remote_debugger_present(const api_binding_t *b, HANDLE process, PBOOL present);
NTSTATUS process_nt_query_information_process(const api_binding_t *b, HANDLE process, PROCESSINFOCLASS info_class,
                                               PVOID info, ULONG length, PULONG returned);
BOOL process_get_process_affinity_mask(const api_binding_t *b, HANDLE process, PDWORD_PTR process_mask,
                                        PDWORD_PTR system_mask);
```

### Wine 亲和性兼容

项目固定的 Wine 12.0-rc2 使用 `wine-peb-affinity.patch`，恢复 Wine 11.0 的进程、线程亲和性掩码来源：这些接口将本进程 `PEB.NumberOfProcessors` 交给 `get_system_affinity_mask(ULONG num_cpus)`，生成指针宽度内的掩码。WinUc 初始化仍按硬件画像设置 PEB32/64 为 24；本进程的亲和性查询和合法位判断因而使用同一画像范围。

依据是 [Wine 11.0 的 virtual.c](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/unix/virtual.c) 与当前固定 Wine 12.0-rc2 的 `ntdll/unix/unix_private.h`、`process.c`、`thread.c`、`env.c` 源码观察。该算法同时服务进程和线程亲和性的查询、设置，不只作用于 `NtSetInformationProcess` 的一次调用。Wine 12 在创建 PEB 前通过 `virtual_get_system_info` 初始化共享页，该函数继续传入 Unix `cpu_count`，保持 Wine 原有的启动及基础系统信息行为；不从尚未创建的 PEB 取值。WinUc 的固定系统信息仍由硬件画像策略应答。

后端仍将原始 NT 请求交给 Wine；兼容补丁不裁剪请求、不在 WinUc 中生成成功结果，也不更改 Wine 的线程创建和调度流程。实际线程继续由 Linux 调度。该兼容只恢复旧版的可见掩码来源，不增加 Linux 在线 CPU，也不提供 24 个独立 vCPU；亲和性投递到 Linux 后的结果沿原平台实现处理。

### 反调试

| 入口 | 固定结果 |
|---|---|
| IsDebuggerPresent | FALSE |
| 当前进程 CheckRemoteDebuggerPresent | 输出 FALSE，返回 TRUE |
| 当前进程 ProcessDebugPort / ProcessDebugFlags | 输出 ULONG_PTR 0 / ULONG 1，返回成功 |
| 当前进程 ProcessDebugObjectHandle | 输出 NULL，返回 STATUS_PORT_NOT_SET；ReturnLength 为当前位数 HANDLE 宽度 |
| SystemKernelDebuggerInformation | enabled=FALSE、not_present=TRUE，返回成功 |
| PEB BeingDebugged / NtGlobalFlag | process_init 在 guest 执行前清零；不切换 PEB |
| 非当前进程及表外信息类 | 原查询结果 |

当前进程按真实 Windows 对象身份定位。没有打开再关闭调试对象的步骤；两种位数均直接写上述固定结果。结构长度协商属于输出协议，不增加参数或句柄预检。

### 本进程退出

一份样本使用一个承载进程。`exit`、`_exit`、`_Exit`、`quick_exit`、`ExitProcess`、`RtlExitUserProcess`、`TerminateProcess` 和 `NtTerminateProcess` 不注册退出专用 HOOK，沿普通原生调用或 syscall 门交 Windows。调用参数日志保留；CRT 自己调度退出回调、析构和缓冲处理，样本回调取指经 NX，执行后返回原 CRT/Windows 帧。后端不登记替代回调表、不另调 `_cexit`，不把真实进程退出转换为库调用返回。

[ExitProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitprocess) 的退出顺序是先终止其它线程，再发送 DLL_PROCESS_DETACH，最后结束调用线程；[TerminateProcess](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-terminateprocess) 不执行 DLL 终止通知。两者保持各自行为，不补统一收尾。退出码由进程外的启动方取得。

| 事件 | 结果 |
|---|---|
| 真正结束承载进程 | `uc_emu_start` 及 Python 调用不返回；不执行其后的同进程清理代码 |
| 脚本调用的样本例程 ret | 进入脚本布置的返回地址，按原执行条件停止 |
| ExitThread 或 Windows 线程根入口返回 | Windows 结束该真实线程，公开调用不会以线程退出码返回 |
| uc_emu_stop | 沿 [runtime 分析停止](design/runtime.md#执行边界) 返回调用方，不伪造进程退出 |
| 终止其它进程 | 原样调用 Windows，保留返回值及错误值 |

`NtTerminateProcess(NULL)` 同样按原请求交 Windows，不转换为调用线程停放。

### 子进程

样本创建子进程的入口（CreateProcess 系列、ShellExecute(Ex)、WinExec、CRT system / _spawn / _exec 等）不注册 HOOK，交 Windows 原样执行；子进程真实运行、不受仿真，其句柄与生命周期归 Windows。调用参数与结果按 [trace](design/trace.md#调用时记录) 记录。

### 执行策略边界

SetProcessDEPPolicy、SetProcessMitigationPolicy 和 NtSetInformationProcess 的请求均原样转发。x86 后端按 [平台约束](design/exception.md#平台约束) 设置实际永久 DEP/NX；x64 使用系统 DEP。参数、权限和不可逆策略的结果由 Windows 决定，后端不建立虚拟策略或重放请求。

### 进程的 WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void process_register_native(void);
```

WoW64 native64 NtQueryInformationProcess 使用完整 64 位句柄判断当前进程，按 AMD64 指针宽度生成 DebugPort/DebugObjectHandle 输出。PEB32 的反调试字段由承载侧 process_init 清除；process_register_native 在登记原生绑定前调用 AMD64 process_init，清除真实 PEB64 的反调试字段，并写入同源画像的处理器数量。

## 时间视图与纯延时

时间模块提供进程共享的单调时间视图，供时间查询、TSC 与 KUSER_SHARED_DATA 读取使用；只缩短非可警告、时长有限的纯延时。等待、APC、对象、计时器与回调由 Windows 调度。实现在 `time.c`，声明归 `h_time.h`；`time_tsc` 因 Unicorn 调用边界声明在 runtime.h，见[时间接口](#时间接口)。导出登记见 [api](design/api.md#内置登记)。

### 时间接口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void time_register_native(void);
```

后端内部共享的时间接口声明在 h_time.h 中。模块头不命名为 time.h，以免与 CRT 的 `<time.h>` 冲突。`time_tsc` 由 Unicorn 内部的集成补丁调用；该补丁只包含不引入 Windows 头的 runtime.h，因此 `time_tsc` 的声明放在 runtime.h：

```c
/* h_time.h */
#define TIME_SHARED_PAGE 0x7FFE0000u /* KUSER_SHARED_DATA 固定地址（x64 与 WoW64 x86 相同） */
void time_init(void);             // 后端初始化第 6 步调用一次（guest 执行前，单线程）；宿主基准之后只读
/* guest 读 KUSER_SHARED_DATA 的唯一入口：runtime_redirect_read 对该页的改道项调用（emu 访存路径，本承载线程、仿真中）。
 * offset 相对页首，size 为 1/2/4/8 字节且不跨页，返回逐字节合成的小端值。 */
uint64_t time_shared_read(uint64_t offset, unsigned size);

/* runtime.h */
uint64_t time_tsc(void);          // uptime 视图（100ns）× g_hardware_profile.cpu_mhz / 10，画像 3GHz；emu 的 RDTSC / RDTSCP 路径调用（见 runtime 的 emu）
```

#### 基准、共享状态与换算

系统启动后的经过时间（uptime）、FILETIME 墙钟、性能计数器（QPC）换算和纯延时正常完成后的补时算法集中在 `time.c` 中，分别编译为承载位数和原生 AMD64 本地实现。uptime 和墙钟使用 100ns 单位，QPC 使用宿主计数单位。补时算法根据本次开始时点和原请求时长，以原子比较并交换（CAS）补足尚缺的时长。

TSC、QPC 与共享页派生自同一个共享经过时间。TSC 按统一画像 cpu_mhz（3GHz）换算，QPC 按初始化时取得的宿主频率换算，因此 `RDTSC` 与 `QueryPerformanceCounter` 的差值互相换算后得到一致结果。

```c
/* time 唯一拥有，time_init 在初始化第 6 步写基准一次；进程期有效。 */
typedef struct time_state {
    uint64_t qpc_base, qpc_frequency, wall_base, uptime_base;
    _Alignas(8) _Atomic(uint64_t) offset;
    _Alignas(8) _Atomic(uint64_t) floor;
} time_state_t;
extern time_state_t g_time_state;
```

视图经过时间 = max(真实 QPC 经过时间换算的 100ns 数 + `g_time_state.offset`, `g_time_state.floor`)；uptime 视图 = `g_time_state.uptime_base` + 经过时间，墙钟视图 = `g_time_state.wall_base` + 经过时间，QPC 视图 = `g_time_state.qpc_base` + 经过时间按 `g_time_state.qpc_frequency` 换算的计数。

宿主 QPC 频率不需要另行改写：[QueryPerformanceFrequency](https://learn.microsoft.com/en-us/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency) 文档写明 “The frequency of the performance counter is fixed at system boot and is consistent across all processors”，QPC 视图按同一频率推进，因此 QueryPerformanceFrequency 及 NtQueryPerformanceCounter 的频率输出不注册改写。

承载 ABI 与 WoW64 原生 AMD64 代码借用同一状态；所有时间视图查询、TSC 与共享页读取共同推进单调下限 floor，正常完成的缩短延时共同增加虚拟偏移 offset。原子字段固定为 64 位并按 8 字节对齐，不新增同步镜像；对齐约束依据 [InterlockedCompareExchange64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-interlockedcompareexchange64)。

承载位数的内部 QPC 读取直接调用真实 `QueryPerformanceCounter`，不经 guest HOOK，也不依赖系统入口的跳转桩字节。

#### 错误值与计时边界

视图计算及 GetSystemTime / GetLocalTime 的内部转换在自身边界以 `common_errors_save` / `common_errors_restore` 保留 LastError 与 TEB.LastStatusValue。

```mermaid
flowchart LR
    init[time_init：QPC / 频率 / 墙钟 / uptime 基准，之后只读] --> elapsed[实际经过时间]
    complete[纯延时正常完成：补尚缺时长] --> offset[共享仅增虚拟偏移]
    elapsed --> view[原子单调下限]
    offset --> view
    view --> queries[uptime / wall / QPC / TSC / 共享页]
```

GetTickCount 保留 DWORD 回绕。trace 的 `t=` 前缀取真实 QPC，emu 的 `timeout` 按原语义真实计时，两者不消费时间视图。

### 同原型时间 HOOK

#### 接口与调用约束

以下内部声明位于 h_time.h，由 api_exports.c 的薄包装调用。`b` 为本次登记项的绑定，原函数经 `API_ORIGINAL(b, …)` 取得，干预行通过 `api_binding_name(b)` 读取登记项的入口名。HOOK 在样本环境、原承载线程和样本栈中完成调用，期间不持项目锁，也不在 VEH 中执行。原请求、开始时点和 NT 替代 interval 都是本次调用的局部值，不建立跨返回的堆状态。

```c
VOID time_sleep(const api_binding_t *b, DWORD milliseconds);
DWORD time_sleep_ex(const api_binding_t *b, DWORD milliseconds, BOOL alertable); // alertable 为 FALSE 时同 Sleep；TRUE 原样调用
NTSTATUS time_nt_delay_execution(const api_binding_t *b, BOOLEAN alertable, PLARGE_INTEGER interval);
DWORD time_get_tick_count(const api_binding_t *b);       // GetTickCount 与 timeGetTime：毫秒 uptime，DWORD 回绕
ULONGLONG time_get_tick_count64(const api_binding_t *b);
BOOL time_query_performance_counter(const api_binding_t *b, LARGE_INTEGER *counter); // QueryPerformanceCounter 与 RtlQueryPerformanceCounter 均以 32 位结果返回
VOID time_get_system_time_as_file_time(const api_binding_t *b, LPFILETIME file_time); // 含 GetSystemTimePreciseAsFileTime
VOID time_get_system_time(const api_binding_t *b, LPSYSTEMTIME system_time); // FileTimeToSystemTime(墙钟视图)
VOID time_get_local_time(const api_binding_t *b, LPSYSTEMTIME system_time);  // 再经 SystemTimeToTzSpecificLocalTime(NULL, …)
NTSTATUS time_nt_query_system_time(const api_binding_t *b, PLARGE_INTEGER system_time);
NTSTATUS time_nt_query_performance_counter(const api_binding_t *b, PLARGE_INTEGER counter, PLARGE_INTEGER frequency);
/* CRT 时间入口：DLL 版 CRT 在原生域读取真实时间，不经上列 HOOK。调用原函数，原函数成功（返回值不为 -1）时
 * 按时间视图修正返回值与非 NULL 的输出。 */
__time32_t time_crt_time32(const api_binding_t *b, __time32_t *out); // _time32；x86 msvcrt / kernelbase 的 time 同原型
__time64_t time_crt_time64(const api_binding_t *b, __time64_t *out); // _time64；x64 msvcrt / kernelbase 的 time 同原型
clock_t time_crt_clock(const api_binding_t *b);
```

具体模块与直接导出的登记集中在 [api](design/api.md#内置登记)，频率查询保持宿主原结果，见[接口](#时间接口)。

`time` 的绑定按本次 ABI 选择共享实现：x64 使用 `time_crt_time64` 的 8 字节输出，WoW64 x86 使用 `time_crt_time32` 的 4 字节输出。静态链接的 CRT 属于样本代码，在仿真中调用上列 Win32 入口并消费时间视图。

#### 纯延时

```mermaid
sequenceDiagram
    participant H as Sleep / SleepEx / NtDelayExecution HOOK
    participant W as 原 Windows 函数
    participant T as 共享时间视图
    H->>H: 真实形参；保留本次必要原请求
    alt 有限 Sleep 或 SleepEx(x, FALSE) 大于 50ms，或非可警告相对 NT 延时大于 50ms
        H->>T: 读取开始时点
        H->>W: 原函数直接调用，实参为 50ms / 局部 interval
        W-->>H: 实际返回
        opt 正常完成
            H->>T: 内部补时：CAS 补尚缺时长
        end
    else 其它请求
        H->>W: 原形参直接调用
        W-->>H: 实际返回
    end
    H-->>H: 按原 ABI 返回
```

替代用的 NT interval 只在本次 HOOK 的 C 帧中存活，不改写原输入缓冲或样本参数槽。HOOK 将原 interval 指针转为完整地址，经 [common_observe_read_guest](design/common.md#访存与参数) 观察读取；未取得时，以原形参直接调用。

只有正常完成（Sleep 返回、SleepEx 返回 0、NtDelayExecution 返回 `STATUS_SUCCESS`）才补足完整请求的时长；实际失败时保留原结果。补时以开始时点加请求时长为目标，CAS 循环只在当前视图低于目标时把偏移增加相应差值，因此并发重叠的延时不会重复累加。

不超过 50ms 的延时、Sleep(0)、无限等待（Sleep 的 `INFINITE`，NT 的 interval `0x8000000000000000`，即 kernelbase 对 `INFINITE` 传入的值）、绝对 NT 时间（interval ≥ 0）、SleepEx(x, TRUE) 及对象、消息、多对象等待均交 Windows 处理。可警告调用中的真实 APC 回调沿 NX 路径执行，之后继续原调用。

#### 时间查询

对于有成功条件或由 Windows 校验输出指针的查询（QueryPerformanceCounter / RtlQueryPerformanceCounter、NtQuerySystemTime、NtQueryPerformanceCounter、CRT 入口），HOOK 先调用原函数，成功后再以视图值覆盖输出。GetTickCount、GetTickCount64、timeGetTime 没有失败条件和输出参数，直接返回视图值，不调用原函数。GetTickCount64 直接以 ULONGLONG 返回，x86 双寄存器返回由准确类型表达。HOOK 本身不保存恢复两个当前错误值（原调用对它们的改写原样保留），不通过 CONTEXT 封送结果。

墙钟类接口共用同一个已偏移的 FILETIME 墙钟视图：GetSystemTimeAsFileTime / GetSystemTimePreciseAsFileTime 直接写出该值；GetSystemTime 以 [FileTimeToSystemTime](https://learn.microsoft.com/en-us/windows/win32/api/timezoneapi/nf-timezoneapi-filetimetosystemtime) 转换；GetLocalTime 再以 [SystemTimeToTzSpecificLocalTime](https://learn.microsoft.com/en-us/windows/win32/api/timezoneapi/nf-timezoneapi-systemtimetotzspecificlocaltime)（时区参数 NULL 即当前活动时区）转为本地时间。

这四项为 void 接口，不调用原函数。

timeGetTime（winmm）按[文档](https://learn.microsoft.com/en-us/windows/win32/api/timeapi/nf-timeapi-timegettime)返回系统启动以来的毫秒数，取 uptime 视图的毫秒值并保留 DWORD 回绕，与 GetTickCount 同源。SleepEx 在 `alertable` 为 FALSE 时按 Sleep 处理并返回原调用的结果（时间到返回 0）；为 TRUE 时原样调用，APC 与 `WAIT_IO_COMPLETION` 沿 Windows。

#### CRT 时间

CRT 入口按以下方式修正时间。`_time32` / `_time64` / `time` 返回墙钟视图换算的 Unix 秒数（墙钟视图减 1601 至 1970 的 `116444736000000000`，除以 10^7），`_time32` 截为 32 位。`clock` 先将超前量（经过时间视图减同一次 QPC 读数的未偏移经过时间）按 `CLOCKS_PER_SEC`（1000）换算为毫秒，再加到原值上。超前量只由纯延时补时与单调下限产生，修正后 `time` 与 `clock` 和 GetSystemTimeAsFileTime、GetTickCount 的视图同步推进。

#### 干预日志

实际缩短纯延时或改写时间查询输出时，具体 HOOK 在本次原调用和结果处理完成后，根据本次调用的局部值打印实际改写内容。有返回值的接口用 [call_log_result](design/dispatch.md#干预结果标记) 并标记结果已报告，void 接口用 `trace_log`。BOOL、NTSTATUS 等独立结果一同打印；无返回值或已表达的返回值不补空项、不重复。下列为格式示例，不是运行证据：

```text
Sleep 延时改写：1000ms 改为 50ms
SleepEx 延时改写：1000ms 改为 50ms，返回=0
NtDelayExecution 延时改写：-10000000 改为 -500000，返回=0x0
GetTickCount 时间改写：返回=22326109
GetTickCount64 时间改写：返回=22326109
QueryPerformanceCounter 时间改写：counter=223262386374，返回=1
NtQueryPerformanceCounter 时间改写：counter=223262386374，返回=0x0
GetSystemTimeAsFileTime 时间改写：time=134413123648551519
GetSystemTime 时间改写：time={wYear=2026, wMonth=12, wDayOfWeek=3, wDay=9, wHour=2, wMinute=52, wSecond=44, wMilliseconds=855}
NtQuerySystemTime 时间改写：time=134413123648551519，返回=0x0
_time64 时间改写：返回=1796838764
clock 时间改写：返回=1052
```

### 时间与共享页

guest 对 KUSER_SHARED_DATA（固定地址 `0x7FFE0000`，只读）的读取，由 emu 的仿真访存路径统一交给 `time_shared_read`。这是 guest 读取该页的唯一处理入口：[runtime_tlb_page](design/memory.md#真实地址访存模型) 对该页建改道项，`runtime_redirect_read` 对该页的读取调用 `time_shared_read`；写入因页保护不可写，经 GUEST 探测得到 Windows 的 AV。

| 字段（偏移） | 返回 |
|---|---|
| InterruptTime（`0x8`，KSYSTEM_TIME：LowPart、High1Time、High2Time 共 12 字节） | uptime 视图，High1Time 与 High2Time 同为高 32 位 |
| SystemTime（`0x14`，KSYSTEM_TIME） | 墙钟视图 |
| TickCount（`0x320`，KSYSTEM_TIME） | 按真实页的 `TickCountMultiplier`（`0x4`）由视图毫秒数反算：`TickCount = (毫秒数 << 24) / TickCountMultiplier`，使 `(TickCount × TickCountMultiplier) >> 24` 为不超过视图毫秒数的最大刻度值；`TickCountMultiplier` 本身返回真实值 |
| NumberOfPhysicalPages（`0x2E8`，ULONG） | [硬件画像](#必需硬件画像) `memory_bytes / 4096` |
| ActiveProcessorCount（`0x3C0`，ULONG） | 硬件画像逻辑处理器总数 |
| ProcessorFeatures（`0x274` 起的 BOOLEAN 数组，下标为 `PF_*` 值）第 0–63 项 | 当前实例指令能力与 Windows 可用性，与 [IsProcessorFeaturePresent HOOK](#画像入口) 一致 |
| 其它字节（含 `0x0` 的 TickCountLowDeprecated） | 真实页内容 |

一次读取只计算一次视图，按字节把落在上表字段内的部分替换为合成值，其余字节取真实页。KSYSTEM_TIME 由 guest 以多次读取并比较 High1Time / High2Time 的方式读出时，每次读取各自计算视图，低 32 位进位时 guest 的比较循环按原语义重读。

TickCount 按宿主 `TickCountMultiplier` 编码，粒度由该乘数决定；GetTickCount HOOK 返回视图的精确毫秒值，两者差值小于一个宿主 TickCount 刻度。

上表给出当前 `time_shared_read` 使用的字段布局。TickCount 按真实页 `0x4` 处的 TickCountMultiplier 编码，不固定乘数；解码为 `(TickCount × TickCountMultiplier) >> 24`。宿主页保持原样，原生代码读取真实值；系统计时器按 Windows 调度触发。

### 时间的 WoW64 原生入口

原生 NtDelayExecution、NtQuerySystemTime、NtQueryPerformanceCounter 和 RtlQueryPerformanceCounter 保留真实同原型 AMD64 调用帧。时间算法直接使用唯一 `g_time_state`，不调用 C32 时间辅助函数。原生配置初始化取得 ntdll 的 `RtlQueryPerformanceCounter` 入口地址并在既有原生配置中唯一保存，原生时间计算与日志只读借用；不复制时间基准，实际调用沿对应系统 ABI。

```c
/* 本次编译 ABI；本线程、无项目锁、非 VEH；保护当前错误值。 */
uint64_t time_counter(void) UC_ABI(time_counter);
```

原请求、替代 interval、开始时点均属于本次真实调用帧。interval 按观察读取语义取得：先通过私有 Native NtQueryVirtualMemory 查询覆盖其 8 字节的实际区间；查询失败、未提交、PAGE_GUARD 或 PAGE_NOACCESS 时不读取，保持 guard 供原 NtDelayExecution 消费。允许观察时在原生 AMD64 调用帧中直接复制这 8 字节；局部 SEH 捕获本次实际访存失败，随后将原参数交 NtDelayExecution 处理。该页面判断属于既有观察访存语义，不增加普通 API 参数拒绝。

正常缩短延时完成后本地补时；查询在实际输出写入后，本地 `call_log_result` 报告结果。原生观察读取保护两种 TEB 的 LastError/LastStatus；没有跨位时间 packet 或单独日志事件。

时间查询、纯延时和真实计数器读取在 time.c 内共源编译；基准和单调视图只有一份权威存储。原生入口不另设 elapsed/wall/qpc 包装或完成回调协议。

## 硬件画像与处理器

### 固定画像直接应答

对应的通用 handler 使用唯一画像直接生成固定硬件查询结果；反调试事实归 [process](#反调试)。对于完全由画像生成的查询，handler 不调用原查询；同时包含动态字段的混合输出按下表保留必要的原调用。固定结果不依赖宿主是否存在对应设备、实例或属性，也不依赖其类型、数量或宿主查询是否成功。普通对象创建、打开、关闭、真实资源操作及表外查询继续交 Windows。

#### 应答入口与数据来源

`g_hardware_profile` 是固定硬件数值和设备身份的唯一来源。hardware 与 wbem 的只读目录、类和属性定义补充类型、单位、输出布局及固定实例路径。各入口读取这些定义生成最终结果，不复制宿主画像，也不增加第二份硬件状态或 provider。

| 入口或事实 | 动作 |
|---|---|
| 系统处理器信息、组与数量、拓扑、CPU Set | 从画像直接生成数量、掩码、签名和完整拓扑记录，直接报告画像所需长度；不让宿主支持情况决定画像入口是否成功 |
| GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、系统基本信息中的物理内存 | 直接生成物理总量、可用量、负载及相关换算 |
| GetDiskFreeSpace / Ex、受控磁盘 IOCTL 与卷容量类 | 直接生成容量、几何、NVMe 描述符、扇区对齐及无寻道惩罚属性；不查询真实磁盘或文件系统是否支持这些结果 |
| EnumDisplayDevices 的适配器画像、DXGI GetDesc / 1 / 2 / 3 | 直接生成显卡名称、PCI 四元组、显存和画像标志；GetDesc 系列不调用原方法取得描述 |
| SetupAPI 的表内设备属性和实例标识 | 从本次设备类与属性编号选择固定值，直接生成类型、长度及数据；不先读取同一宿主属性 |
| 硬件注册表的 Win32 / NT 表内值及值枚举 | 按请求路径选择固定目录；命名查询与按 index 枚举共用该目录的值名、类型、内容及顺序，不查询真实 ClassGUID、真实值名或真实值内容 |
| WMI 表内类的查询、枚举、属性与文本 | 使用本地枚举器及画像对象，固定条数、类型和值；不向真实 provider 提交画像查询，不以真实属性集合决定画像属性是否可见 |
| PEB、KUSER_SHARED_DATA、CPUID 中的固定身份和数量 | 继续由既有初始化、共享页读取及 CPUID 合成入口生成；各入口同源 |

混合结构的字段按来源直接填写：

| 结构 | 固定字段 | 非画像字段来源 |
|---|---|---|
| SYSTEM_INFO | 处理器数量、掩码、类型、级别和签名 | 页大小用 common 的 g_page_size；分配粒度用 common 的 g_allocation_granularity；地址上下限、当前与 native 架构由 system_init 读取后只读保存 |
| SystemBasicInformation | 画像物理页数、最高页号、处理器数量及掩码；最低页号 0，timer_resolution 156250 | 页大小、分配粒度与地址范围同 SYSTEM_INFO |
| MEMORYSTATUS / EX | 物理总量、可用量与负载 | 原 GlobalMemoryStatus / Ex 提供动态字段及实际调用结果；Ex 成功后才覆盖物理画像 |
| GetProcessAffinityMask | 当前进程 system mask 为画像掩码 | process mask 及调用结果来自真实调度查询；system mask 的生成不以原查询成功为前提 |
| DXGI GetDesc 系列 | 描述、PCI 四元组、全部显存、Flags 和抢占粒度；AdapterLuid 固定为 {LowPart=1, HighPart=0} | 实际 Adapter 对象仍归 Windows；描述中的固定 LUID 不作为真实资源选择凭据 |

进程提交上限及其余动态字段见 [MEMORYSTATUSEX](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-memorystatusex)，平台元数据入口见 [GetSystemInfo](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsysteminfo)。

真实地址空间元数据由 [system 的 `system_platform_t`](#系统信息与处理器查询) 持有，`system_init` 写入后只读；hardware 只提供固定画像及专项生成。

请求身份只来自原参数及已有对象入口。SetupAPI 读取调用方的 SP_DEVINFO_DATA.ClassGuid；注册表通过 NtQueryKey 将已有 HKEY 定位到请求路径；未指定子键视图的 HKLM + subkey 形式直接拼接路径，显式视图按 [registry](#输出与编码) 取得实际键路径；WMI 按查询类名或 GetObject 路径选择固定定义。不得另查真实 ClassGUID、__CLASS、属性集合、值名或实例来决定画像输出。普通设备集合、键、COM 工厂及接口取得仍使用实际对象，不新增虚拟句柄、句柄分类缓存或注册表副本。

CPU 可执行特性遵守 [CPUID](#cpuid) 与 emu 的实际指令能力契约；时间视图归 [time](#时间视图与纯延时)。

#### 直接完成与输出

所有受控查询在本次 handler 内生成最终输出并返回。普通调用只保留调用帧上的临时结果，不创建请求表、后台任务或跨返回缓冲引用。

```mermaid
sequenceDiagram
    participant S as 样本
    participant D as dispatch / 同原型入口
    participant H as 画像 handler
    participant P as 只读画像与属性定义
    participant W as Windows
    S->>D: 原 API / COM 方法调用
    D->>H: 原形参与原调用帧
    alt 命中画像
        H->>P: 读取固定事实、类型与单位
        P-->>H: 本次输出所需数据
        H->>H: 生成结构、所需长度、状态和格式化日志
        H-->>S: 本次调用直接返回
    else 表外查询或普通资源操作
        H->>W: 按原原型调用
        W-->>S: 原结果
    end
```

- C/Python 公开接口与各 API / SDK 的原型不变。命中画像的成功、缓冲不足和枚举结束由生成结果决定；不转发宿主错误来决定是否生成固定值。
- 长度协商是输出协议：由实际生成内容计算所需长度并按该 API 的输出形式交付，不增加参数、指针、句柄、对象或状态预检。可选输出按原接口的可选语义填写。
- 受控硬件 IO 直接写输出及完成字节数；NT 入口填写 IO_STATUS_BLOCK（IOSB），Win32 入口填写 returned；有 OVERLAPPED 时同时写其完成状态和字节数。该类请求不返回 PENDING，不设置事件，不排队 APC，不产生 IOCP 包。取消与完成消费没有对应的后端在途请求。
- 格式化 API 参数日志保留。画像干预行只报告本次生成值、实际长度与结果；不读取宿主值来制作“原值改为新值”的日志，也不为判断是否打印而比对宿主值。
- handler 内部必要分配、字符串或 VARIANT 操作的实际失败继续归 common；不把内部 bug 转成样本错误或成功。

干预日志格式示例（不是运行证据）：

```text
DeviceIoControl 画像IO：control=0x2d1400，bytes=8，返回=1
IWbemClassObject::Get 画像生成：Win32_Processor.NumberOfCores=16，返回=0x00000000
IDXGIAdapter::GetDesc 显卡画像：Description=L"NVIDIA GeForce RTX 4090"，VendorId=0x10de，DeviceId=0x2684，SubSysId=0x16e110de，Revision=0xa1，DedicatedVideoMemory=25769803776，DedicatedSystemMemory=0，SharedSystemMemory=17179869184，返回=0x00000000
```

### 画像接口

hardware.h 声明唯一画像、处理器特性、硬件身份与专项数据生成接口。`hardware_cpuid` 供 Unicorn 集成补丁调用，声明位于不引入 Windows 头的 runtime.h，具体契约见[处理器接口](#处理器接口)。通用 Windows API 的同原型 handler 分属 registry、device、volume、system、process 和 display，各模块负责原调用、输出布局及日志。这些 handler 均在原线程、样本环境和样本栈中运行，不持项目锁，也不在 VEH 中执行。

```c
void hardware_init(void); /* 只初始化硬件事实：PEB.NumberOfProcessors */
```

### 必需硬件画像

画像结构和接口归 hardware.h，常量由后端画像模块唯一定义。API、WMI、DXGI、传感器与 CPUID 共用这些字段，并按各自输出协议换算单位。

画像字段由固定定义直接生成。查询结果不承诺实际资源分配；真实进程资源字段按[直接应答](#应答入口与数据来源)的数据来源填写。

```c
typedef enum hardware_cache_scope {
    HW_CACHE_PERFORMANCE, HW_CACHE_EFFICIENCY, HW_CACHE_PACKAGE
} hardware_cache_scope_t;
typedef struct hardware_cache_profile {
    hardware_cache_scope_t scope;      // 缓存归属核心组或封装
    PROCESSOR_CACHE_TYPE type;
    unsigned level, bytes, ways, sharing_cores; // 层级、容量、路数、共享核心数
} hardware_cache_profile_t;
typedef struct hardware_profile {
    uint64_t memory_bytes, available_memory_bytes, disk_bytes, free_disk_bytes; // 固定容量与可用量，字节
    unsigned memory_modules, memory_speed_mhz; // 固定 DIMM 数与频率，容量按总量等分
    wchar_t memory_manufacturer[64], memory_part_number[32];
    unsigned disk_bytes_per_sector, disk_sectors_per_cluster; // API / WMI 共用几何
    unsigned disk_tracks_per_cylinder, disk_sectors_per_track;
    wchar_t disk_manufacturer[64];
    wchar_t system_manufacturer[64], system_model[64];
    wchar_t disk_model[64], disk_serial[32], disk_firmware[16];
    unsigned performance_cores, efficiency_cores;
    unsigned performance_threads, efficiency_threads; // 各类每核线程数；逻辑处理器总数由此计算
    char cpu_vendor[13];               // CPUID leaf 0 厂商串
    char cpu_brand[49];
    unsigned cpu_signature;            // CPUID leaf 1 EAX 与系统/API 处理器签名
    unsigned cpu_mhz, cpu_max_mhz, cpu_bus_mhz; // 当前/TSC、最大与外部时钟
    unsigned cpuid_max_basic, cpuid_max_extended; // 画像叶范围
    wchar_t gpu[128];                  // 显示适配器名称
    unsigned gpu_vendor_id, gpu_device_id, gpu_subsystem_id, gpu_revision; // 完整 PCI 四元组
    wchar_t gpu_manufacturer[64], gpu_driver_version[32];
    uint64_t gpu_memory_bytes;         // 专用显存，字节：24GiB
    unsigned temperature_tenths;       // 0.1°C；WMI 传感器固定读数，宿主有无该类实例都返回
    uint64_t fan_rpm;                  // RPM；同上
    unsigned cache_line_bytes;
    hardware_cache_profile_t caches[7];
} hardware_profile_t;
extern const hardware_profile_t g_hardware_profile; // 进程期只读，共同消费者借用
static inline unsigned hardware_logical_processors(void); // 各类核心数 × 每核线程数之和（画像为 24）
```

```mermaid
flowchart LR
    profile[g_hardware_profile：进程唯一只读画像] --> api[系统信息 / 内存 / 磁盘 / 显示 API]
    profile --> com[WMI / DXGI / 传感器结果]
    profile --> cpuid[CPUID 合成叶]
    profile --> direct[PEB.NumberOfProcessors / KUSER_SHARED_DATA 数量与处理器特性]
    host[宿主 CPU] --> features[CPUID 执行特性位]
```

画像型号不表示实际硬件。拓扑统一为单组、单封装、单 NUMA 节点；Core/Package/NUMA/Cache/Group、RelationAll、系统数量和活动掩码共用同一套记录。profile 的初始化定义给出下表中的固定画像规格：

| `g_hardware_profile` 字段 | 值 |
|---|---|
| `memory_bytes` / `available_memory_bytes` | 32GiB / 24GiB |
| `memory_modules` / `memory_speed_mhz` | 2 / 4800 |
| `memory_manufacturer` / `memory_part_number` | `Kingston` / `KF548C38BB-16` |
| `disk_bytes` / `free_disk_bytes` / 几何 | 2,000,000,000,000 / 1,000,000,000,000；每扇区 512 字节、每簇 8 扇区，即每簇 4096 字节；每柱面 255 磁道、每磁道 63 扇区 |
| `system_manufacturer` / `system_model` | `ASUSTeK COMPUTER INC.` / `System Product Name`（画像设定） |
| `disk_manufacturer` | `Samsung` |
| `disk_model` / `disk_serial` / `disk_firmware` | `Samsung SSD 990 PRO 2TB` / `S7DNNX0W000001` / `4B2QJXD7`（画像设定） |
| CPU 频率与叶范围 | 当前与 TSC 3000MHz，最大 5200MHz，外部 100MHz；最大基本叶 0x1F、扩展叶 0x80000008 |
| GPU 附加标识 | subsystem 0x16E110DE，revision 0xA1；厂商 `NVIDIA`，驱动 `32.0.15.6094`（画像设定） |
| `performance_cores` × `performance_threads`，`efficiency_cores` × `efficiency_threads` | 8 × 2，8 × 1（逻辑处理器总数 24） |
| `cpu_vendor` / `cpu_brand` / `cpu_signature` | `GenuineIntel` / `12th Gen Intel(R) Core(TM) i9-12900K` / `0x00090672`（family 6，model 0x97，stepping 2） |
| `gpu` / `gpu_vendor_id` / `gpu_device_id` / `gpu_memory_bytes` | `NVIDIA GeForce RTX 4090` / `0x10DE` / `0x2684` / 24GiB |
| `temperature_tenths` / `fan_rpm` | 450 / 1200 |
| `cache_line_bytes` | 64 |
| `caches`（归属、类型、层级、容量、路数、共享核心数） | P 核 L1D 48KiB 12 路 1 核；P 核 L1I 32KiB 8 路 1 核；P 核 L2 1.25MiB 10 路 1 核；E 核 L1D 32KiB 8 路 1 核；E 核 L1I 64KiB 8 路 1 核；E 核 L2 2MiB 16 路 4 核；封装 L3 30MiB 12 路 16 核 |

### 直接读取的字段

| 字段 | 负责方 |
|---|---|
| PEB.NumberOfProcessors（x64 PEB+0xB8，WoW64 x86 PEB32+0x64） | 承载 PEB 的字段由 `hardware_init` 在初始化第 7 步写为 24；WoW64 的真实 PEB64 字段由 `process_register_native` 调用原生 `process_init` 写入，同样在 guest 执行前完成 |
| KUSER_SHARED_DATA 的 ActiveProcessorCount、NumberOfPhysicalPages、ProcessorFeatures 的 64 项 | 共享页只读，guest 读取由 [time_shared_read](#时间与共享页) 一个入口按画像返回；ProcessorFeatures[0..63] 全部调用 hardware_processor_feature，与 IsProcessorFeaturePresent 共用当前层实例的指令能力及 Windows 可用性来源 |

### 处理器接口

下面的处理器生成接口声明在 hardware.h；调用线程、栈及锁约束见[模块约定](#画像接口)。`hardware_cpuid` 的声明位于 runtime.h，由仿真指令路径与 runtime_current_cpuid 调用：

```c
/* regs 输入为当前 Uc 型号的 CPUID 结果；返回时原地写入画像合成值。 */
void hardware_cpuid(unsigned leaf, unsigned sub, unsigned regs[4]);
```

```c
BOOL hardware_processor_feature(DWORD feature);
size_t hardware_topology_write(bool ex, LOGICAL_PROCESSOR_RELATIONSHIP relation, BYTE *out);
bool hardware_relation_known(LOGICAL_PROCESSOR_RELATIONSHIP relation);
unsigned hardware_signature_family(void);
unsigned hardware_signature_model(void);
KAFFINITY hardware_processor_mask(void);
```

`hardware_topology_write` 在 out 为 NULL 时只返回所需字节数；out 非 NULL 时，调用方已提供相应容量。ex 为 false 时忽略 relation。`hardware_relation_known` 判断关系是否属于本模块的生成范围，未知关系由入口转交 Windows。

### 拓扑记录

缓存归属的 L2 定位由 hardware_topology.c 的 hardware_scope_l2 唯一实现，CPUID 与拓扑生成共用该只读结果；返回值借用进程期固定画像，内部声明归 hardware_int.h。

拓扑入口共用一套由画像生成的记录。逻辑处理器按以下规则编号：P 核 i（0–7）的两个线程为 2i、2i+1，E 核 j（0–7）为 16+j。所有逻辑处理器均位于处理器组 0，活动掩码为 0xFFFFFF。共享关系由 `caches` 的归属与 `sharing_cores` 决定：P 核缓存各核独占，E 核 L2 每 4 个 E 核共享一份，L3 由全部 16 核共享。模块（`RelationProcessorModule`）按共享 L2 的核心划分：每个 P 核一个模块，每 4 个 E 核一个模块。

下表列出两种记录序列。遍历顺序为核心 0–15，P 核在前；共享记录只在其覆盖的第一个核心处输出，表中称为“首次覆盖”：

| 入口 | 记录顺序 |
|---|---|
| Ex（GetLogicalProcessorInformationEx、NtQuerySystemInformationEx 0x6B），`RelationAll` | Package；每个核心依次 Core、该核心首次覆盖的 Module、L1D、L1I、该核心首次覆盖的 L2、该核心首次覆盖的 L3；最后 NumaNode、Group |
| Ex，单一 Relationship | 上一行序列中该类记录；`RelationProcessorDie` 输出一条覆盖全部处理器的 Die 记录，但不列入 `RelationAll`；`RelationNumaNodeEx` 输出与 NumaNode 相同的记录，Relationship 字段为 `RelationNumaNode` |
| 非 Ex（GetLogicalProcessorInformation、NtQuerySystemInformation 0x49） | 每个核心依次 Core、L1D、L1I、首次覆盖的 L2、首次覆盖的 L3；最后 Package、NumaNode |

记录内容按本次 ABI 的 winnt.h 结构生成：

| 记录 | 字段 |
|---|---|
| Core | 非 Ex `ProcessorCore.Flags` 与 Ex `Flags`：P 核 `LTP_PC_SMT`（1），E 核 0；Ex `EfficiencyClass`：P 核 1，E 核 0（[PROCESSOR_RELATIONSHIP](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-processor_relationship)：效率类只在异构核心系统非零，值越大性能越高） |
| Module、Package、Die | `Flags`、`EfficiencyClass` 为 0 |
| Cache | `Level`、`Associativity`（路数）、`LineSize`（`cache_line_bytes`）、`Size`、`Type` 取自 `caches`；掩码为共享该缓存的线程 |
| NumaNode | `NodeNumber` 0，掩码 0xFFFFFF |
| Group | `MaximumGroupCount` = `ActiveGroupCount` = 1；`GroupInfo[0]`：`MaximumProcessorCount` = `ActiveProcessorCount` = 24，`ActiveProcessorMask` = 0xFFFFFF |

Ex 记录的 `GroupCount` 均为 1（Core / Module / Package / Die / Cache / NumaNode），`GroupMask` 的 `Group` 为 0；保留字节写 0。记录大小（字节）：

| 记录 | x64 | x86 |
|---|---|---|
| 非 Ex 每项 | 32 | 24 |
| Ex Core / Module / Package / Die / NumaNode | 48 | 44 |
| Ex Cache | 56 | 52 |
| Ex Group | 80 | 76 |

Win32 入口在长度不足时写出所需长度，返回 FALSE 与 ERROR_INSUFFICIENT_BUFFER，不写输出缓冲；长度足够时写入完整记录并返回 TRUE。NT 入口写出可选的 ReturnLength；长度不足时返回 STATUS_INFO_LENGTH_MISMATCH，足够时写入完整记录并返回成功。这些入口不先调用真实拓扑查询，两种位数都直接生成结果。

### CPUID

CPUID 先归一化叶号。高于画像最大基本叶（cpuid_max_basic）且低于 0x80000000 的叶（含 0x40000000–0x4FFFFFFF）按最高基本叶处理，子叶保持不变；超出最大扩展叶的叶号也按最高基本叶处理。归一化后，按下表生成结果。未列出的叶返回零，不透传宿主设备标识、缓存、频率或性能监控参数：

| 叶 | 返回 |
|---|---|
| 0x0 | EAX 为 cpuid_max_basic；EBX/EDX/ECX 为 `cpu_vendor`（`GenuineIntel`） |
| 0x1 | EAX = `cpu_signature`；EBX[31:24]（初始 APIC ID）= 0，EBX[23:16] = 画像逻辑处理器数（24），EBX[15:8] = cache_line_bytes / 8，EBX[7:0] = 0；ECX[31]（hypervisor present）清零；EDX[28]（HTT，EBX[23:16] 有效）置 1；其余特性位为宿主值与当前 Uc CPU 型号可解码特性的交集 |
| 0x2 | EAX = 0x00FEFF01，EBX = 0xF0，ECX = EDX = 0：描述符 0xFF（缓存参数见叶 4）、0xFE（TLB 参数见叶 0x18）、0xF0（64 字节预取），见 Intel SDM Vol. 2A 表 3-12 |
| 0x4 | 当前逻辑处理器（下述）所在 P 核的确定性缓存参数，子叶 0–3 依次为 L1D、L1I、L2、L3，取自 `caches`；子叶 ≥ 4 全 0（类型 0 表示无更多缓存）。字段布局见[确定性缓存参数](#确定性缓存参数) |
| 0xB、0x1F | 子叶 0（SMT 层）：EAX = 1，EBX = 2，ECX = 0x100；子叶 1（Core 层）：EAX = 5，EBX = 24，ECX = 0x201；子叶 ≥ 2：EAX = EBX = 0，ECX = 子叶号；EDX 均为当前 x2APIC ID 0。两叶相同（画像不报告 Module / Die 层） |
| 0x80000002–0x80000004 | `cpu_brand` 的 48 字节（不足补 0）依次填入 EAX、EBX、ECX、EDX |
| 0x80000006 | ECX = L2 容量 KB << 16 \| 0x7 << 12 \| 行大小（0x05007040；相联度编码 7 表示见叶 4 子叶 2，Intel SDM Vol. 2A CPUID 80000006H）；EAX = EBX = EDX = 0 |
| 0x7、0x80000001 等执行特性叶 | 宿主值与当前 Uc CPU 型号可解码特性的交集（型号见 [CPU 与 context 接口](python.md#内存寄存器与-cpu-context)）；Unicorn 2.1.4 不能解码 AVX / AVX2 / FMA / F16C 等 VEX 指令，交集中这些位为 0，见 [emu](design/runtime.md#执行入口与宿主续行) |
| 0x15、0x16 | 0x15：分母 1、分子 cpu_mhz、晶振 1MHz；0x16：cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| 0x1A | P 核类型 0x40；当前逻辑处理器为 P 核 0 |
| 0xD | XSAVE 布局取当前 Uc 型号；特性位再与宿主求交 |
| 0x80000000、0x80000007、0x80000008 | 最大扩展叶；固定 TSC 位；当前 Uc 型号的地址宽度与受宿主限制的特性 |
| 其它叶 | 全零 |

#### 确定性缓存参数

叶 4 的寄存器字段如下：

- `EAX`：[4:0] 类型（1 数据、2 指令、3 统一），[7:5] 层级，[8] 自初始化 1，[25:14] 共享该缓存的最大可寻址逻辑处理器 ID 数 − 1（L1 / L2 为 1，L3 为 31），[31:26] 封装内最大可寻址核心 ID 数 − 1（15）。
- `EBX`：[11:0] 行大小 − 1，[21:12] 分区数 − 1（0），[31:22] 路数 − 1。
- `ECX`：组数 − 1（容量 /（路数 × 行大小）− 1）。
- `EDX`：L3 为 0x4（复杂索引），其余 0。

#### 当前处理器与用户 hook

CPUID 在仿真中执行，后端不追踪宿主线程实际所在的处理器，而是统一报告当前逻辑处理器为 0（P 核 0 的第一个线程，x2APIC ID 0）。画像 x2APIC 编号与[拓扑记录](#拓扑记录)的逻辑处理器编号对应：P 核 i 的两个线程为 2i、2i+1，E 核 j 为 2(8+j)（SMT 位宽 1，核心位宽 4，Core 层位移 5）。这是画像自定的一致编号，不表示 i9-12900K 实物的 APIC 编号。叶 4 的 L1 / L2 共享数与 0xB 的 SMT 位宽一致，L3 共享数与 Core 层位移一致。

实例上注册的 CPUID `UC_HOOK_INSN` 返回 1 时以 hook 写入的寄存器为准，不经本表（见 [事件处理](design/runtime.md#事件处理)）。

归一依据：[Intel SDM](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdms.html) Vol. 2A CPUID 指令说明将 0x40000000–0x4FFFFFFF 列为 “Invalid. No existing or future CPU will return processor identification or feature information if the initial EAX value is in the range 40000000H to 4FFFFFFFH”，

同一说明还规定 “If a value entered for CPUID.EAX is higher than the maximum input value for basic or extended function for that processor then the data for the highest basic information leaf is returned”。

物理 Intel 处理器（画像 i9-12900K）因此对这些叶返回最高基本叶的数据，归一后该数据同样经画像合成。

画像不透传宿主的 hypervisor 叶或身份，0x40000000 起的范围同样按上述叶号归一规则处理。

### 两种 ABI 的输出布局

拓扑生成算法的私有定义由 PE32 与 native AMD64 共同编译，读取同一固定宽度只读画像；Windows 结构体和亲和掩码按实际输出架构的 ABI 定义，不在两种位数间直接拷贝拓扑字节。

### 输出接口

接口声明归 hardware.h；调用线程、栈及锁约束见[模块约定](#画像接口)。

```c
void hardware_gpu_id(wchar_t id[128]);
void hardware_disk_instance_id(wchar_t id[128]);
char *hardware_utf8(const wchar_t *text); /* 返回私有堆字符串，由调用方 common_free；保留错误值 */
typedef struct hardware_registry_directory hardware_registry_directory_t;
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path);
size_t hardware_registry_count(const hardware_registry_directory_t *directory);
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value);
void hardware_registry_at(const hardware_registry_directory_t *directory, size_t index,
    const wchar_t **name, hardware_value_t *value);
bool hardware_device_value(const GUID *class_id, DWORD property, hardware_value_t *value);
bool hardware_device_instance(const GUID *class_id, hardware_value_t *value);
```

设备 IO 生成接口另见[设备 IO 单次分派](#设备-io-单次分派)。画像注册表目录在进程期内只读借用；生成的值写入本次调用帧拥有的 hardware_value_t。命名查询与枚举共用同一目录。输出、编码和原调用归 [registry](#注册表路径与画像输出)，SetupAPI 格式转换归 [device](#setupapi-与设备-io)。

### 画像入口

本节列出直接应答范围。上节定义硬件生成器接口；各 Windows API 的同原型 handler 由[模块入口](#画像接口)列出的所属模块声明，字段和值见[必需硬件画像](#必需硬件画像)。

| 类别 | 入口与选择条件 |
|---|---|
| 系统信息 | GetSystemInfo / GetNativeSystemInfo；NtQuerySystemInformation 的 0x00 / 0x23 / 0x49；NtQuerySystemInformationEx 的 0x6B |
| 处理器 | GetActive/MaximumProcessorCount、GetActive/MaximumProcessorGroupCount、GetLogicalProcessorInformation / Ex、GetSystemCpuSetInformation；指令特性按 CPUID / emu 能力 |
| 内存与容量 | GlobalMemoryStatus / Ex、GetPhysicallyInstalledSystemMemory、GetDiskFreeSpaceW/A、GetDiskFreeSpaceExW/A |
| 设备 IO | IOCTL_DISK_GET_DRIVE_GEOMETRY / EX、IOCTL_DISK_GET_LENGTH_INFO、IOCTL_STORAGE_READ_CAPACITY；IOCTL_STORAGE_QUERY_PROPERTY 的 PropertyStandardQuery 与 Device / AccessAlignment / Adapter / DeviceSeekPenalty 属性 |
| 卷信息 | NtQueryVolumeInformationFile 的 FileFsSizeInformation（3）、FileFsFullSizeInformation（7）、FileFsSectorSizeInformation（11） |
| 显示 | EnumDisplayDevicesW/A 的顶层适配器：固定一项，后续 index 为枚举结束；device 非 NULL 的监视器枚举交原方法；DXGI GetDesc / 1 / 2 / 3 直接生成 |
| SetupAPI | 显示/磁盘 ClassGuid 的描述、友好名、厂商、硬件/兼容 ID、实例 ID，以及同源 DEVPROPKEY |
| 硬件注册表 | [固定注册表目录](#固定注册表目录)中的 CPU、BIOS、显示驱动类和固定设备路径；Win32 查询、固定值枚举及 NT 值信息类 1 / 2 / 3 / 4 |

对于未知的拓扑关系、表外的 IOCTL、存储属性和卷信息类，以及非画像命名空间，handler 只执行原调用。可选输出遵守原签名；A/W 转换只改变编码，不改变事实。

存储设备描述支持 8 字节 STORAGE_DESCRIPTOR_HEADER 查询，此时只返回 Version/Size 并报告成功。其它缓冲不足的描述符查询交付缓冲能容纳的前缀，并返回 STATUS_BUFFER_OVERFLOW / ERROR_MORE_DATA。其余受控设备或卷查询使用固定结构；缓冲不足时不写输出，返回 STATUS_BUFFER_TOO_SMALL / ERROR_INSUFFICIENT_BUFFER，成功时返回实际结构字节数。文件对象及输出内存归调用方，不建立异步通知。

### 固定注册表目录

hardware_query 的私有静态只读目录同时用于路径分类、命名查询和按 index 枚举；目录不复制宿主键或值。路径按 ASCII 不区分大小写匹配；SYSTEM 下的 CurrentControlSet 与 ControlSet 加三位十进制数字使用相同目录，不查询当前控制集。

| HKLM 下请求路径 | 按 index 从 0 开始的固定值名顺序 |
|---|---|
| `HARDWARE\DESCRIPTION\System\CentralProcessor\<处理器子键>` | ProcessorNameString、VendorIdentifier、~MHz、Identifier |
| `HARDWARE\DESCRIPTION\System\BIOS` | SystemManufacturer、SystemProductName |
| `SYSTEM\<控制集>\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\<适配器子键>` | DriverDesc、HardwareInformation.AdapterString、HardwareInformation.ChipType、ProviderName、DriverVersion、MatchingDeviceId、HardwareInformation.qwMemorySize、HardwareInformation.MemorySize |
| `SYSTEM\<控制集>\Enum\<固定显卡实例 ID>` | DeviceDesc、FriendlyName、Mfg、HardwareID、CompatibleIDs、ClassGUID |
| `SYSTEM\<控制集>\Enum\<固定磁盘实例 ID>` | DeviceDesc、FriendlyName、Mfg、HardwareID、CompatibleIDs、ClassGUID |

固定显卡实例 ID 由 hardware_gpu_id 生成的 PCI 标识追加 `\0000` 得到；固定磁盘实例 ID 直接使用 hardware_disk_instance_id 的结果，与 SetupAPI 画像共用来源。设备路径只匹配这两个固定身份，不把任意 PCI 或 SCSI 设备归入画像类别。处理器子键、适配器子键各匹配一个非空路径分量，不接管其更深后缀。其它路径交原函数。

各项内容与既有 profile 及 SetupAPI 字段生成共用来源。ClassGUID 分别固定为显示/磁盘类 GUID 字符串，类型为 REG_SZ；HardwareID / CompatibleIDs 为 REG_MULTI_SZ；HardwareInformation.AdapterString / ChipType 为含终止 NUL 的 UTF-16 REG_BINARY；~MHz / HardwareInformation.MemorySize 为 REG_DWORD，HardwareInformation.qwMemorySize 为 REG_QWORD，其余项为 REG_SZ。

目录内未定义的命名值返回 ERROR_FILE_NOT_FOUND / STATUS_OBJECT_NAME_NOT_FOUND，不从真实键补充字段；index 到达目录条数时返回 ERROR_NO_MORE_ITEMS。值名、类型、长度和内容全部由本项固定定义生成，A/W 编码及 NT 信息类 1/2/3/4 仍按对应输出协议交付。

私有目录及其名称/固定文本区只有一份只读定义，由承载模块持有，两种机器码借用同一地址，进程期有效，无写者、锁或回收动作。目录和字段记录不包含宿主指针；name_offset 相对共享 UTF-16 文本区，source_offset 按 kind 相对唯一 profile 或同一文本区。CPU/GPU/磁盘身份按画像即时生成，不保存结果副本。

```c
typedef enum hardware_value_kind {
    REGISTRY_WIDE, REGISTRY_LITERAL, REGISTRY_ANSI, REGISTRY_NUMBER,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} hardware_value_kind_t;
typedef struct registry_field {
    uint32_t name_offset;
    DWORD type;
    hardware_value_kind_t kind;
    uint32_t source_offset; /* WIDE / ANSI / NUMBER 相对 profile；LITERAL 相对文本区。 */
} registry_field_t;
typedef struct hardware_registry_directory {
    uint32_t first, count; /* 命名查找与按 index 枚举共用的字段范围。 */
} hardware_registry_directory_t;
```

设备/注册表字段、目录选择与 PCI/磁盘/CPU 固定身份的生成算法同源编译为普通版本及 PE32 承载的 AMD64 版本。公共接口只暴露目录的不透明类型，调用方通过查询函数读取内容；原生接口只消费共享目录和本次调用帧的输出，不以 AMD64 指针结构解释 PE32 数据。身份的固定文本、十进制和定宽十六进制拼接不依赖通用 CRT 格式化；路径与固定值名采用 ASCII 大小写规则。拓扑继续使用既有同源算法并按本次 Windows ABI 生成结构。

固定画像的原生 Windows ANSI 代码页（ACP）转换通过 native ntdll 的 RtlMultiByteToUnicodeN / RtlUnicodeToMultiByteN 接受显式源长度和目标容量，包含终止符时显式计入源长度；它不替代普通 A/W API 的通用编码行为。

RTL 使用系统启动时的 ACP，且容量截断不以失败状态表达，见 [MultiByteToUnicodeN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlmultibytetounicoden) 和 [UnicodeToMultiByteN](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-rtlunicodetomultibyten)。

RegGetValue 未指定子键视图时，HKLM + subkey 形式直接定位目录，真实子键和值不存在不影响应答。显式指定视图时，由 [registry](#输出与编码) 先按该视图打开子键，使用其实际路径。只接收 HKEY 的接口仍使用调用方已有键；NtQueryKey 仅取得该键的路径，不读取设备分类或画像内容。真实键的打开、关闭和表外查询沿 Windows，不维护键句柄寿命状态。

### 设备 IO 单次分派

一次 `hardware_device_output` 同时完成范围选择与固定输出生成；受控范围为[画像入口](#画像入口)列出的控制码、PropertyStandardQuery 与四项存储属性。

```c
/* hardware_io.c；两个设备 IO handler 在原线程、样本环境下调用，无项目锁、非 VEH。
 * true：本次已生成最终 NTSTATUS 与实际交付 bytes，包括缓冲不足或部分输出；
 * false：表外请求，未写 guest 输出，调用方以原形参直接调用原 API，忽略 status / bytes。
 * input 先消费至本次局部结果，允许 input / output 共用缓冲；返回后不保留任何借用。 */
bool hardware_device_output(ULONG control, const void *input, void *output,
    ULONG capacity, NTSTATUS *status, ULONG_PTR *bytes);
```

`device_io_control` 与共源编译的 `device_nt_io_control_file` 调用同一 `hardware_device_output` 生成器；生成器声明按本次编译 ABI 绑定内部链接符号。Win32 入口使用 status / bytes 填写 returned、OVERLAPPED 与 BOOL；失败时将 BUFFER_OVERFLOW 映射为 ERROR_MORE_DATA，其余缓冲不足结果映射为 ERROR_INSUFFICIENT_BUFFER，成功时不改 LastError。

承载 ABI 与 WoW64 原生 AMD64 的 NT 入口分别填写其 ABI 的 IO_STATUS_BLOCK（IOSB），并直接返回生成器给出的同一 NTSTATUS。生成器内部操作按所属架构保留当前错误值；Win32 的实际错误输出由入口写入。长度协议见[画像入口](#画像入口)，卷信息入口独立按信息类生成。

### DXGI 描述

以下同原型方法声明在 dxgi.h。它们直接填写完整描述并返回 S_OK，不调用原 GetDesc 方法：

```c
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc(IDXGIAdapter *self, DXGI_ADAPTER_DESC *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc1(IDXGIAdapter1 *self, DXGI_ADAPTER_DESC1 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc2(IDXGIAdapter2 *self, DXGI_ADAPTER_DESC2 *output);
HRESULT STDMETHODCALLTYPE dxgi_hook_get_desc3(IDXGIAdapter4 *self, DXGI_ADAPTER_DESC3 *output);
```

DXGI 的专用显存、专用系统内存和共享系统内存分别为 gpu_memory_bytes、0 和 memory_bytes÷2；x86 的 SIZE_T 字段超过可表示范围时饱和为 SIZE_MAX。Flags 为 0，图形与计算抢占粒度为 DMA buffer boundary。字段类型依据 [DXGI_ADAPTER_DESC2](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/ns-dxgi1_2-dxgi_adapter_desc2)，固定 LUID 见[数据来源](#应答入口与数据来源)。

### 共享输出类型与 ABI

共享画像输出类型及转换接口声明在 hardware.h：

```c
typedef struct hardware_value { DWORD type, length; BYTE bytes[1024]; } hardware_value_t;
void hardware_value_ansi(hardware_value_t *value);
```

`type` 为注册表值类型，`length` 为 `bytes` 中结果的字节数。`hardware_value_ansi` 仅就地转换字符串类型，保留 LastError 与 TEB.LastStatusValue；registry 和 device 各自处理 API 输出协议。

硬件目录定位、命名值生成、身份生成和设备 IO 生成由承载位数与 native AMD64 共源编译。SetupAPI 属性生成、注册表目录条数与按序号取值、ANSI 值转换只由 HOST handler 消费，仅编译承载位数版本；native 注册表目录定位仍使用同源设备实例身份生成。

### 专项方法绑定

WMI 初始化归 wbem_binding.c，DXGI 初始化归 dxgi_binding.c；闭集方法数组仍由各专项拥有。

```c
/* guest 前、非 VEH、无项目锁；主动取得真实接口并读取方法地址，
 * 释放本次接口前登记静态方法数组及代码位置。实际系统失败经 common 终止。 */
void wbem_init(void);
void dxgi_init(void);
```

wbem_init 调用 CoInitializeEx 建立本次 COM 使用，已有不同 apartment 模式时沿当前已初始化 COM 执行；只有本次成功的初始化计数才以 CoUninitialize 配对。通过 CoCreateInstance 创建 IWbemLocator，再以 ROOT\CIMV2 调用 ConnectServer 取得 IWbemServices，读取既定服务方法槽；不执行硬件查询、不调用 CoInitializeSecurity 或改写样本 COM 安全设置。

Services、Locator 和 BSTR 由本帧取得并在返回前释放，保留两个当前 Windows 错误值。依据见 [CoInitializeEx](https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex)及 [WMI 命名空间连接](https://learn.microsoft.com/en-us/windows/win32/wmisdk/creating-a-connection-to-a-wmi-namespace)。

dxgi_init 通过 CreateDXGIFactory1 创建真实 Factory，并以 EnumAdapters 取得 Adapter，从其真实 QueryInterface 取得 Adapter1 / 2 / 4，读取 GetDesc / 1 / 2 / 3 方法。EnumAdapters 返回 DXGI_ERROR_NOT_FOUND 表示没有交付 Adapter，不存在待登记方法；其余实际失败经 common 终止。所有临时接口由本帧释放，保留两个当前 Windows 错误值。

DXGI 系统库作为后端的普通链接依赖交 Windows 管理，依据见 [CreateDXGIFactory1](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-createdxgifactory1)。

初始化发生实际失败时，发现处按 [common 致命终止](design/common.md#致命终止)向已建立的故障通道记录一次，然后结束进程，不向调用方交付部分初始化的后端。释放临时 COM 对象不撤销已取得的方法位置；地址随所属模块装卸由 [api](design/api.md#方法绑定与地址查询)登记及清除，重载按模块内位置恢复，不重新创建对象。

CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及其交换链版本沿 Windows 原流程执行，不在运行时绑定方法；普通 SDK 参数和返回日志仍由模块符号索引提供。WMI 与 DXGI 的实际查询干预及固定画像输出保持既定契约。

### 画像范围之外

普通 Windows 对象、资源、调度和非画像查询仍归 Windows。只接管已登记入口，不增加 RPC、会话、虚拟设备或脱壳策略。Wine 的非画像属性和 wine_get_version 等入口继续使用原结果；固定画像不扩展为完整系统仿真。

## 系统与设备查询

### 系统信息与处理器查询

#### 系统职责

本模块提供系统信息、内存容量、处理器数量、拓扑、特性及 CPU 集合的通用入口。初始化时保存真实地址空间元数据，查询中的硬件字段使用[唯一画像](#应答入口与数据来源)生成；表外查询交 Windows。

共享实现在 `system.c`，声明位于 `system.h`，由 api_exports.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](design/dispatch.md#同原型-hook-完成一次调用)。

#### 系统接口

```c
void system_init(void); /* 第 7 步，guest 前单线程写地址空间元数据；之后只读 */
NTSTATUS system_nt_query_system_information(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class, PVOID info,
                                              ULONG length, PULONG returned);
NTSTATUS system_nt_query_system_information_ex(const api_binding_t *b, SYSTEM_INFORMATION_CLASS info_class,
                                                 PVOID input, ULONG input_length, PVOID info, ULONG length,
                                                 PULONG returned);
VOID system_get_system_info(const api_binding_t *b, LPSYSTEM_INFO info);
DWORD system_get_processor_count(const api_binding_t *b, WORD group);
WORD system_get_processor_group_count(const api_binding_t *b);
BOOL system_get_system_cpu_set_information(const api_binding_t *b, PSYSTEM_CPU_SET_INFORMATION information,
                                             ULONG length, PULONG returned, HANDLE process, ULONG flags);
VOID system_global_memory_status(const api_binding_t *b, LPMEMORYSTATUS status);
BOOL system_global_memory_status_ex(const api_binding_t *b, LPMEMORYSTATUSEX status);
BOOL system_get_physically_installed_system_memory(const api_binding_t *b, PULONGLONG kilobytes);
BOOL system_get_logical_processor_information(const api_binding_t *b, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer,
                                                PDWORD length);
BOOL system_get_logical_processor_information_ex(const api_binding_t *b, LOGICAL_PROCESSOR_RELATIONSHIP relation,
                                                   PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buffer, PDWORD length);
BOOL system_is_processor_feature_present(const api_binding_t *b, DWORD feature);
```

#### 系统状态与所有权

地址空间元数据只由 system_init 写入一次，之后所有 system 查询只读使用，数据在进程期内有效。分配粒度直接读取 common 的 g_allocation_granularity，不另存副本。本模块不保存宿主硬件画像，也不需要运行期同步。

```c
typedef struct system_platform {
    gaddr_t minimum_address[2], maximum_address[2]; /* 承载视图与原生 AMD64 视图 */
    WORD architecture, native_architecture;   /* GetSystemInfo / GetNativeSystemInfo */
} system_platform_t;
```

SystemKernelDebuggerInformation 的固定事实见 [process 反调试](#反调试)，输出布局与 NT 返回码由本模块处理。

#### 系统的 WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void system_register_native(void);
```

WoW64 native64 查询沿相同画像生成算法，Windows 输出结构按 AMD64 ABI 编译；拓扑算法由两种位数共用的私有实现定义。system_init 同时读取真实 native64 基本系统信息中的地址空间边界，保存在本模块进程期只读元数据；native64 handler 不使用 32 位承载进程的地址上限。

`system_platform` 由承载模块唯一定义。数组下标 0 保存 GetSystemInfo 返回的承载视图边界；PE32 初始化时，下标 1 保存真实 AMD64 NtQuerySystemInformation 返回的边界。原生 AMD64 handler 只读借用下标 1，普通入口使用下标 0。architecture 和 native_architecture 分别来自 GetSystemInfo 与 GetNativeSystemInfo。

页面大小与分配粒度借用 common 的 g_page_size 和 g_allocation_granularity，不在本模块复制。

### 注册表路径与画像输出

#### 注册表职责

本模块负责注册表路径定位、A/W 编码、Win32/NT 输出布局与原 API 分派。请求命中[画像目录](#固定注册表目录)后，未知值返回不存在，枚举到目录末尾时返回结束；目录未命中或辅助 NtQueryKey 无法取得路径时执行原查询。辅助路径查询失败时，handler 释放本次临时存储并恢复辅助调用前的错误值，再由原 API 消费原参数，处理普通句柄、权限和参数错误。路径所需的临时存储由本次调用释放，不缓存 HKEY 身份。

```mermaid
flowchart TD
    call[Reg / Nt 注册表调用] --> path[registry 定位请求路径]
    path --> lookup[hardware_registry_find]
    lookup --> directory{命中固定目录？}
    directory -->|否| original[registry 按原型调用原 API]
    directory -->|是| query{命名查询或枚举？}
    query -->|命名| value[hardware_registry_value 生成固定值]
    query -->|枚举| item[按目录条数定位 hardware_registry_at]
    value --> result[registry 处理编码、输出布局与返回码]
    item --> result
    result --> endcall[按原 ABI 返回并记录实际干预]
    original --> endnative[按原 ABI 返回真实结果]
```

共享实现在 `registry.c`，声明位于 `registry.h`，由 api_exports.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](design/dispatch.md#同原型-hook-完成一次调用)。

#### 输出与编码

固定值路径中的 RegGetValueA/W 沿 [RegGetValueW](https://learn.microsoft.com/en-us/windows/win32/api/winreg/nf-winreg-reggetvaluew) 的类型限制、失败清零和子键视图语义交付画像。指定视图时，路径身份取 Windows 在该视图实际打开的键；辅助打开或路径定位未取得画像目录时，以原参数调用原 RegGetValue，由 Windows 完成实际错误与 `RRF_ZEROONFAILURE` 输出清零。表外查询同样交原 API。

项目固定 Wine 12.0-rc2 的 [wine-registry-output.patch](../patches/wine-registry-output.patch)让 kernelbase/registry.c 的 A/W 入口在子键打开失败时沿统一失败输出返回，按本次输入容量清零，保留原错误及未取得的类型、长度输出；成功查询与类型限制沿 Wine 原实现执行。

`RegEnumValueA/W` 命中目录内的值时，按各自容量交付名称和数据。名称或请求的数据缓冲区不足时返回 `ERROR_MORE_DATA`，两者均满足时返回 `ERROR_SUCCESS`。完成输出后只记录一次最终返回码及数据长度。

#### 注册表接口

共享画像值与 ANSI 转换归 hardware.h；registry 只消费本次结果并处理输出。

```c
LSTATUS registry_query_value_ex_w(const api_binding_t *b, HKEY key, LPCWSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length);
LSTATUS registry_query_value_ex_a(const api_binding_t *b, HKEY key, LPCSTR name, LPDWORD reserved, LPDWORD type,
                                      LPBYTE output, LPDWORD length);
LSTATUS registry_get_value_w(const api_binding_t *b, HKEY key, LPCWSTR subkey, LPCWSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length);
LSTATUS registry_get_value_a(const api_binding_t *b, HKEY key, LPCSTR subkey, LPCSTR name, DWORD flags,
                                 LPDWORD type, PVOID output, LPDWORD length);
LSTATUS registry_enum_value_w(const api_binding_t *b, HKEY key, DWORD index, LPWSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
LSTATUS registry_enum_value_a(const api_binding_t *b, HKEY key, DWORD index, LPSTR name, LPDWORD name_length,
                                  LPDWORD reserved, LPDWORD type, LPBYTE output, LPDWORD length);
NTSTATUS registry_nt_query_value_key(const api_binding_t *b, HANDLE key, PUNICODE_STRING name, ULONG info_class,
                                     PVOID output, ULONG length, PULONG returned);
```

#### 注册表的 WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void registry_register_native(void);
```

WoW64 native64 NtQueryValueKey 在真实 AMD64 帧读取 UNICODE_STRING，调用同源编译的目录和值生成算法，并生成原生输出及干预日志。路径定位使用完整句柄的真实 native NtQueryKey(KeyNameInformation)，只读取请求路径，不读取真实值或分类，不缓存键身份；未命中目录调用准确的原 NT 入口。

```c
/* hardware.h；按 AMD64 ABI 编译，通过 UC_ABI 选择内部链接名。
 * find 返回唯一只读目录的借用地址，未命中返回 NULL。 */
const hardware_registry_directory_t *hardware_registry_find(const wchar_t *path) UC_ABI(hardware_registry_find);
bool hardware_registry_value(const hardware_registry_directory_t *directory,
    const wchar_t *name, hardware_value_t *value) UC_ABI(hardware_registry_value);
```

NtQueryKey 的长度协商和实际路径缓冲、按 UNICODE_STRING.Length 复制的值名及零初始化的 hardware_value_t 均归当前原生帧；计数字符串在本帧补终止 NUL，返回或 Windows 展开时结束存储寿命。目录和值生成没有 C32 包或辅助往返。普通参数仍按原执行路径直接访问，不增加预检；辅助路径查询失败恢复两个 TEB 的错误值并调用原 NtQueryValueKey，内部自有资源失败仍沿 common 失败边界处理。

KEY_NAME_INFORMATION.Name 与 UNICODE_STRING.Length 的计数语义见 [KEY_NAME_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntddk/ns-ntddk-_key_name_information) 和 [UNICODE_STRING](https://learn.microsoft.com/en-us/windows/win32/api/ntdef/ns-ntdef-_unicode_string)。

### SetupAPI 与设备 IO

#### 设备职责

本模块提供 SetupAPI 与设备 IO 的通用入口。handler 按请求类、属性或控制码调用[硬件数据生成器](#画像入口)；表外请求按真实原型调用原 API。命中画像的 IO 在本次调用内直接完成，不产生新的 APC、事件或 IOCP 通知状态。

共享实现在 `device.c`，声明位于 `device.h`，由 api_exports.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](design/dispatch.md#同原型-hook-完成一次调用)。

#### 设备接口

```c
typedef VOID (NTAPI *device_io_apc_t)(PVOID context, PIO_STATUS_BLOCK status, ULONG reserved);
```

```c
BOOL device_setup_di_get_device_registry_property_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                      DWORD property, PDWORD type, PBYTE output, DWORD length,
                                                      PDWORD returned);
BOOL device_setup_di_get_device_registry_property_a(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                      DWORD property, PDWORD type, PBYTE output, DWORD length,
                                                      PDWORD returned);
BOOL device_setup_di_get_device_property_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                             const DEVPROPKEY *property, DEVPROPTYPE *type, PBYTE output, DWORD length,
                                             PDWORD returned, DWORD flags);
BOOL device_setup_di_get_device_instance_id_w(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                PWSTR output, DWORD length, PDWORD returned);
BOOL device_setup_di_get_device_instance_id_a(const api_binding_t *b, HDEVINFO devices, PSP_DEVINFO_DATA device,
                                                PSTR output, DWORD length, PDWORD returned);
BOOL device_io_control(const api_binding_t *b, HANDLE file, DWORD control, PVOID input, DWORD input_length,
                                PVOID output, DWORD output_length, LPDWORD returned, LPOVERLAPPED overlapped);
NTSTATUS device_nt_io_control_file(const api_binding_t *b, HANDLE file, HANDLE event, device_io_apc_t apc,
                                            PVOID context, PIO_STATUS_BLOCK status, ULONG control, PVOID input,
                                            ULONG input_length, PVOID output, ULONG output_length);
```

#### 设备的 WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void device_register_native(void);
```

WoW64 native64 NtDeviceIoControlFile 在原 AMD64 帧直接调用同源编译的硬件生成器，写实际输出和原生 IO_STATUS_BLOCK，并在同一帧完成干预日志。表外请求按准确原型和原参数调用 Windows，不借用 C32 生成包或执行辅助跨位调用。

硬件生成器的原型、输入输出借用期和部分交付规则统一见[设备 IO 单次分派](#设备-io-单次分派)。

该入口保留生成器的输入先消费和同址输入输出语义。原生路径的编码只消费固定画像，使用系统 RTL 的显式长度 ACP 转换，调用前后保护 TEB32/TEB64 的错误值；普通 A/W 接口继续使用所属 Win32 转换，不把原生画像转换作为一般编码接口。

### 磁盘空间与卷信息

#### 卷职责

本模块提供磁盘空间与 NT 卷查询的通用入口。表内容量类的结果直接使用[唯一画像](#画像入口)生成；未列入画像范围的 NT 信息类查询按原请求调用 Windows。

共享实现在 `volume.c`，声明位于 `volume.h`，由 api_exports.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](design/dispatch.md#同原型-hook-完成一次调用)。

#### 卷接口

```c
BOOL volume_get_disk_free_space_ex_w(const api_binding_t *b, LPCWSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free);
BOOL volume_get_disk_free_space_ex_a(const api_binding_t *b, LPCSTR directory, PULARGE_INTEGER available,
                                       PULARGE_INTEGER total, PULARGE_INTEGER free);
BOOL volume_get_disk_free_space_w(const api_binding_t *b, LPCWSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
BOOL volume_get_disk_free_space_a(const api_binding_t *b, LPCSTR root, LPDWORD sectors_per_cluster,
                                    LPDWORD bytes_per_sector, LPDWORD free_clusters, LPDWORD total_clusters);
NTSTATUS volume_nt_query_volume_information_file(const api_binding_t *b, HANDLE file, PIO_STATUS_BLOCK status,
                                                   PVOID output, ULONG length, ULONG info_class);
```

#### 卷的 WoW64 原生入口

```c
/* HOST32 初始化阶段登记本模块的原生 NT 入口；模板和 target 存储由本模块唯一持有。 */
void volume_register_native(void);
```

WoW64 native64 NtQueryVolumeInformationFile 在原 AMD64 帧生成同一只读画像、写原生 IO_STATUS_BLOCK，表外类调用准确原型的 Windows 入口。

### 显示设备枚举

#### 显示职责

本模块提供显示设备枚举入口。顶层枚举只返回一项[固定画像](#画像入口)，后续索引均报告枚举结束；device 非 NULL 的监视器查询调用原 API。

共享实现在 `display.c`，声明位于 `display.h`，由 api_exports.c 的同原型入口调用。线程、栈、错误值与日志边界见 [dispatch](design/dispatch.md#同原型-hook-完成一次调用)。

#### 显示接口

```c
BOOL display_enum_display_devices_w(const api_binding_t *b, LPCWSTR device, DWORD index, PDISPLAY_DEVICEW output,
                                     DWORD flags);
BOOL display_enum_display_devices_a(const api_binding_t *b, LPCSTR device, DWORD index, PDISPLAY_DEVICEA output,
                                     DWORD flags);
```

## WMI 查询与对象

本节使用 query 表示解析完成的查询计划，sink 表示调用方传入的 IWbemObjectSink 回调接收对象，provider 表示 Windows 的真实 WMI 数据提供方。MOF 是 GetObjectText 返回的类或实例文本。

### WMI 的固定序列与回调

WMI 表内十类统一使用固定序列。其中，Win32_PhysicalMemory 的条数为 `memory_modules`，其余九类各一条。过滤后的条数由画像条件求值决定，不通过枚举或丢弃宿主实例获得。各类固定属性和值继续使用同一份定义，SELECT 条件与投影也复用同一解析器及取值函数。

| 请求 | 时序 |
|---|---|
| GetObject | 按请求中的类名或固定实例路径直接生成本地对象；半同步形式交付已完成的本地 IWbemCallResult，无后台请求 |
| GetObjectAsync | 当前调用内向原 sink 交付本地对象并报告终态；表内不存在的实例直接报告 WBEM_E_NOT_FOUND，不查询 provider |
| ExecQuery / CreateInstanceEnum（含半同步标志） | 本次解析画像请求、建立 query 与枚举对象，直接交付本地枚举器 |
| Next / Skip | 在枚举对象的固定索引上筛选并推进；Next 只为实际交付项创建本地结果对象，Skip 不创建对象 |
| Reset / Clone | 直接复位游标，或复制当前游标到独立枚举对象；不先调用 provider 方法 |
| ExecQueryAsync / CreateInstanceEnumAsync | 在当前调用中完成筛选，直接调用原 sink 的 Indicate 交付画像，再调用 SetStatus 报告终态，随后返回；不提交真实异步查询 |
| NextAsync | 在当前调用中消费同一枚举对象，交付至本次数量或序列结束，回调完成后返回 |
| CancelAsyncCall | 画像请求在发起调用返回前已经完成，不保存取消记录；没有画像在途操作的取消按原服务接口执行 |
| Get / GetNames / 属性 Next / GetObjectText | 从本地属性定义、已交付对象值与同一投影生成，不先取得 provider 属性或 MOF 再覆盖 |

回调在同一真实线程、样本环境和样本栈中按原型执行。回调引发的 guest 重入沿 env 既有路径处理，不创建线程或 apartment。

Indicate 实际失败时，handler 停止本次后续交付，并以该结果报告终态；SetStatus 实际失败时，发起方法返回该失败结果。成功时，发起方法返回成功；NextAsync 的序列不足通过终态报告。

请求期间，handler 暂持 sink 和枚举对象的引用，并在返回前释放这些临时引用。回调期间不持项目锁；sink 若要在回调后保留已交付对象，必须在回调内对该对象调用 AddRef。

query 在发布前完成类、条件和投影的构造；处理器类的计划还在此时捕获 ProcessorId；发布后只读。GetObject 的路径选择和对象种类归[固定对象路径](#固定对象路径)，不经原生对象属性识别。表外类及未知查询语言直接交原服务；本地画像类中未定义的属性按本地 schema 缺席处理，不为补字段向 provider 查询。固定结果的系统属性、实例键及文本共用各类定义，不另建手写文本来源。

本地对象的接口范围与 Clone 行为见[枚举所有权](#枚举所有权)及[画像实例对象](#画像实例对象)。

### WMI 状态与接口

WMI 实现集中在 `src/backend/handlers/hardware/wbem/`。模块外只通过 `wbem.h` 调用 `wbem_init`；静态类与属性、查询计划、枚举器、结果对象、文本及 HOOK 的共享内部声明归 `wbem_int.h`，各自状态与资源仍由下表所列所有者管理。

| 状态 | 所有者、同步与寿命 |
|---|---|
| 固定硬件值及类 / 属性定义 | hardware / wbem 静态只读定义，进程期有效 |
| WMI query | 发起调用创建；枚举对象与结果对象各持实际引用；发布后只读，最后 Release 清理 |
| WMI 枚举对象 | 本地 COM 枚举器自身持有；叶锁只保护 cursor 的领取、复位和复制，锁外筛选、创建对象及回调；最后 Release 归还 query |
| WMI 结果对象 | 持 query、类/实例种类与已交付本地值；叶锁仅保护 Put / Clone 值及属性枚举位置，最后 Release 释放 |
| WMI 已完成调用结果 | 发起 GetObject 创建，仅持最终 HRESULT 与结果对象的一份引用；发布后只读，无锁、游标或在途状态，最后 Release 归还对象 |
| 画像 API 本次输出 | 调用帧临时值，调用方接收输出；handler 返回即结束借用 |

内部枚举和对象接口如下；SDK HOOK 原型见 [COM 接口 handler](#com-接口-handler)。枚举器和结果对象构造分别持有 query 引用；已完成调用结果另持结果对象引用。

```c
/* wbem_int.h（枚举）：另持 query 引用；Next 输出引用交 caller Release。
 * 仅游标在叶锁内更新，筛选、对象创建和回调在锁外。 */
IEnumWbemClassObject *wbem_enum_create(wbem_query_t *query);
/* 异步服务借用发起方持有的 query，以本帧局部位置遍历并交付；终态保留服务查询语义。 */
HRESULT wbem_enum_deliver(wbem_query_t *query, IWbemObjectSink *sink);
/* wbem_int.h（结果对象）：另持 query 引用，最后 Release 归还；kind 由创建入口写入，供系统属性、文本及 Clone 使用。
 * 本地值分配实际失败经 common 终止；构造时无项目锁、非 VEH。 */
typedef enum wbem_object_kind { WBEM_OBJECT_CLASS, WBEM_OBJECT_INSTANCE } wbem_object_kind_t;
IWbemClassObject *wbem_view_create(wbem_query_t *query, ULONG instance_index, wbem_object_kind_t kind);
/* 另持 object 的一份引用；object 在失败终态为 NULL，返回引用交 caller Release。 */
IWbemCallResult *wbem_call_result_create(IWbemClassObject *object, HRESULT status);
```

设备 IO 的即时完成、句柄与通知边界见[画像输出](#设备-io-单次分派)；这些请求不参与 WMI 对象状态。

### 固定对象路径

IWbemServices 的 GetObject / GetObjectAsync 在请求入口按静态类表识别请求；表外类以及 NULL 或空路径交原方法。

裸类名返回本地类对象，其 __GENUS=1，__RELPATH 为类名；固定实例路径返回本地实例，其 __GENUS=2。实例路径与 __RELPATH 共用同一个生成器：普通类使用 wbem_class_t.relpath，PhysicalMemory 按固定 index 生成。实例的五项系统属性（__CLASS、__GENUS、__NAMESPACE、__RELPATH、__PROPERTY_COUNT）及画像属性均由同一定义生成。

类对象使用同一属性 schema 与画像值，实例专属索引取 0。GetObjectText 为类对象生成含 CIMTYPE 类型声明的 class 定义（例如 `uint32 NumberOfCores = 16;`），为实例生成 instance of 赋值。创建入口写入对象种类，Get、文本生成和 Clone 读取该种类；引用终止时，这一状态随对象释放。

路径支持裸类、现有固定 __RELPATH 及 namespace:relpath 形式。匹配类名、键名与固定字符串值时忽略大小写，并接受单引号、双引号及分隔符周围的空白。namespace 分隔符只在引号外识别，LogicalDisk 的 `C:` 属于键值。显式 namespace 必须为该固定类定义的 namespace，不能选择任意宿主 namespace。表内未知实例或不匹配的显式 namespace 返回 WBEM_E_NOT_FOUND，不交真实 provider；不支持的表内路径语法按本地结果 WBEM_E_INVALID_OBJECT_PATH 返回，不以真实路径解析器兜底。

GetObject 的同步形式返回最终 HRESULT。object 输出参数非 NULL 时，成功则交付一份对象引用，失败则将输出置 NULL；call_result 输出参数非 NULL 时，将输出置 NULL。带 WBEM_FLAG_RETURN_IMMEDIATELY 时，非 NULL 的 object 输出参数置 NULL，call_result 则交付已完成的 IWbemCallResult，发起方法返回 WBEM_S_NO_ERROR。

GetCallStatus 自身返回 WBEM_S_NO_ERROR，并将最终 HRESULT 写到状态输出。GetResultObject 成功时 AddRef 并交付同一对象，失败时置空输出并返回最终 HRESULT。该接口只保存最终 HRESULT 和对象引用，不保存请求、等待、通知、取消或重试状态。GetResultServices / GetResultString 不用于本地 GetObject 结果；这两个方法置空输出并返回 WBEM_E_INVALID_OPERATION。本地调用结果仅支持 IUnknown / IWbemCallResult，最后一次 Release 归还其持有的对象。

API 的输出接口依据 [GetObject](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobject) 与 [IWbemCallResult](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nn-wbemcli-iwbemcallresult)；本地结果始终完成是本项目的固定画像契约。

GetObjectAsync 直接回调 sink。成功时先调用一次 Indicate，再调用 SetStatus；表内实例缺失或路径非法时，不调用 Indicate，而是直接以 NOT_FOUND 或 INVALID_OBJECT_PATH 报告终态。SetStatus 成功时发起方法返回 WBEM_S_NO_ERROR；回调自身失败沿既有直接回调规则处理，返回前释放本次引用。接口定义见 [GetObjectAsync](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/nf-wbemcli-iwbemservices-getobjectasync)，具体当前调用内完成的时序归本模块。

### 画像 SELECT 计划

发起线程在一次调用内构造完整的查询计划。`wbem_query_create_wql` 根据 SysStringLen 为完整 BSTR 建立本次调用内的副本。原文、长度及类头后的解析位置均为构建期局部状态，原文副本在返回前释放。

parse_head 负责识别类头：它先使用同一 lexer 找到 FROM 类名，表外类立即返回 NULL，由服务入口使用原语言、原 BSTR 及其它原形参执行原调用；只有画像类才继续完整解析投影及条件。未知语言由服务入口直接交原方法，不进入构造函数。画像类的表达式语义无法执行时，经 common 终止，不转为表外请求继续转发。

`wbem_query_create_class` 直接消费静态类定义，建立无条件、全属性可见的计划。CreateInstanceEnum / CreateInstanceEnumAsync 先以 `wbem_class_find(filter, SysStringLen(filter))` 识别完整原类参数；只有完整匹配的表内类进入构造，尾随文本、内嵌 NUL 或其它表外名称仍按原 BSTR 交原方法，不改为 WQL 解析。GetObject / GetObjectAsync 按[固定路径规则](#固定对象路径)取得 klass、对象种类及实例 index 后，直接用该 klass 构造，并交付本地对象或已完成的 CallResult。

两个构造函数都在原调用线程完成构造；仅处理器类的计划捕获 ProcessorId，其它类不保存该值。构造完成后，将新建 query 的初始引用交给发起调用；枚举对象与已交付对象分别持有自己的 query 引用。最后一次 Release 释放条件树及其自有字符串、投影和 ProcessorId；静态类定义只借用，不释放。

```mermaid
flowchart TD
    request[服务请求入口] --> route{请求种类}
    route -->|ExecQuery / Async| language{语言为 WQL}
    language -->|否| original[原接口与原形参调用]
    language -->|是| head[create_wql：parse_head 识别类]
    head --> known{命中固定类}
    known -->|否：返回 NULL| original
    known -->|是| parse[构建期完整解析投影与条件]
    route -->|CreateInstanceEnum / Async| full[按原 BSTR 全长匹配固定类]
    full --> class_known{完整匹配}
    class_known -->|否| original
    class_known -->|是| direct[create_class：直接使用 klass]
    route -->|GetObject / Async 已选固定对象| direct
    parse --> capture[原调用线程捕获 ProcessorId]
    direct --> capture
    capture --> publish[将查询计划的初始引用交给发起调用]
    publish --> consumers[枚举对象 / view 各持 query 引用；发起调用释放初始引用]
```

SELECT 范围保持单类 FROM、* / 属性投影、括号、AND / OR / NOT、关系比较、LIKE（% / _ / 字符集合与范围）、IS [NOT] NULL、布尔/字符串/整数/浮点常量和属性比较。字符串比较不区分大小写；NULL 使用三值逻辑；未定义属性按 NULL 求值。解析器消费完整 BSTR；无法执行画像表达式语义时经 common 终止，不把查询发送给宿主并等待其接受。

条件求值直接读取完整固定实例，投影只决定已交付对象的可见字段。因此，__PROPERTY_COUNT 在筛选时表示完整属性数，交付后表示投影属性数。Skip 不创建对象。ProcessorId 只从原调用方的当前 Uc 捕获一次，其后跨线程使用时只复制该值；其 CIMTYPE 始终读取静态属性定义，不随查询计划另存。

属性求值只消费固定画像生成的三种 VARIANT 表示：字符串和 uint64 使用 VT_BSTR，布尔使用 VT_BOOL，其余画像整数使用 VT_I4；uint64 的数值解码及 VT_I4 的有无符号解释由同一属性定义的 CIMTYPE 决定。数字常量直接形成内部数值，NULL 常量及未定义属性直接形成内部 NULL，不经属性 VARIANT 解码。

```c
typedef struct wbem_class wbem_class_t;
typedef struct wbem_query wbem_query_t;
/* wbem_query.c 内部设计摘录：构造者写入后只读，只有 refs 可变。
 * query_node_t 仍拥有各节点字符串，不借用构建期 BSTR。 */
struct wbem_query {
    volatile LONG refs;
    const wbem_class_t *klass; /* 静态定义；构造完成的查询计划始终命中固定类。 */
    query_node_t *condition, *allocated; /* 条件入口及最终释放的节点链；无条件时为空。 */
    VARIANT processor_id; /* CPU 计划由原调用线程捕获；其它类为空。 */
    wchar_t **projection; /* 构造者拥有各字段名；全属性计划为空。 */
    size_t projection_count;
};

/* wbem_int.h（查询计划）：原承载线程、样本环境、无项目锁、非 VEH。
 * 返回构造完成的查询计划，初始引用计数为 1；私有操作保留两个当前错误值，不持 COM 引用。
 * WQL 表外返回 NULL；画像表达式不支持或内部操作失败经 common 终止。 */
wbem_query_t *wbem_query_create_wql(BSTR text);
/* caller 已取得静态固定类；直接构造全属性、无条件的查询计划。 */
wbem_query_t *wbem_query_create_class(const wbem_class_t *klass);
void wbem_query_add_ref(wbem_query_t *query);
void wbem_query_release(wbem_query_t *query);
/* 借用已构造查询计划的静态类定义；不触发解析。 */
const wbem_class_t *wbem_query_class(wbem_query_t *query);
/* 成功输出的 VARIANT 归 caller VariantClear；发布后的读取不依赖 env 当前层。 */
bool wbem_query_value(wbem_query_t *query, ULONG instance_index, LPCWSTR property, VARIANT *value, CIMTYPE *type);
bool wbem_query_matches(wbem_query_t *query, ULONG instance_index);
/* 只读投影选择，允许对象叶锁内读取。 */
bool wbem_query_selected(wbem_query_t *query, LPCWSTR property);
```

### 枚举所有权

```c
/* wbem_enum.c 私有布局；query、cursor 和 COM 身份共用一次分配。 */
typedef struct wbem_enum {
    IEnumWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    SRWLOCK lock; /* 叶锁，只保护 cursor */
    ULONG cursor;
} wbem_enum_t;
```

枚举器持有 query 引用，并自行保存 cursor；不持有真实 provider 的枚举对象。Next 取得请求数量的对象时返回 WBEM_S_NO_ERROR；序列耗尽且数量不足时返回 WBEM_S_FALSE。Next / Skip 的 timeout 参数不会引入等待，因为固定候选序列已在本地可用。Reset 将 cursor 归零；Clone 在叶锁内复制位置，随后在锁外建立独立枚举对象。QueryInterface（QI）仅支持 IUnknown / IEnumWbemClassObject，最后一次 Release 释放 query 引用及枚举器自身。枚举器不转发真实 COM 代理的安全接口。

Clone 只共享 query，每个独立枚举对象持有自己的一份 query 引用。

### 画像实例对象

```c
typedef struct wbem_view {
    IWbemClassObject iface;
    volatile LONG refs;
    wbem_query_t *query;
    ULONG instance_index;
    wbem_object_kind_t kind; /* 创建入口写，系统属性、文本与 Clone 读；对象存活期有效。 */
    VARIANT *values; /* 已交付对象的局部 Put 值，按统一属性定义排列。 */
    SRWLOCK lock; /* 叶锁：保护本地值与属性游标，锁外交付输出。 */
    LONG enum_pos, enum_flags;
} wbem_view_t;

/* wbem_view.c：发起 GetObject 创建，发布后仅引用计数可变。
 * 最后 Release 归还 object 并释放记录；无后台执行或项目锁。 */
typedef struct wbem_call_result {
    IWbemCallResult iface;
    volatile LONG refs;
    IWbemClassObject *object; /* 成功时持一份引用，失败终态为 NULL。 */
    HRESULT status;          /* 发起调用生成的最终结果，方法直接读取。 */
} wbem_call_result_t;
```

对象持有 query 引用和已交付实例的本地 VARIANT 值，不持有 provider 对象。Get、GetNames、属性 Next 和 GetObjectText 共用类定义及投影；Get 请求未定义或未选择的字段时返回 WBEM_E_NOT_FOUND，其它三项只输出本对象可见的字段。

Put 将非系统字段复制到本对象，系统属性保持只读。Clone 复制当前本地值并共享只读 query，同时把新对象的属性枚举置于尚未开始的状态。Begin/EndEnumeration 与 Next 只使用本对象的游标。

QI 仅支持 IUnknown / IWbemClassObject，InheritsFrom 返回 WBEM_S_FALSE。对于限定符、来源、方法、Spawn、CompareTo 和 Delete，本地对象均保留 WBEM_E_NOT_SUPPORTED 行为，不向 provider 转发。最后一次 Release 清理本地值和 query。对象叶锁只保护本地值及属性游标，输出交付与回调均在锁外完成。

GetObjectText 根据本次选中的本地值和对象种类，生成 `class <类名>` 或 `instance of <类名>` 形式的 MOF 文本。文本生成与属性读取共用一份值，不扫描宿主原文。uint64 使用加引号的十进制表示，字符串转义由序列化函数处理。

```c
typedef struct wbem_text_property {
    LPCWSTR name;
    VARIANT value;
    CIMTYPE type;
} wbem_text_property_t;

/* wbem_int.h（对象文本）；原线程、无项目锁、非 VEH；输入只借用至返回；返回 BSTR 归 caller SysFreeString。
 * 选中属性由同一对象定义和值取得，不读取原 MOF；实际分配失败经 common。 */
BSTR wbem_text_create(LPCWSTR klass, wbem_object_kind_t kind,
    const wbem_text_property_t *properties, size_t count);

```

### COM 接口 handler

以下 SDK 同原型方法归 wbem_int.h；调用约束见[直接完成与输出](#直接完成与输出)。

```c
/* 服务请求入口直接交付本地对象；不经原生属性覆盖。 */
HRESULT STDMETHODCALLTYPE wbem_hook_get_object(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemClassObject **object, IWbemCallResult **call_result);
HRESULT STDMETHODCALLTYPE wbem_hook_get_object_async(IWbemServices *self, const BSTR path, long flags,
    IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query(IWbemServices *self, const BSTR language, const BSTR query, long flags,
                                               IWbemContext *context, IEnumWbemClassObject **result);
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum(IWbemServices *self, const BSTR filter, long flags,
                                                         IWbemContext *context, IEnumWbemClassObject **result);
HRESULT STDMETHODCALLTYPE wbem_hook_exec_query_async(IWbemServices *self, const BSTR language, const BSTR query,
                                                     long flags, IWbemContext *context, IWbemObjectSink *sink);
HRESULT STDMETHODCALLTYPE wbem_hook_create_instance_enum_async(IWbemServices *self, const BSTR filter, long flags,
                                                               IWbemContext *context, IWbemObjectSink *sink);

```

WMI / DXGI 在后端启动时主动创建真实对象并读取所需 vtable 槽。方法代码地址及签名、handler 登记属于代码模块，不跟随对象实例的创建和销毁；不读取将被画像替代的属性。本地结果、枚举器与已完成调用结果的只读 vtable 在同一初始化阶段登记纯日志方法。

服务方法的取得与发布见[专项方法绑定](#专项方法绑定)；表内对象的属性方法只使用本地 schema。CancelAsyncCall 按真实服务方法执行，画像回调在发起调用内完成。

### 回调展开与引用释放

WMI 画像的同步回调沿真实调用帧执行。临时 self、sink、object、enumerator 与 query 引用由取得它的帧在 finally 中释放，覆盖正常返回及 Windows 异常展开；释放保留回调错误值，不捕获或替换样本异常，不建立通用 callback leave/post/abandon 协议。

### WMI 属性

所有表内类共用一份类型和取值定义。uint32 / uint16 / sint32 使用 VT_I4，uint64 使用十进制 VT_BSTR，字符串使用 VT_BSTR，布尔使用 VT_BOOL；类型依据 [CIMTYPE_ENUMERATION](https://learn.microsoft.com/en-us/windows/win32/api/wbemcli/ne-wbemcli-tag_cimtype_enumeration)。

```c
typedef enum wbem_profile_kind {
    WBEM_CPU_BRAND, WBEM_CPU_VENDOR, WBEM_CPU_CAPTION,
    WBEM_CPU_MHZ, WBEM_CPU_MAX_MHZ, WBEM_CPU_BUS_MHZ, WBEM_CPU_LEVEL, WBEM_CPU_REVISION,
    WBEM_SYSTEM_MANUFACTURER, WBEM_SYSTEM_MODEL,
    WBEM_DISK_MODEL, WBEM_DISK_SERIAL, WBEM_DISK_FIRMWARE, WBEM_DISK_SECTOR_BYTES, WBEM_DISK_SECTORS,
    WBEM_DISK_MANUFACTURER, WBEM_DISK_CYLINDERS, WBEM_DISK_TRACKS_PER_CYLINDER,
    WBEM_DISK_SECTORS_PER_TRACK, WBEM_DISK_TRACKS, WBEM_DISK_PNP_ID,
    WBEM_GPU_MANUFACTURER, WBEM_GPU_DRIVER_VERSION,
    WBEM_CPU_CORES, WBEM_LOGICAL_PROCESSORS, WBEM_L2_KB, WBEM_L3_KB, WBEM_PROCESSOR_ID,
    WBEM_MEMORY_BYTES, WBEM_PACKAGES, WBEM_MEMORY_KB, WBEM_FREE_MEMORY_KB,
    WBEM_GPU_NAME, WBEM_GPU_RAM, WBEM_GPU_PNP_ID, WBEM_DISK_BYTES, WBEM_FREE_DISK_BYTES,
    WBEM_TEMPERATURE_KELVIN, WBEM_TEMPERATURE_CELSIUS, WBEM_FAN_RPM,
    WBEM_TEXT, WBEM_TRUE,
    WBEM_MEMORY_CAPACITY, WBEM_MEMORY_SPEED, WBEM_MEMORY_MANUFACTURER, WBEM_MEMORY_PART,
    WBEM_MEMORY_SERIAL, WBEM_MEMORY_LOCATOR, WBEM_MEMORY_BANK, WBEM_MEMORY_TAG,
    WBEM_MEMORY_FORM_FACTOR, WBEM_MEMORY_WIDTH, WBEM_MEMORY_TYPE, WBEM_MEMORY_SMBIOS_TYPE,
    WBEM_MEMORY_TYPE_DETAIL, WBEM_MEMORY_VOLTAGE, WBEM_MEMORY_RANK,
} wbem_profile_kind_t;

typedef struct wbem_property {
    const wchar_t *name;          /* 静态属性名，不区分大小写匹配 */
    wbem_profile_kind_t kind;     /* 固定值或同一 profile 字段的单位转换 */
    CIMTYPE type;                /* 同时决定 VARIANT 与 API 类型输出 */
    const wchar_t *text;         /* 仅 WBEM_TEXT 使用的静态文本 */
} wbem_property_t;
typedef struct wbem_class {
    const wchar_t *name;         /* 静态类名；query 只借用本定义 */
    const wchar_t *name_space;   /* 固定实例的 __NAMESPACE */
    const wchar_t *relpath;      /* 固定实例的 __RELPATH；内存条由实例序号生成 */
    const wbem_property_t *properties;
    size_t property_count;      /* 本类只读属性数，所有消费者共用 */
} wbem_class_t;

```

#### `Win32_Processor`

| 属性 | 画像值 |
|---|---|
| `Name` | `cpu_brand` |
| `Manufacturer` | `cpu_vendor` |
| `NumberOfCores`、`NumberOfEnabledCore` | `performance_cores + efficiency_cores` |
| `NumberOfLogicalProcessors`、`ThreadCount` | 逻辑处理器总数 |
| `L2CacheSize`、`L3CacheSize`（KB） | 对应层级全部缓存实例容量之和 / 1024：每项 `caches` 的实例数为所属核心组核心数 / `sharing_cores`（封装项为 1），画像为 L2 14336、L3 30720 |
| `ProcessorId` | 本承载线程当前层实例的画像 CPUID 叶 1 EDX、EAX 按 `%08X%08X`；runtime_current_cpuid 先查询该实例模型，再调用 hardware_cpuid，与仿真指令路径共用合成逻辑；不执行 guest 或用户 CPUID hook |
| `Caption`、`Description` | 从 cpu_signature 生成 `Intel64 Family 6 Model 151 Stepping 2` |
| `CurrentClockSpeed`、`MaxClockSpeed`、`ExtClock` | cpu_mhz、cpu_max_mhz、cpu_bus_mhz |
| `Level`、`Revision` | 与 GetSystemInfo 的 level/revision 同源 |

#### `Win32_ComputerSystem`

| 属性 | 画像值 |
|---|---|
| `TotalPhysicalMemory` | `memory_bytes` |
| `NumberOfLogicalProcessors` | 逻辑处理器总数 |
| `NumberOfProcessors` | 1（单封装） |
| `Manufacturer`、`Model` | system_manufacturer、system_model |

#### `Win32_OperatingSystem`

| 属性 | 画像值 |
|---|---|
| `TotalVisibleMemorySize`（KB） | `memory_bytes / 1024` |
| `FreePhysicalMemory`（KB） | `available_memory_bytes / 1024` |

#### `Win32_VideoController`

| 属性 | 画像值 |
|---|---|
| `Name`、`Caption`、`Description`、`VideoProcessor` | `gpu` |
| `AdapterRAM`（uint32） | min(`gpu_memory_bytes`, `0xFFFFFFFF`) |
| `PNPDeviceID` | `hardware_gpu_id` 生成的完整标识加 `\0000`，ROOT 和 PCI 来源均直接生成 |
| `AdapterCompatibility`、`DriverVersion` | gpu_manufacturer、gpu_driver_version |

#### `Win32_DiskDrive`

| 属性 | 画像值 |
|---|---|
| `Size` | `disk_bytes` |
| `Model`、`Caption` | disk_model |
| `SerialNumber`、`FirmwareRevision` | disk_serial、disk_firmware |
| `BytesPerSector`、`TotalSectors` | disk_bytes_per_sector（VT_I4）、disk_bytes / disk_bytes_per_sector（VT_BSTR） |
| `Manufacturer`、`PNPDeviceID` | disk_manufacturer；hardware_disk_instance_id 生成 `SCSI\Disk<disk_model>\<disk_serial>`，与 SetupAPI 实例 ID 共用 |
| `TotalCylinders`、`TracksPerCylinder`、`SectorsPerTrack`、`TotalHeads`、`TotalTracks` | 柱面数 `disk_bytes / (disk_bytes_per_sector * disk_tracks_per_cylinder * disk_sectors_per_track)` 向下取整；每柱面磁道数/磁头数 disk_tracks_per_cylinder，每磁道扇区 disk_sectors_per_track；总磁道为柱面数 × 每柱面磁道，与 IOCTL 几何同源 |

#### `Win32_LogicalDisk`

| 属性 | 画像值 |
|---|---|
| `Size` | `disk_bytes` |
| `FreeSpace` | `free_disk_bytes` |

#### `MSAcpi_ThermalZoneTemperature`

| 属性 | 画像值 |
|---|---|
| `CurrentTemperature`（读数，VT_I4） | `temperature_tenths + 2732`（0.1 K，画像 3182） |

#### `Win32_TemperatureProbe`

| 属性 | 画像值 |
|---|---|
| `CurrentReading`（读数，VT_I4） | `temperature_tenths`（0.1°C，画像 450） |

#### `Win32_Fan`

| 属性 | 画像值 |
|---|---|
| `DesiredSpeed`（读数，VT_BSTR） | `fan_rpm`（画像 `"1200"`） |

#### `Win32_PhysicalMemory`

当前画像固定两条 16GiB 实例，容量总和为 `memory_bytes`；其它表内类各一条。下表中的序号 i 从 0 开始：

| 属性 | 画像值 |
|---|---|
| `Capacity`（uint64） | `memory_bytes / memory_modules` |
| Speed / ConfiguredClockSpeed | memory_speed_mhz |
| Manufacturer / PartNumber | memory_manufacturer / memory_part_number |
| SerialNumber / DeviceLocator / BankLabel / Tag | UC000001 起按 i+1 编号；DIMM<i> / BANK<i> / PhysicalMemory<i> |
| FormFactor / DataWidth / TotalWidth | 8 / 64 / 64 |
| MemoryType / SMBIOSMemoryType / TypeDetail | 0 / 34 / 128 |
| ConfiguredVoltage / MinVoltage / MaxVoltage / Attributes | 1100 / 1100 / 1100 / 1 |

类与属性共用一套只读定义，固定 schema 和实例值不来自 provider。

### 传感器

传感器与设备信息画像一样返回固定值：无论宿主是否存在该类实例，样本都看到下表的画像实例与读数。单位由本地属性定义及取值换算共同确定。

| namespace | 类 | 固定实例与属性 |
|---|---|---|
| `ROOT\WMI` | `MSAcpi_ThermalZoneTemperature` | `InstanceName` = `ACPI\ThermalZone\TZ00_0`；`CurrentTemperature`（uint32，限定符 “tenths of degrees Kelvin”）= 3182（45.0°C）；`Active` = TRUE |
| `ROOT\CIMV2` | `Win32_TemperatureProbe` | `DeviceID` = `TemperatureProbe0`；`Name` = `Numeric Sensor`；`CurrentReading`（sint32，Units “tenths of degrees centigrade”）= 450；`Status` = `OK` |
| `ROOT\CIMV2` | `Win32_Fan` | `DeviceID` = `Fan0`；`Name` = `Cooling Device`；`DesiredSpeed`（uint64，Units “revolutions per minute”）= 1200；`ActiveCooling` = TRUE；`VariableSpeed` = TRUE；`Status` = `OK` |

## 系统加密

### 职责与平台范围

SystemFunction033 由同原型 handler 接管。Windows 原生分支直接调用本次 binding 的原 SystemFunction033；Wine 分支复用系统提供的真实 SystemFunction032 执行 RC4，不自写算法、不修改样本、不修改 Wine DLL、不自行生成成功或进行额外参数预检。

项目固定 Wine 12.0-rc2 源码的 advapi32.spec、cryptsp.spec 将 SystemFunction033 定义为 stub；advapi32 SystemFunction032 转发 cryptsp.SystemFunction032，RC4 实现在 cryptsp/arc4.c。Windows 分支始终调用原 033，不依赖 032 与 033 是否同址。

### 接口与数据

声明归 crypto.h，实现归 crypto.c，api_exports.c 分别在 advapi32.dll 与 cryptsp.dll 的实际 SystemFunction033 直接导出处绑定；转发及同址别名由原导出机制处理。没有 crypto_init、SDK 自造签名或 Python 接口。

```c
typedef struct crypto_ustring {
    DWORD length;
    DWORD maximum_length;
    BYTE *buffer;
} crypto_ustring_t;
/* 当前承载线程、样本环境及真实调用帧、无项目锁、非 VEH。
 * b、data、key 及其缓冲仅本次借用，无所有权转移；原位写入由真实系统函数完成。
 * 返回真实 NTSTATUS；系统调用导致的输出、部分写入和异常保持原行为。 */
NTSTATUS crypto_system_function033(const api_binding_t *b, crypto_ustring_t *data,
                                  const crypto_ustring_t *key);
```

USTRING 的 length 与 maximum_length 是 DWORD，buffer 使用本次承载 ABI 的指针。它不是 UNICODE_STRING，不使用 USHORT 字段或 UTF-16 解释。handler 不复制待加解密缓冲，不缓存调用结果，不建立额外执行模型。

### Wine 调用时序与错误值

唯一平台事实由 common 的 g_platform_wine 提供，见 [初始化](design/common.md#后端生命周期)。handler 不重复探测 Wine。

每次 Wine 调用由绑定的真实目标地址 b->target，调用 GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, ...) 取得 Windows 所有的所属模块，再调用 GetProcAddress(module, "SystemFunction032")。Windows 自行处理转发和依赖模块装载；模块借用不增加引用计数，因此不释放模块，不另行 LoadLibrary，也不缓存模块或函数副本。

模块和入口解析辅助操作在本次边界保存/恢复 LastError、TEB.LastStatusValue。GetModuleHandleExW 或 GetProcAddress 实际失败时，在发现处使用 [common 最小致命通道](design/common.md#致命终止) 写一次 operation 和实际错误值到已建立的 trace/runtime-fault.log，然后沿该通道终止，不调用缺失地址、不返回伪成功。

解析完成后以原 data/key 指针调用真实 032，原 NTSTATUS 和真实系统函数留下的错误值直接交调用方，不用解析前保存值覆盖。真实 032 返回失败或产生异常时保持系统行为，不转换为后端致命错误、不重放或重试调用；如果发生部分原位写入，保留实际内容。

### 完成、取消与日志

Windows 原生分支由原 033 决定结果。Wine 分支只在真实 032 返回后，以 call_log_result 记录入口名、复用 SystemFunction032 及其真实 NTSTATUS，独立于 g_log_calls。参数签名缺失时继续沿既有名称日志，不读取或泄露密钥/缓冲内容，不新增 sigdb 签名。

handler 自身没有跨调用资源和后台任务。公开停止、取消、关闭及真实原生调用在途行为沿 runtime 契约；未返回或被 Windows 展开的调用不生成完成结果，也不回滚系统已写入的内容。

## UI 自动确认

### 职责与适用范围

UI handler 默认自动确认标准提示框；真实原型入口由 api 登记，参数格式化继续归 dispatch/trace。Python 与执行接口不增加 UI 参数。MessageBoxA/W、MessageBoxExA/W、MessageBoxIndirectA/W、实际导出的 MessageBoxTimeoutA/W 生成按钮结果；DialogBoxParamA/W、DialogBoxIndirectParamA/W 保留真实窗口、消息循环和原 DLGPROC；TaskDialog 生成标准按钮输出，TaskDialogIndirect 保留真实通知和输出。DialogBox 等 SDK 宏经对应实际导出覆盖。文件、凭据及其它输入内容不由 UI handler 生成。

MessageBoxTimeout 的六参数原型依据本项目固定 Wine 12.0-rc2 user32/msgbox.c；只绑定实际存在的导出，不为缺失导出建立入口。MessageBox 的系统按钮与返回约定见 [MessageBoxW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-messageboxw)，TaskDialog 的按钮与输出见 [TaskDialog](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-taskdialog)。

### UI 接口

声明归 ui.h，实现归 ui.c。b 仅借用本次绑定。处理函数在本承载线程、样本环境和原调用帧执行，无项目锁、非 VEH；回调可以阻塞并继续回调 guest。参数、结构体和输出使用本次承载 ABI 的 SDK 类型，不另存 UC CPU 现场。

```c
int ui_message_box_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type);
int ui_message_box_ex_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language);
int ui_message_box_timeout_a(const api_binding_t *b, HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD language, DWORD timeout);
int ui_message_box_indirect_a(const api_binding_t *b, const MSGBOXPARAMSA *parameters);
INT_PTR ui_dialog_box_param_a(const api_binding_t *b, HINSTANCE instance, LPCSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
INT_PTR ui_dialog_box_indirect_param_a(const api_binding_t *b, HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
int ui_message_box_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type);
int ui_message_box_ex_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language);
int ui_message_box_timeout_w(const api_binding_t *b, HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD language, DWORD timeout);
int ui_message_box_indirect_w(const api_binding_t *b, const MSGBOXPARAMSW *parameters);
INT_PTR ui_dialog_box_param_w(const api_binding_t *b, HINSTANCE instance, LPCWSTR template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
INT_PTR ui_dialog_box_indirect_param_w(const api_binding_t *b, HINSTANCE instance, LPCDLGTEMPLATE template_name, HWND owner, DLGPROC procedure, LPARAM parameter);
HRESULT ui_task_dialog(const api_binding_t *b, HWND owner, HINSTANCE instance, PCWSTR title, PCWSTR instruction, PCWSTR content, TASKDIALOG_COMMON_BUTTON_FLAGS buttons, PCWSTR icon, int *button);
HRESULT ui_task_dialog_indirect(const api_binding_t *b, const TASKDIALOGCONFIG *config, int *button, int *radio, BOOL *verification);
```

### 按钮策略

| MessageBox 按钮类型 | 返回按钮 |
|---|---|
| MB_OK、MB_OKCANCEL | IDOK |
| MB_YESNO、MB_YESNOCANCEL | IDYES |
| MB_ABORTRETRYIGNORE | IDIGNORE |
| MB_CANCELTRYCONTINUE | IDCONTINUE |
| MB_RETRYCANCEL | IDRETRY |

按 MB_TYPEMASK 选择；图标、语言和默认焦点不改变确认策略。表外类型交原 API，保留其结果和失败行为。MessageBoxIndirect 从原 SDK 结构读取 dwStyle，不修改原结构。直接确认不创建窗口，不触发帮助按钮回调。

TaskDialog common buttons 按 OK、YES、RETRY、CLOSE、CANCEL、NO 顺序选择已提供按钮；未指定按钮时按 Windows 约定选择 OK，非空 button 写入按钮 ID，返回 S_OK；表外 flags 交原 API。DialogBox 优先选实际存在的 IDOK，否则以 [DM_GETDEFID](https://learn.microsoft.com/en-us/windows/win32/dlgbox/dm-getdefid) 取得实际默认按钮，不根据按钮文字猜测。TaskDialogIndirect 优先实际提供的 OK、YES、RETRY、CLOSE；无上述按钮时选择与 nDefaultButton 匹配的自定义按钮，否则选择第一个自定义按钮；无自定义按钮时再选实际提供的 CANCEL、NO，完全未指定按钮时按 Windows 约定选择 OK。没有可识别按钮时记录未自动确认并维持原 Windows 流程。

### DialogBox 调用与状态

原 API 创建窗口、发送初始化消息并运行原生模态循环，见 [DialogBoxParam](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-dialogboxparamw)。handler 仅替换 DLGPROC 为同原型包装；模板、父窗口和 dwInitParam 不变。包装将所有原消息、参数与返回值转交原回调。WM_INITDIALOG 的原回调返回后，向实际窗口 PostMessageW(WM_COMMAND, MAKEWPARAM(button, BN_CLICKED), button_hwnd)。Windows 继续分派确认消息，应用决定是否调用 [EndDialog](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-enddialog)，原 DialogBox 返回其实际结果；不把 DLGPROC 的消息处理返回值当作 DialogBox 结果。

本次栈上 ui_dialog_frame_t 由 handler 创建并拥有，包含借用的 binding、original_proc、本窗口 HWND、previous。原回调来自 API 参数，供包装调用；HWND 来自 Windows 的实际回调，供同一线程按窗口关联嵌套回调；previous 指向前一实际调用帧。线程私有顶指针只由 UI handler 压入/恢复，包装读取；不建立全局窗口表或同步锁。正常返回及 Windows 异常展开时，真实 C 帧的 finally 恢复前一顶指针，局部帧随栈释放。窗口的销毁、消息循环、线程退出和异常分派由 Windows 负责。

### TaskDialogIndirect 调用

handler 在当前调用帧复制 TASKDIALOGCONFIG，只改 pfCallback 和 lpCallbackData，原配置不变。当前栈上下文保存原回调、原引用数据、配置与绑定的借用；Windows 借 lpCallbackData 将它交给包装，原回调收到原始引用数据。所有通知和回调返回值原样转交。原回调完成 TDN_CREATED 后，以 [TDM_CLICK_BUTTON](https://learn.microsoft.com/en-us/windows/win32/controls/tdm-click-button) 投递选定按钮，lParam 为零。Windows 负责 TDN_BUTTON_CLICKED、实际关闭和按钮/单选项/复选框输出；原回调返回 S_FALSE 时按 [通知契约](https://learn.microsoft.com/en-us/windows/win32/controls/tdn-button-clicked) 保持窗口，不强制 EndDialog、不生成成功输出。上下文只在原 API 在途时有效，随真实调用正常返回或 Windows 展开释放。

### 完成、失败与停止

直接确认属于本模块策略完成，返回相应按钮或 TaskDialog 的 S_OK。真实 API 创建失败时，原失败结果和错误值直接交调用方；应用初始化中已结束窗口时，其真实返回结果仍由 Windows 决定。仅完成确认消息投递不代表对话框已经结束；没有可识别按钮、回调拒绝关闭或仍需输入时保持原调用在途。后端不自动补输入、不重试确认或绕过应用决定。公开停止和在途原生帧遵循 runtime 契约；Docker 部署中原生调用持续等待时，由现有容器任务时限结束整个任务。

内部按钮查询、消息投递等辅助操作在自身边界保存/恢复 LastError 与 TEB.LastStatusValue，不覆盖原 API 或原回调结果。PostMessageW 实际失败在发现处沿 common 最小致命通道记录 operation、实际 Win32 错误后终止；此时 guest 已执行、trace 初始化及本线程日志均已可用，诊断写到 trace/runtime-fault.log，随后走 [common 致命终止](design/common.md#致命终止)。不把投递失败记录成已确认。辅助操作不取得额外的线程或窗口资源。

### UI 日志

干预独立于 g_log_calls 和签名。直接确认用 call_log_result 一次记录 API 名、所选按钮及返回值。有原生回调的对话框在实际成功投递后 trace_log 记录确认请求；原 API 实际返回后 call_log_result 记录实际结果，避免普通结果重复。没有返回或被异常展开的调用不生成返回值；没有可识别按钮明确记录该原因。参数内容继续由 SDK 签名格式化，UI 不承担参数解析或另建文本日志通道。
