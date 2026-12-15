# 内存保护与查询视图

[模块入口](README.md)

## 改权

调用前，HOOK 用 `region_lookup` 读取首页状态。如果首页在 region 内且 `host_x` 为 false，HOOK 会在本次调用栈上保存该块的 `current_x`，用于在成功后修正旧保护输出。

原 Windows 调用成功后，`memory_commit_protection` 再遍历本次实际生效范围，分别处理非 `host_x` 的已登记块、`host_x` 块和未登记的页。Win32 入口根据原请求对齐范围；NT 入口读取系统回写的基址和长度。

| 请求 | 原调用 | 成功后 |
|---|---|---|
| 含 X | 原请求（第一次调用） | region 内非 `host_x` 块以 `memory_host_protection(protect)` 撤 X，并 `region_protect(块, true)`；不在 region 内的页经 `memory_track_code`（`MEM_IMAGE` 页置 `host_x` 保留宿主 X，其余页撤 X 并登记）；`host_x` 块保留宿主 X，仍以 region_protect 更新当前逻辑 X |
| 不含 X | 原请求 | region 内的块 `region_protect(块, false)` |

旧保护输出取 Windows 回报的首页旧保护。首页属于 region 内非 `host_x` 块时，HOOK 将其修正为 `memory_guest_protection(旧保护, 调用前 current_x)`；否则保持原样。第一次调用失败时，HOOK 将原返回值交给样本，不提交变更，也不修正输出。

撤 X 或修正旧保护时，在本次提交后经 [call_log_result](../../trace/format.md#干预行为记录) 打印本次请求保护、最终宿主保护、样本可见旧保护与返回值，例如 `VirtualProtect 保护改写：请求=0x40，实际=0x04，可见旧保护=0x20，返回=1`；Nt 入口的返回值为 NTSTATUS。本次调用既未撤 X、也未修正旧保护输出时，不打印干预行，结果仍由参数日志的结果行记录。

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

## 基本查询

VirtualQuery(Ex) 返回非零，或 NtQueryVirtualMemory 以 `MemoryBasicInformation` 成功后，HOOK 对 `MEM_FREE` 输出保持原样。对于其余基本查询输出，HOOK 先保留本次 Windows 返回的原始 Protect / AllocationProtect，再从 BaseAddress 开始，在该原生区段内按系统页查询 region；遇到已登记块时直接推进至块末尾。每段都使用同一对原始保护值计算最终可见值，不能用已修正的首页输出计算后续段。

| 当前页归属 | 可见 Protect | 可见 AllocationProtect |
|---|---|---|
| region 内 | `memory_guest_protection(原始 Protect, current_x)` | `memory_guest_protection(memory_host_protection(原始 AllocationProtect), allocation_x)` |
| region 外 | 原始 Protect | 原始 AllocationProtect |

本次输出以首页的归属和可见保护值为准。遇到 region 归属或上述任一最终可见值不同的首个页时，HOOK 把 RegionSize 截断至该页起点。非页对齐的 region 边界推进至下一采样页，不作字节截断。AllocationProtect 按登记 X 收束我方撤 X 的查询视图，不改写非 X 原请求的系统结果。其它信息类原样返回，查询修正不打印干预行。

分区依据来自当前状态契约：`memory_add_mapped` 按映像各原生保护区段登记，因此相邻段的 `allocation_x` 可以不同；之后跨段 Protect 只统一 `current_x`、保留 `allocation_x`。当同一个原生查询输出覆盖这些段时，仅比较 `current_x` 无法保证最终 AllocationProtect 相同。

Wine 11.0 x64 / 新 WoW64 x86 的 `version.dll` SEC_IMAGE 视图中，头部与首个代码页的原始 Protect 分别为 `0x2` / `0x20`，原生 AllocationProtect 均为 `0x80`；对前 `0x2000` 字节请求 PAGE_READWRITE 后，原生首页查询合并为 `0x2000`，Protect 为 `0x8`。

按本模块登记的 `allocation_x` 还原后，两段可见 AllocationProtect 分别为 `0x8` / `0x80`，因此首页查询须在 `0x1000` 边界截断；当前 Protect 保留本次 Windows 返回值。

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

`memory_host_protection` 撤 X 时清除仅适用于可执行阶段的 `PAGE_TARGETS_INVALID` / `PAGE_TARGETS_NO_UPDATE` 位，保留其余修饰标志；`memory_guest_protection` 只按影子 X 还原查询视图，不用于提前升级非 X 请求。PAGE_* 基础保护互斥。

guest `EXECUTE` 映射为宿主 `PAGE_READONLY`：x64/x86 没有 execute-only 位，Windows 的 `PAGE_EXECUTE` 实际可读不可写；READONLY 既撤 X 供我方 NX 接管，又保持翻译器取指和原生读取可用。`PAGE_NOACCESS` 会让载体自身无法读取该页，不采用。此处只描述我方 NX 干预；样本自身设置的 guard、不可访问保护及其异常属于 Windows 行为，不因 region 存在或 X 为 true 就认领为我方 NX，也不为接管而改写或修补这些行为。

## 我方权限干预的收束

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

返回样本前，HOOK 已将实际效果提交给 region。当前逻辑 X 是我方 NX 归属判断的输入，实际是否消费异常按 [runtime 的完整归属条件](../../runtime/execution.md#nx-交接)执行，不能只凭 X 或 region 归属接管样本原生异常。

HOOK 在本次权限和输出提交后，用 [call_log_result](../../dispatch.md#干预结果标记) 打印我方保护实参改写或旧保护可见值修正的前后局部值及独立返回状态；普通系统模块的原始权限操作不作为我方改写。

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

普通模块沿[取指归属判定](../../region.md#取指归属判定)原生执行；解除映射由 Windows 按实际地址执行，不为后端自身所在的 Unicorn DLL 映像另设拒绝分支：样本对该映像发起解除映射属于样本自身行为，结果由 Windows 决定。

### CFG 有效调用目标

只有原请求为 X 时，后端先让 Windows 按原参数建立或更新执行权限及 CFG，再撤掉我方 X。非 X 请求保持原实参和原返回结果，不为未来可能执行提前建立有效目标。[Windows 保护常量](https://learn.microsoft.com/en-us/windows/win32/memory/memory-protection-constants)规定普通 VirtualProtect 转为 X 默认将目标设为有效，`PAGE_TARGETS_NO_UPDATE` 保留既有 CFG 信息；`PAGE_TARGETS_INVALID` 与 `PAGE_TARGETS_NO_UPDATE` 只适用于各自的可执行阶段。

| 入口 | 动作 |
|---|---|
| 分配（VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex)） | 原保护完整交 Windows；仅原请求含 X 且提交成功后撤 X。非 X 请求不额外改变保护或 CFG |
| 改保护（VirtualProtect(Ex) / NtProtectVirtualMemory） | 原请求完整交 Windows；原请求含 X 且需要接管时成功后撤 X，保留系统已建立的 CFG；旧保护取第一次调用输出并按既有规则修正 |
| 普通映射、脚本 map | 原请求含 X 时按原请求建立后撤 X；非 X 保持原请求 |

撤 X 使用不含执行阶段 CFG 高位的非 X 保护，不再次标记有效目标。原请求的 INVALID、NO_UPDATE 及显式有效目标由 Windows 决定；后端不保存或重建 CFG 位图。第一次真实调用失败按原结果返回；成功后的我方撤 X 失败沿 common 致命路径处理。两次调用之间的 X 窗口属于本次操作，跨线程访问由样本按 Windows 对象前提同步。

x64 CFG 宿主中的 Unicorn 执行循环使用不经 CRT 的跳转实现，机制见 [x64 跳转缓冲区](../../runtime/translation.md#x64-跳转缓冲区)。
