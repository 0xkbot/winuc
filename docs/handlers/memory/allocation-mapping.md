# 内存分配与映射

[模块入口](README.md)

## 分配

| 条件 | 原调用的保护实参 | 成功后 |
|---|---|---|
| type 不含 `MEM_COMMIT` 与 `MEM_RESERVE`（`MEM_RESET` 等） | 原请求 | 无提交 |
| 只含 `MEM_RESERVE` | 原请求 | 登记实际范围与原 X，不撤 X |
| 含 `MEM_COMMIT`，原保护不含 X | 原请求 | 登记实际范围，不改保护或 CFG |
| 含 `MEM_COMMIT`，原保护含 X | 原请求，包括 CFG 标志 | 成功后仅撤 X，再登记实际范围 |

登记 region 时，实际范围中尚未登记的页调用 `region_add(范围, memory_has_x(protect))`；已在 region 内的页（此前保留后提交）调用 `region_protect(范围, memory_has_x(protect))`，只更新当前 X。原调用失败时，将原返回值交给样本，不提交变更。

分配撤 X 时，在本次提交后经 [call_log_result](../../trace/format.md#干预行为记录) 打印原请求保护、撤 X 后的实际保护与返回值，例如 `VirtualAlloc 保护改写：请求=0x40，实际=0x4，返回=0x1c9c06d0000`；Nt 入口的返回值为 NTSTATUS。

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

## 释放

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

真实 `MEM_RELEASE` 成功时，同时移除被释放范围的[脚本 reservation 归属](../../region.md#脚本分配归属)，防止所属实例关闭时重复释放；decommit 保留该归属。Windows 原调用及其结果不变。

```c
/* 释放 */
BOOL memory_virtual_free(const api_binding_t *b, LPVOID address, SIZE_T size, DWORD type);
BOOL memory_virtual_free_ex(const api_binding_t *b, HANDLE process, LPVOID address, SIZE_T size, DWORD type);
NTSTATUS memory_nt_free_virtual_memory(const api_binding_t *b, HANDLE process, PVOID *address, PSIZE_T size,
                                       ULONG type);
```

## 映射

原调用使用原实参。MapViewOfFile、Ex、ExNuma 与 FromApp 入口以 `FILE_MAP_*` 访问权表达请求；MapViewOfFile3、3FromApp 与 Numa2 使用保护常量。原请求带 X 时，视图由 Windows 按 X 建立，完成 [CFG 有效调用目标](protection-query.md#cfg-有效调用目标)的第一步。

Win32 原调用返回非 NULL，或 Nt 原调用满足 `NT_SUCCESS`（含 `STATUS_IMAGE_NOT_AT_BASE` 等信息状态），且目标为本进程后，HOOK 取得实际视图范围：Nt 入口为系统回写的基址与视图大小；Win32 入口先查询返回地址所属的 AllocationBase，再从该基址经 `common_query_guest` 累加 AllocationBase 相同的连续区段（请求大小可为 0，表示整个 section）。

映像视图（首页 `MEM_IMAGE`）的范围取头部 SizeOfImage：本机 Windows 11 26300 x64 上，SEC_IMAGE 视图在 SizeOfImage 之后另有一页已提交、可执行的系统附加页（version.dll：SizeOfImage 0xB000，视图 RVA 0xB000 一页 `PAGE_EXECUTE_READ`），对它改保护返回 `STATUS_NOT_COMMITTED`（Win32 `ERROR_INVALID_ADDRESS`），各节页面改保护均成功；该页不属于映像内容，不登记、不撤 X。WoW64 x86 未见此页。

取得范围后，HOOK 调用 [memory_add_mapped](../../region.md#接口与块结构)：按系统页实际保护分段，带 X 的段以 `memory_protect_host` 撤 X 并登记为可执行，其余段登记为不可执行。SEC_IMAGE 视图与普通视图使用同一路径。

有段被撤 X 时，在提交后经 [call_log_result](../../trace/format.md#干预行为记录) 打印视图范围与返回值，例如 `MapViewOfFile 映射去 X：基址=0x2a0000，长度=0x3000，返回=0x2a0000`；Nt 入口的返回值为 NTSTATUS。样本经 LoadLibrary 等装载的模块由 Windows 原生映射，不经本 HOOK，按普通模块原生执行。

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

## 解除映射

目标为本进程时，HOOK 在调用前以与 Win32 release 相同的方式（先查询地址所属的 AllocationBase，再从该基址累加同属此分配的连续区段）取得视图范围，并保存在局部变量中；地址不在任何分配内时，范围为空。原调用成功后，HOOK 对该范围调用 `region_remove`。`MEM_PRESERVE_PLACEHOLDER` 使视图变回占位符时，也撤销对应 region。调用失败时不提交变更。

```c
/* 解除映射 */
BOOL memory_unmap_view_of_file(const api_binding_t *b, LPCVOID address);
BOOL memory_unmap_view_of_file_ex(const api_binding_t *b, PVOID address, ULONG flags);
BOOL memory_unmap_view_of_file2(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
NTSTATUS memory_nt_unmap_view_of_section(const api_binding_t *b, HANDLE process, PVOID address);
NTSTATUS memory_nt_unmap_view_of_section_ex(const api_binding_t *b, HANDLE process, PVOID address, ULONG flags);
```
