# 私有资源、错误值与完整地址访问

[common 目录](README.md) · [设计入口](../README.md)

## 资源与错误值

```mermaid
flowchart LR
    init[后端内部初始化] --> heap[HeapCreate 私有堆]
    heap --> record[登记线程记录和身份句柄]
    record --> log[本线程接入时取得线程日志]
    stack[首次建立线程根时取得 HOST 栈] --> root[创建内部 Uc 并将线程根登记到同一记录]
    root --> ended[后续登记发现线程句柄已 signaled]
    log --> ended
    record --> ended
    ended --> remove[从线程索引摘除记录并释放线程表锁]
    remove --> owned{已建立线程根？}
    owned -->|是| release[关闭内部 Uc 并释放 HOST 栈]
    release --> free[关闭已打开的日志和身份句柄，释放线程记录]
    owned -->|否| free
```

后端私有堆不与第三方分配器混用，取得资源的一方释放，跨接口转移所有权在声明处说明。线程资源与公开实例的寿命归 [runtime](../runtime/threads.md#线程登记与回收)，公开执行与分析暂停归 [runtime](../runtime/threads.md#执行边界)。

内部 Win32/NT 辅助操作在自身边界保存并恢复可能改变的 LastError 与 TEB.LastStatusValue，包括分配、内部权限操作、对象查询、时间读取、日志 IO 和 NX VEH 链首维护。[环境切换](../runtime/execution.md#环境切换) 按切出时的最新值成组保存、安装这两个值。具体 HOOK 直接承接原 API 返回后更新的值，不用保存的旧错误值覆盖真实结果。

WoW64 内嵌 AMD64 辅助实现直接在当前真实调用帧中保护两种 TEB 的四个错误字段，不切换环境，不回写栈字段，也不访问 Uc。四字段存储只借用本次调用；数据来源与当前原生 VEH 所用的真实 TEB32/TEB64 字段一致，平台布局范围见 [WoW64 原生适配](wow64.md#wow64-原生-amd64-适配契约)。

```c
typedef struct common_errors {
    DWORD last_error;
    NTSTATUS last_status;
    DWORD peer_last_error;
    NTSTATUS peer_last_status;
} common_errors_t;
/* 本次真实调用帧、无锁/分配；native编译同时保护对应TEB32的错误值。 */
common_errors_t common_errors_save(void) UC_ABI(common_errors_save);
void common_errors_restore(common_errors_t saved) UC_ABI(common_errors_restore);
/* 完整句柄原样交私有 NtCompareObjects，仅实际 NTSTATUS 为零时返回 true。 */
bool common_same_object64(uint64_t first, uint64_t second) UC_ABI(common_same_object64);
```

线程登记使用入口保存的错误值，见 [runtime](../runtime/threads.md#线程登记与回收)：[CreateFileW](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew) 的 CREATE_ALWAYS 在成功时也设置 LastError，不能采纳内部资源调用留下的值。

## 访存与参数

### 完整 guest 地址与原生 NT 辅助调用

guest 地址使用固定 64 位表示，宿主指针继续使用宿主类型。公共观察、必要拷贝、页面查询和脚本内存接口不通过 PE32 指针截断地址。WoW64 初始化第 1 步由 common 取得自进程读句柄，调用系统 `NtWow64ReadVirtualMemory64` 读取 PEB64、原生 ntdll 及其存根。

第 5 步的原生导出解析继续借用此入口，原生展开表登记且 `__C_specific_handler` 接通后由 common 关闭句柄。第 1 步读取失败时直接终止，第 5 步通过已开启的故障通道记录失败并终止。原生 ntdll 基址来自 Windows 进程环境，common 只保存该系统映像的实际基址，不登记另一套模块生命周期。

```c
/* common 初始化后只读借用；code64选择真实的本进程系统映像，未装载的架构返回0。 */
gaddr_t common_ntdll(bool code64);
/* 本承载线程，无项目锁；仅供后端自身整数/指针参数的原生NT辅助调用，不用于guest API分派。
 * arguments有17个64位槽；原生返回值保持64位。调用帧归当前调用方，WoW64扩展寄存器跨调用保留。 */
uint64_t common_native_call64(gaddr_t target, const uint64_t arguments[17]);
/* 返回 Windows 实际 NT 状态；查询输出采用 64 位系统布局。 */
NTSTATUS common_query_guest(gaddr_t address, MEMORY_BASIC_INFORMATION64 *info);
NTSTATUS common_allocate_guest(gaddr_t *address, uint64_t *size, ULONG type, ULONG protection);
NTSTATUS common_free_guest(gaddr_t *address, uint64_t *size, ULONG type);
NTSTATUS common_protect_guest(gaddr_t *address, uint64_t *size, ULONG protection, ULONG *previous);
typedef struct common_copy_fault {
    NTSTATUS status; /* 本次实际访存异常码。 */
    gaddr_t address; /* Windows异常记录中的实际故障地址。 */
} common_copy_fault_t;
/* 当前 HOST 调用帧、非 VEH、无项目锁；PE32 高地址由初始化第 5 步接通后使用。
 * 直接按给定地址和范围复制；true 表示完整复制，false 定义实际异常 fault。
 * 失败后不消费读取输出，实际写入保留。保护当前错误值。 */
bool common_copy_guest(gaddr_t destination, gaddr_t source, size_t size, common_copy_fault_t *fault);
#if !defined(_WIN64)
/* 第 5 步借用第 1 步系统读取入口解析导出，失败记录后终止。 */
void common_bootstrap_read(void *destination, gaddr_t source, size_t size);
/* 展开表及原生 SEH 接通后，由 common 关闭启动读取句柄。 */
void common_bootstrap_read_close(void);
#endif
void common_copy_from_guest_required(void *destination, gaddr_t source, size_t size);
/* 同样直接写入；失败在本次HOST调用方经memory_copy记录实际异常与故障地址并终止。 */
void common_copy_to_guest_required(gaddr_t destination, const void *source, size_t size);
```

查询、分配、释放、改权和复制接口在各自内部保护当前错误值，不取得项目锁，也不执行 guest 指令。`common_native_call64` 只完成本次 HOST 内部调用，错误值由使用它的具体辅助操作保护。普通参数访问与 guest 指令探测仍由所属路径处理；观察读取未取得完整内容时不消费输出，必要拷贝实际失败进入既有 `memory_copy` 致命边界。WoW64 的 x86 辅助调用与原生 AMD64 调用使用各自系统 ABI，64 位适配代码位于后端自身的 `.text`，不装载额外的 64 位 DLL，也不建立 RPC、会话或替代调度。

这些读写接口直接复制本进程内存。原生 x64 及 PE32 能直接表达的地址范围使用本 ABI 的独立字节复制帧；PE32 高地址范围通过 `common_native_call64` 进入自有 AMD64 函数，以完整指针复制。

复制路径在自己的真实调用帧中通过 Windows SEH 处理 AV、分页读失败及 guard 异常，将实际异常码与故障地址写入调用方本次栈上的 `fault` 后返回 false；其余异常交给 Windows 继续处理。PE32 普通路径保护 TEB32 的错误值，高地址辅助函数同时保护 TEB32/TEB64 的四个错误字段。这些接口不依赖活动 Uc 或 GUEST 执行帧。

复制接口按目标地址和长度访问，权限转换由相应调用方负责。脚本内存接口按[接管内存接口](../region.md#接管内存接口)在复制外围取得和归还本次权限；门帧、线程及内存 handler 的必要输出直接写入；实际保护阻止写入时，进入既有 `memory_copy` 致命边界。PE32 高地址的运行期复制使用第 5 步已登记的原生展开表。

Windows SEH 及展开表的依据见 [try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)和 [RtlAddFunctionTable](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

```mermaid
flowchart LR
    consumer{本次实际消费} -->|我方现场交接 / 门帧构造 / 已承担干预的收束| required[本进程必要内存拷贝]
    required -->|实际完成| action[交接或本次结果提交]
    required -->|实际失败或部分完成| fatal[内部最小致命路径]
    consumer -->|API 参数或名称日志| observe[观察读取]
    observe -->|完整读取| log[格式化已取得的值]
    observe -->|实际未取得| omit[不消费此次观察，原调用继续]
    consumer -->|原 API 普通参数 / 返回槽 / 输出访问| native[原 Windows 函数按 ABI 消费，保留返回或原生异常]
    consumer -->|仿真指令实际访存| emu[由 emu 执行；实际故障交 env 投递 Windows]
```

```c
/* 当前进程完整地址的唯一观察读取；普通指针按 (gaddr_t)(uintptr_t) 转入。
 * 不需要活动执行帧，非 VEH、无项目锁；不改保护或消费 guard，保护当前错误值。
 * true 时 destination 恰好是请求长度 size 的完整内容。
 * false 只表达本次实际观察读未完整完成；destination 不作为可用结果，
 * 调用方不得读取其任何字节，只能按本次观察未取得处理，走 omit 分支。 */
bool common_observe_read_guest(void *destination, gaddr_t source, size_t size) UC_ABI(common_observe_read_guest);
/* 本进程内的必要拷贝：仅用于现场交接、门帧及既定干预收束。
 * 不用于日志观察、原 API 的普通参数或 uc_mem_read / uc_mem_write。
 * 无分配/项目锁，非 VEH；通过独立字节复制帧直接复制，不查询页面、不改权。
 * 实际 AV、分页读失败或 guard 异常在局部 Windows SEH 过滤器中记录并终止。
 * source / destination 仅本次借用；不建立进程句柄、在途状态或完成量协议。 */
void common_copy_required(void *destination, const void *source, size_t size);
```

观察读取用于 [格式化参数日志](../trace/README.md)，包括指针指向的字符串和复杂结构体，以及 MEM HOOK 的本次必要输入观察；失败仅影响本次打印或本次观察，原调用继续，不改原 API 行为。

`common_observe_read_guest` 通过 `common_query_guest` 查询当前进程中覆盖请求范围的实际内存区间，保护当前错误值。在复制任何字节之前完成整段页状态判定；查询失败或遇到 `PAGE_GUARD`、`PAGE_NOACCESS`、未提交的区间时，整次不复制、不改写 `destination`，返回 false。

其余范围交 `common_copy_guest` 按完整地址实际复制，实际访存异常返回 false，调用方不消费输出。PE32 无法直接表达的范围由既有 AMD64 复制路径处理；宿主指针与 guest 地址不建立两套观察算法。观察读取不调用任何改权操作，也不为读取临时改变页保护。

不得以实际访问代替 guard 页状态判定：guard 是一次性状态，试访问已经将其消费，样本随后看不到本应属于自己的 guard 违例；这是改变样本行为，不是读取失败。

必要拷贝的宿主指针路径由 `common_copy_required` 直接复制；完整地址读取与写回均使用 `common_copy_guest`，失败记录实际访存异常及故障地址。其失败边界只服务后端已确定的现场交接、门帧构造及已承担干预的收束，不作为原 API 参数或输出的预检。原函数对普通参数、返回槽和输出指针的实际访问由真实 ABI 和 Windows 执行，其返回失败或原生异常不进入该致命分支。

仿真指令的实际读、写和取指故障，由 emu 作为同一次访问故障上报。emu 通过 [GUEST 探测](../runtime/memory.md#真实地址访存模型)取得 Windows 实际访问的结果；页状态查询失败的页也按此处理。env 按[异常交接的异常类别与字段](../exception.md#仿真指令故障向-windows-投递)在样本环境中向 Windows 投递；guard 与栈增长失败分别投递各自异常，不混为 AV，也不另报查询故障。

## 系统入口与对象身份

平台初始化仅取得实际需要的系统入口。内部终止、页查询、改权、故障文件写入和对象比较不经过 guest 安装的 API hook；guest 请求仍使用当前 Windows 入口及其真实行为。为内部必需动作保留的私有 NT 桩只含自身门及必要引用，不复制普通函数或整个模块。

```c
/* 初始化后、含 VEH；无分配/项目锁，返回实际系统调用状态。 */
NTSTATUS common_query_memory(const void *address,
                             MEMORY_BASIC_INFORMATION *info);
/* 通过 NtCompareObjects 判断实际对象；不额外要求 guest 的 QUERY 权限。
 * 比较不改变普通 API 后续系统操作及其结果。 */
bool common_same_object(HANDLE first, HANDLE second);
```

页查询与内部撤 X 直接使用当前进程伪句柄 `(HANDLE)-1`，不复制并保存自进程句柄。查询指定当前进程的依据见 [ZwQueryVirtualMemory](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/nf-ntifs-zwqueryvirtualmemory)。

必要拷贝的实际异常由 Windows [SEH](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement) 提供记录；只处理本次复制的实际访存异常，不安装额外 VEH，也不包围原 Windows 调用。

必要拷贝和完整地址复制使用不内联的 `copy_bytes` 字节复制帧，代码页比较保留实际 `memcmp` 调用。实际访存异常沿这些真实调用帧进入所属局部 SEH，不另建处理器或转移协议。各文件所需的编译选项及其 CMake 作用域见 [编译模式与关键选项](../guide/build.md#编译模式与关键选项)。
