# Windows 线程环境、TLS 与对象身份

本文说明静态 TLS 的模板、索引、向量布局、模块更新与回收，以及动态 TLS、FLS 和线程句柄的系统语义。TLS 私有缓冲及 WoW64 转换在本页集中说明；通用跨架构执行流程见 [WoW64](wow64.md)。

模块标识、平台与版本边界见[Windows 机制总览](../windows.md#平台与版本依据)。本页保留对应系统模块观察和公开接口依据。

TEB32 与 TEB64 是同一真实线程的不同架构视图；静态 TLS 表项宽度、模块索引及访问方式按各自系统 ABI 解释。执行代码改变模式不会自动复制这些视图或把线程数据分成两个所有者；跨模式执行的具体影响见[天堂之门的影响与调用责任](wow64.md#天堂之门的影响与调用责任)。

## 静态 TLS 表与所有权

PE 静态 TLS 通过模块的 `AddressOfIndex` 位置取得 loader 分配的索引，再以该索引访问本线程的指针表，得到模块数据块。模板、索引地址和 callback 数组的 PE 字段语义见 [Microsoft PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)。这套表与 `TlsAlloc` 使用的动态 TLS 槽不同；Microsoft 公开的 [TEB 定义](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)分别列出动态槽及扩展槽，并注明内部布局可能变化。

N26 的 `LdrpAllocateTls` RVA `0x1ab50` 为各模块分配对齐数据块并复制模板，将表指针写入 TEB `+0x58`。`LdrpGetNewTlsVector` RVA `0x62d6c` 取得 `count * 8 + 0x10` 字节，在分配起点写入 32 位表项数，返回分配起点 `+0x10` 作为指针表。因而本版本原表的表项数位于 `root-0x10`。`LdrpFreeTls` RVA `0xca390` 从该位置取数量；每个非空表项的 `block-8` 保存实际分配地址，释放完数据块后再释放 `root-0x10`。这说明裸数组和别名表不能直接视为 Windows loader 拥有的 TLS vector，也不能通过重复表项把同一块转交 loader 多次释放。以上是该文件版本的布局观察，不定义其他架构和 Windows 版本的公开 ABI。

N23-64 的线程退出路径调用 RVA `0x7088c` 的 TLS 释放例程，`0x708dd` 取得 `root-0x10`，`0x708e6` 从中读取 32 位表项数。N23-32 对应例程 RVA `0x6ad7e` 从 TEB `+0x2c` 取得原表，`0x6adba` 取得 `root-8`，`0x6adbf` 从中读取 32 位表项数。另查看文件版本 `10.0.26100.9974` 的 x86 ntdll：`LdrShutdownThread` RVA `0x37c6c` 调用 RVA `0x6aafe` 的释放例程，`0x6ab3a` / `0x6ab3f` 同样取得 `root-8` 并读取数量。x86 的表项宽度为 4 字节，不能沿用 x64 的表前偏移和宽度。

Wine 12.0-rc2 固定提交 `ebef8a7e271b403529f7f757c1e3e9e699165ff9` 的 [ntdll loader.c](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c)以进程堆分配 `tls_module_count * sizeof(void *)` 的表，模块数增加时沿其装载流程扩展表；没有上述 N26 表前布局。该分配的实际字节数由 [HeapSize](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heapsize)按同一堆和原分配地址取得。该接口失败返回 `(SIZE_T)-1`，不提供 LastError。Wine 的分配方式不能用来推导 Windows 的内部布局。

### 模块索引与数据块的期限

一个真实线程的系统 TLS 表同时包含多个模块，模块索引决定访问哪一个数据块；共用指针表不等于共用模块数据。`AddressOfIndex` 指向系统写入 DWORD 索引的位置，代码以该索引取得本线程模块块，再加变量的固定偏移；PE32 与 PE32+ 的表项宽度分别为 4 和 8 字节。索引及寻址步骤见 [Microsoft PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。

Windows 11 OS build `22631.6199` 的 x64 和 WoW64 x86 系统路径中，后来正常加载其他静态 TLS DLL 会更换真实 TEB 的表根，但既有、未卸载模块的本线程数据块保持原地址和内容。固定 Wine 的 `alloc_tls_slot` 扩容同样复制既有表项，为本次新模块分配块。因而只借用某个存活模块块的自有指针数组，不必随其他模块装载而扩容；这种数组仍不是完整系统表，也不会由系统自动维护或释放。模块卸载、索引复用和线程退出的边界分别沿所属系统生命周期处理，不能把初始化时的系统表根永久当作当前根。

上述 Windows 11 两个位宽的正常线程退出路径按实际初始化顺序回退：后加载 DLL 的 TLS callback 及 DllMain 线程退出通知先于先加载 DLL 的对应通知。固定 Wine 的 `LdrShutdownThread` 倒序遍历初始化模块链，并在通知后释放线程 TLS。该顺序以实际模块关系为前提，不能推导任意通知来源都已结束；进程结束和强制线程终止的通知边界见 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)。

### 静态 TLS 更新与回收边界

本节 Windows 观察的平台为 Windows 11 23H2 OS build `22631.6199`，模块为[平台与版本依据](../windows.md#平台与版本依据)中的 N23-64 / N23-32。`LdrpHandleTlsData` 分别位于 RVA `0x4528` / `0x41940`，在真实模块 TLS 分配及索引复用时更新已存在的线程。它们取得独立的 `LdrpTlsLock`：分别位于 RVA `0x187ff8` / `0x12f490`，不是 PEB 的普通 loader lock。该平台存在 loader 工作线程，普通装载锁不构成全部 TLS 更新的同步边界。

| 系统动作 | N23 机器代码及匹配符号依据 |
|---|---|
| 分配堆 | `LdrpTlsHeap` 全局分别位于 RVA `0x187288` / `0x12ea04`；模块块按实际对齐保存原分配地址，不能交普通私有堆分配后让 loader 释放 |
| 更新线程 | `LdrpHandleTlsData` 在 RVA `0x487a` / `0x41bcc` 调用 `NtSetInformationProcess(ProcessTlsInformation)`，信息类为 `0x23`；输入、输出承载各条线程的实际替换结果 |
| 返回旧存储 | 未扩容时返回被替换模块块，扩容时返回旧向量；原 loader 调用帧继续按其分支释放块或延迟回收向量 |
| 线程最终回收 | `LdrpFreeTls` 分别位于 RVA `0x7088c` / `0x6ad7e`；从当前 TEB 取根，清除真实根，维护物理线程计数，释放当前块与向量并消费系统延迟存储 |

`ProcessTlsInformation` 是版本相关的私有更新边界，不是 Microsoft 承诺的公开缓冲 ABI。必须按实际模块区分替换模块块和替换向量的结果，不能把某个输出辅助字段统一解释为线程 ID，也不能用总体 NTSTATUS 代替逐条已经发生的更新。当前 TEB 才是系统更新的对象，另存的非当前根不会自动得到相同更新。具体缓冲见[私有布局](#windows-tls-私有缓冲与登记布局)。

上述固定 Wine 的 [`alloc_tls_slot`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L1323)在已持 `loader_section` 时枚举真实线程，扩展其当前向量并用新模板块替换对应槽，随后释放该槽旧块；中途失败可以发生在此前线程已经更新之后。旧向量留有延迟释放的 FIXME，不能据此声称 Wine 已完整释放所有旧向量。[`free_tls_slot`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L1416)只清空模块登记，不立即逐线程清除旧槽；下一次复用该 index 才替换旧块。[`LdrShutdownThread`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/loader.c#L3950)沿真实通知帧继续，最后释放当前 TEB 的 TLS。Windows 与 Wine 的回收方式分别按上述系统路径解释。

### Windows TLS 私有缓冲与登记布局

下列类型别名仅描述 N23-32 / N23-64 的实际系统字节布局，不是 WinUc 的接线接口；登记项、更新请求及 x64 向量头还与 N26 的机器代码相符。固定样本寻址只借用系统模块块，不消费这些私有请求、登记链或向量头。Microsoft 的 [TEB 文档](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)明确内部结构可能变化，不能由这些观察推导所有 Windows 10、Windows 11 版本均使用同一私有布局。

#### 进程 TLS 更新请求

N23-64 的 `LdrpHandleTlsData` 在 RVA `0x4862`–`0x487a` 按 `0x10 + count * 0x18` 提交请求；N23-32 在 RVA `0x41bc0`–`0x41bcc` 使用 `0x10 + count * 0x0c`。K23 的 `NtSetInformationProcess` 信息类 `0x23` 分支从 RVA `0x7789f2` 开始，按对应操作消费缓冲，不以传入数组顺序作为调用方指定的线程序号。

```c
/* 私有缓冲中的操作值；原输入和长度是否合法仍由真实系统调用处理。 */
typedef enum windows_tls_operation {
    WINDOWS_TLS_REPLACE_INDEX = 0,
    WINDOWS_TLS_REPLACE_VECTOR = 1,
} windows_tls_operation_t;

/* N23-32；每项 0x0c 字节。缓冲由原调用帧持有，原 loader 消费返回存储。 */
typedef struct windows_tls_thread32 {
    uint32_t flags;
    /* 同一地址槽：输入为新块或新向量，成功输出为被替换的旧存储。 */
    uint32_t data;
    /* VECTOR 成功分支写线程 ID，供原 loader 延迟回收使用；
     * INDEX 分支不提供相同的线程 ID 输出，不作通用线程关联键。 */
    uint32_t auxiliary;
} windows_tls_thread32_t;

/* N23-64 / N26；每项 0x18 字节。地址槽的输入输出语义与上面相同。 */
typedef struct windows_tls_thread64 {
    uint32_t flags;
    uint32_t alignment_padding; /* 实际外部 ABI 的填充。 */
    uint64_t data;
    uint64_t auxiliary;
} windows_tls_thread64_t;

/* thread[] 均从 +0x10 开始。INDEX 的末字段是 index；
 * VECTOR 的末字段是系统从旧向量复制的表项数，不是另一个 index。
 * 记录的地址宽度和被更新 TLS 表的表项宽度分别由实际系统边界决定。 */
typedef struct windows_tls_request32 {
    uint32_t flags;
    uint32_t operation;
    uint32_t thread_count;
    uint32_t index_or_previous_count;
    windows_tls_thread32_t thread[];
} windows_tls_request32_t;

typedef struct windows_tls_request64 {
    uint32_t flags;
    uint32_t operation;
    uint32_t thread_count;
    uint32_t index_or_previous_count;
    windows_tls_thread64_t thread[];
} windows_tls_request64_t;
```

K23 枚举实际进程线程，跳过不能参与更新的线程。INDEX 分支将本次新块写入目标当前向量的指定槽，再将旧块写回同一 `data`；VECTOR 分支先复制旧表项、安装新根，再输出旧根及线程 ID。该过程由机器代码 RVA `0x778c81`–`0x778f7f` 表示：`0x778e0a` 写出 VECTOR 的线程 ID，INDEX 的完成分支 `0x778f78`–`0x778f7f` 不写该字段。

记录的 `flags` bit 0 在开始写某条结果时置位，完成后转为 bit 1；K23 对应 RVA `0x778d89`–`0x778e1d` 及 `0x778ea5`–`0x778f7f`。N23 原 loader 在总体状态判定前按这些逐条结果处理旧存储；整体失败不等于此前没有替换。原调用方的旧块释放、向量延迟回收和系统线程计数沿各自原分支继续。

#### 模块登记、向量头与模块块

N23-64 的 `LdrpAllocateTlsEntry` RVA `0x4a44` 分配 `0x48` 字节：TLS directory 放在 `+0x10`，loader 项指针位于 `+0x38`，实际 index 位于 `+0x40`。N23-32 对应 RVA `0x3dc22` 分配 `0x28` 字节：三者分别位于 `+8`、`+0x20`、`+0x24`。N26 的 x64 登记例程 RVA `0x655e4` 使用同一布局。登记链及 index 的写入由系统 TLS 锁保护；该有效登记不同于线程表中尚未被复用的非空旧槽。

```c
/* 以下字段只借用系统模块与登记，不取得映像或登记项的释放责任。
 * directory.AddressOfIndex 是 index 的写入地址；末尾 index 才是数值。 */
typedef struct windows_tls_module32 {
    LIST_ENTRY32 links;
    IMAGE_TLS_DIRECTORY32 directory;
    uint32_t loader_entry;
    uint32_t index;
} windows_tls_module32_t;

typedef struct windows_tls_module64 {
    LIST_ENTRY64 links;
    IMAGE_TLS_DIRECTORY64 directory;
    uint64_t loader_entry;
    uint32_t index;
    uint32_t alignment_padding;
} windows_tls_module64_t;

/* entries 是写入真实 TEB 的根。其余头部字节保留给系统使用；
 * 系统延迟回收会复用头部。
 * 分配和释放使用实际 TLS heap 与 header 的分配起点。 */
typedef struct windows_tls_vector32 {
    uint32_t count;
    uint8_t system_storage[4];
    uint32_t entries[];
} windows_tls_vector32_t; /* entries 位于 +8。 */

typedef struct windows_tls_vector64 {
    uint32_t count;
    uint8_t system_storage[12];
    uint64_t entries[];
} windows_tls_vector64_t; /* entries 位于 +0x10。 */
```

N23 的 x86/x64 `LdrpGetNewTlsVector` 分别位于 RVA `0x3a386` / `0x5074`；它们建立上述头部并清零表项。模块块另有对齐后的用户地址与实际 allocation base：N23-32 在 `block-4` 保存实际分配地址，N23-64 / N26 在 `block-8` 保存。释放模块块时先取得该分配地址，不能将对齐后的 `block` 直接交堆释放。向量及块的分配、释放必须与同一实际 TLS heap 和对应外部布局配套。

#### WoW64 转换与部分结果

W23 的 `whNtSetInformationProcessTlsInformation` RVA `0x2a50` 将 x86 请求扩展为上述原生 64 位记录，在头部 `flags` 中置 bit 0。K23 在 RVA `0x778b2f`–`0x778b8a` 消费该位并选择 TEB32 及 4 字节 TLS 表项；因此 64 位系统请求缓冲不表示 x86 静态表已经改成 8 字节布局。

W23 在 RVA `0x2b38` 调用原生 `NtSetInformationProcess`，在 `0x2b47`–`0x2b49` 根据总体 NTSTATUS 跳过失败时的 x86 结果回写。只有总体成功才沿 `0x2b54`–`0x2b8f` 收窄并复制逐条输出。由此不能把 x86 输出未变解释为全部线程未更新，也不能通过重新执行原请求取得遗漏结果。

## 动态 TLS、FLS 与线程对象身份

### 动态 TLS 与 FLS 的系统存储

Microsoft 的 [TEB 声明](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)将 `TlsSlots[64]` 定义为内联值数组，将 `TlsExpansionSlots` 定义为另外的定位字段。[TlsSetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlssetvalue)和 [TlsGetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue)操作当前线程的对应槽；静态模块 TLS vector 与这两类动态槽分别处理。官方同时注明 TEB 结构可能随版本变化，并要求应用使用访问 API，因此不能仅由公开结构推导当前各平台的硬编码偏移。

[TlsAlloc](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsalloc)承诺新分配索引在各线程中的槽值为零；[TlsFree](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsfree)释放索引，不释放槽值指向的应用数据。B23-64 的 `TlsFree` RVA `0x77ac0` 在 PEB 锁保护下调用 `NtSetInformationThread` 的 `ThreadZeroTlsCell`（类 `0x0a`），再完成位图更新。固定 Wine 的 [`TlsFree`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/kernelbase/thread.c#L735)也持 PEB 锁执行清槽，但位图更新和系统调用的先后次序不同。系统清槽操作针对实际线程存储，不释放槽值所指的应用数据。

K23 的清槽实现按目标进程的实际 WoW64 视图选择存储：原生 x64 内联槽与扩展表定位分别取 TEB `+0x1480` / `+0x1780`，x86 WoW64 分别取 TEB32 `+0xe10` / `+0xf94`；对应写入和定位见 RVA `0x73459a`、`0x7345b9`、`0x734603`、`0x734629`。不能只由进入该系统服务时的当前 CS 或入口原型位数判断系统实际清理的 TEB 视图。N23-32 的 `RtlAcquirePebLock` RVA `0x44740` 读取 PEB32 `+0x1c` 的锁，N23-64 的对应入口 RVA `0x80150` 读取 PEB64 `+0x38` 的锁；同名函数及统一地址表示不合并这两个系统对象。实际清槽视图与相应 PEB 同步边界须沿本次调用链绑定。

FLS 的 [分配](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsalloc)、[写入](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flssetvalue)和 [读取](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsgetvalue)针对系统索引及当前 fiber 的槽值；没有 fiber 切换时使用当前线程的状态，见 [Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers)。[FLS callback](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pfls_callback_function)的触发包括 fiber 删除、线程退出和索引释放；[FlsFree](https://learn.microsoft.com/en-us/windows/win32/api/fibersapi/nf-fibersapi-flsfree)释放索引并按系统条件调用 callback，不替用户释放槽中地址所指的数据。这些公开接口不提供直接安装内部 FLS 根的接口或完整内部表布局。

### 线程句柄与对象身份

| 接口 | 官方访问权及用途 |
|---|---|
| [GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) | 线程句柄需 THREAD_GET_CONTEXT |
| [SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) | 线程句柄需 THREAD_SET_CONTEXT |
| [GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid) | 需 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION，不能由 Get/Set 权限推导具备 |
| [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) | 判断两个句柄是否指向同一内核对象，不要求特定对象访问权；这个公开 BOOL 接口的说明不定义私有 NT 接口的 NTSTATUS 分类 |
| [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) | 可将 GetCurrentThread 伪句柄转为真实线程句柄，副本指向同一对象；取得的真实句柄由使用者结束后关闭 |
