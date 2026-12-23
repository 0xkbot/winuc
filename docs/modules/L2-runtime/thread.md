# thread：唯一 Uc、线程身份与线程环境

所属：[runtime 模块](runtime.md)。实现归 `src/backend/runtime/thread.c`，公共声明与 runtime 内部共享声明统一归 `runtime.h`；文件私有声明随对应接口定义。

本篇定义 runtime 的线程接入、唯一 Uc 与身份索引、HOST 自有栈、GUEST 静态 TLS 寻址及线程退出回收的目标契约。HOST 后端块的基础定位和日志 IO 归 common；runtime 使用该定位访问自己的唯一 Uc、环境与身份字段，不建立另一套线程状态层。

## 用途

Windows 接管实例中，每个真实线程只有一个存活的 Uc，并与一对 HOST/GUEST 环境配对。身份句柄、唯一 Uc 槽和缓存登记节点属于同一条全局线程记录；环境、日志及仿真视图属于本线程 HOST 后端模块 TLS。取得和回收见[线程登记与回收](#线程登记与回收)，两端访问同一存储的关系见[后端 TLS 定位](#后端-tls-定位)。

环境字段的保存与安装归 [context](context.md#线程环境字段)；执行入口与宿主续行归 [execute](execute.md#执行入口与宿主续行)。

相关文档：[runtime](runtime.md)、[context](context.md)、[execute](execute.md)、[trace](../L1-common/trace.md#职责与输出)。

## 类型与接口

### 线程资源与身份公共声明

```c
/* 当前真实线程、VEH 外、无项目锁；同步取得资源，可等待系统分配或日志 IO。
 * 尚无配对时以 ORIGIN_GUEST 建立；资源关系见线程登记与回收图，实际失败沿 common。 */
void runtime_thread_open(void);
/* runtime.h：本位数 HOST 原生入口，由首次 NX 在独立 HOST 栈上进入。
 * 原地消费已保存的 NX 输入，取得或复用本线程唯一 Uc，进入原 UC 核心。
 * 没有公开调用方；执行意外返回按本模块既有致命边界处理，不返回到 GUEST 假帧。 */
void runtime_thread_entry(void);
```

```c
/* runtime.h 声明，runtime/thread.c 唯一进程期存储，初态为 0。
 * loader 仅在带静态 TLS 的主 EXE 装载成功、发布前，写入其真实 AddressOfIndex VA。
 * DLL/raw 或无映像构造不覆盖存活主 EXE 的事实，公开 Uc 关闭也不清除。
 * runtime_tls_prepare 读取该地址中的当前 Windows 索引；不改写索引，不取得映像引用。
 * 地址借用至该进程期映像结束，系统回收映像；无额外锁、分配或失败返回。 */
extern gaddr_t runtime_main_tls_index_address;
```

```c
/* 当前真实线程 HOST、无项目锁、非 VEH；每次 vm_start 前调用，按下文准备图建立视图。
 * 数组来自 common 私有堆，元素借用 Windows 模块块；不取得系统 TLS 锁或改真实根。
 * 保留 guest 显式根值；实际分配可阻塞，失败沿 common，不交付部分视图。 */
void runtime_tls_prepare(void);
```

```c
/* runtime.h；配对建立时发布，解除配对时摘链；Uc 关闭不删除记录。
 * 身份叶锁保护链和 Uc 槽；缓存字段按 cache 模块的叶锁契约访问。
 * 本线程经 TLS 块 record 指针取得，不保存第二份 Uc，也不为系统 TLS 更新保存地址。
 * Suspend/Resume 在身份锁外读写暂停现场；样本负责这些调用及目标生命周期的同步，
 * 身份锁不保护样本操作顺序，不跨原 Windows 调用或现场安装持有。 */
typedef struct runtime_thread_record {
    uint64_t identity_handle;    /* 自有真实当前线程句柄，独立于样本句柄。 */
    uc_engine * runtime_thread_uc;   /* 本真实线程唯一 Uc 的权威槽。 */
    struct runtime_thread_record * next; /* 身份叶锁保护，仅借用各线程记录。 */
    runtime_cache_registration_t cache;      /* 缓存登记节点；cache 叶锁保护，见 [cache](memory/cache.md#缓存事件与登记内部声明)。 */
} runtime_thread_record_t;
/* runtime.h：调用方在当前 HOST 或 GUEST 中按统一内部接口访问，且不得持项目锁或位于 VEH 中。
 * 线程 handler 用本接口定位目标记录及其中的唯一 Uc，并定位目标 context；Get/Set 在原调用成功后查询。
 * 本线程执行直接读 TLS 块 record->runtime_thread_uc，不查索引。
 * handle 是目标线程的完整句柄值，只在本次调用中借用。
 * 按线程对象身份查全局线程记录，返回记录的借用指针；未配对返回 NULL，记录的 Uc 槽仍可为空。
 * 可能等待身份叶锁，不等待目标线程完成执行；只定位，不读写目标 CPU；调用方可在本次上下文中按目标数据布局普通读写，不执行目标 Uc。
 * 身份叶锁只保护定位，返回后由样本维持同步及生命周期，不延长对象寿命。 */
runtime_thread_record_t * runtime_thread_find(uint64_t handle);
```

### TLS 视图与注销内部声明

```c
/* runtime.h；实例在 runtime_host_tls_t 内，仅本线程访问。 */
typedef struct runtime_tls_view {
    /* common 私有堆取得的固定样本数组，线程 detach 释放。
     * 长度为样本实际索引 n + 1，表项按 PE32 的 4 字节或 PE64 的 8 字节排列。
     * 槽 0 和槽 n 只借用同一个 Windows 样本数据块；其余项清零，不表示其他模块。 */
    void * allocation;
    /* 仿真 TEB 可见根，默认指向 allocation；guest 可显式改写，包括写入 0。
     * 自定义地址只借用，不转移所有权。 */
    gaddr_t root;
    /* 区分尚未建立默认视图与 guest 已显式写入根值，后续 prepare 不覆盖。 */
    bool root_written;
} runtime_tls_view_t;
```

```c
/* 本线程 HOST/GUEST、VEH 外、无项目锁；清空身份叶锁保护的唯一 Uc 槽。
 * 调用方须在释放 Uc 前完成注销和缓存摘除；返回后记录仍可借用，Uc 槽为 NULL。
 * 不运行 Uc、不操作 TB/TLB。 */
void runtime_thread_unregister(void);
```

### 线程自有 HOST 栈声明

分配基址保存在下文 `runtime_host_tls_t.runtime_thread_host_stack_allocation`。系统栈字段语义见[线程自有 HOST 栈](#线程自有-host-栈)，其取得和释放见[线程登记与回收](#线程登记与回收)。

### 线程身份索引

用途：将 Get/Set 调用方提供的真实线程句柄按对象身份关联到已登记线程的唯一 Uc。身份比较在当前真实调用帧直接使用 CompareObjectHandles；不按句柄数值相等判断，也不通过 GetThreadId 增加样本句柄的查询权限前提。

身份查询返回同一条线程记录，handler 从中取得唯一 Uc，并定位目标配对环境。Uc 中的 GUEST 逻辑 CPU 不等于目标真实线程执行 HOST 后端时的系统现场。Get/Set handler 直接读写前者；Suspend 原调用成功后，先采集已暂停目标的 HOST CONTEXT，保存到目标 context 的唯一 `host_context`，再安装 Uc 表示的 GUEST 现场及环境；Resume 从同一 context 槽恢复 HOST 现场及环境，再调用原入口。暂停现场包括实际恢复需要的整数、控制、段、浮点/XSTATE 和硬件调试寄存器，不受普通函数 ABI 非易失寄存器范围限制。栈边界、错误值及异常环境仍使用目标既有 context 字段，不在身份记录中再存一套环境，见[线程职责](handler/thread.md#线程职责)。

GetThreadContext 需要 THREAD_GET_CONTEXT，SetThreadContext 需要 THREAD_SET_CONTEXT，而 GetThreadId 需要 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION；因此前两者的合法输入不保证满足线程 ID 查询条件。本次绑定的原 Get/Set 先消费请求，权限或参数失败直接返回原错误；成功后 handler 才通过身份匹配定位 Uc，执行自定义 CPU 任务。身份匹配只用于关联，不取代原调用，也不增加权限预查。依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext)、[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext)、[GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid)。对象身份按 [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) 的 BOOL 结果消费。

```c
/* 全局线程记录的唯一身份链与叶锁，归 runtime/thread.c；runtime.h 声明 extern，
 * context_env_open/close 在同一叶锁内发布/摘除配对记录，thread 的关联与查询使用同一存储。
 * 身份叶锁内只定位/维护记录及 Uc 槽，不访问 guest 内容或分配释放资源。 */
runtime_thread_record_t * thread_record_head;
SRWLOCK thread_index_lock = SRWLOCK_INIT;

/* 本线程 HOST、VEH 外、无项目锁；配对记录已发布，uc 借用至 unregister。
 * 可等待身份叶锁。 */
void runtime_thread_register(uc_engine * uc);
/* 后端镜像 DllMain 的 DLL_THREAD_DETACH 转发入口，VEH 外、无项目锁。
 * 经 common_thread_tls() 取本线程块与记录；回收次序见线程登记与回收图。
 * 样本 TLS 载体后于后端装载，其线程通知先完成；公开 Uc 不转移所有权。
 * 其余 DllMain reason 沿 Unicorn 原处理。 */
void runtime_thread_detach(void);
```

配对建立时使用 [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) 将当前线程伪句柄转为自有真实句柄：源、目标均为本进程，不继承，使用 DUPLICATE_SAME_ACCESS。该句柄独立于样本句柄，解除配对后在身份叶锁之外关闭；Uc 注销不关闭它。

### 后端线程 TLS 统一布局

普通函数调用与 syscall 共用 [call 的 `call_state_t` 与 `call_pending_t`](api.md#待返回状态与接口)，由 `call_return` 在 HOST 观察实际返回并打印日志。syscall 只是实际 ABI 不同的特殊函数调用，不另建线程状态或返回消费者；这些日志记录不参与调用执行、恢复栈或选择续行。Windows 的真实调用关系留在 GUEST 原调用流程中。

`runtime_host_tls_t` 是项目自有的后端每线程元数据结构，实例 `runtime_host_tls_block` 位于 HOST 后端模块的静态 TLS 数据块中。它持有日志、线程记录指针、环境保存值、仿真视图及日志待返回记录；不是 Windows TLS 指针表，也不新增线程环境或执行实例。结构定义在 `runtime.h`，字段按承载 ABI 的内部布局声明。

HOST 直接访问该对象；GUEST 经 common_thread_tls() 借用本线程同一模块块，并按本构建原生布局访问。Windows 维护唯一系统模块块；身份、唯一 Uc 槽和缓存登记只在全局线程记录中持有，不保存另一位数 TLS 地址或系统更新使用的跨线程 TLS 地址。

```c
/* runtime.h；HOST 承载版本在 runtime/thread.c 唯一定义变量 runtime_host_tls_block。
 * thread_log_file 为首字段，trace 经 common_thread_tls 按 uint64_t 读取块首句柄；其余字段归各模块所有。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;                        /* trace 仅借用写入，资源期限见线程登记与回收图。 */
    runtime_thread_record_t * record;        /* 借用本线程全局记录。 */
    runtime_tls_view_t runtime_tls_view;             /* thread：静态 TLS 寻址视图 */
    gaddr_t runtime_thread_host_stack_allocation;    /* thread：线程自有 HOST 栈分配基址 */
    context_thread_env_t *context;                    /* context：唯一环境对象的低地址引用；完整 AMD64 SDK 布局归 context */
    call_state_t call;                               /* call：普通调用与 syscall 共用，仅 HOST 读写 */
} runtime_host_tls_t;

/* runtime/thread.c 的 HOST 承载版本唯一定义；与上述完整布局使用同源头。 */
extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

## 执行流程

### 进程初始化与线程存储

进程级资源沿 loader 原 `InitOnce` 初始化。首次公开 Uc 构造的 `context_init`，以及后续公开构造的 `runtime_init`，在实际需要 HOST/GUEST 交接前按需取得本线程环境及 HOST/GUEST 两个 SDK 槽。DLL_PROCESS_ATTACH 不增加工作，DLL_THREAD_ATTACH 不准备线程环境。

未接入线程首次触发我方受管 NX 时，先完成 NX 归属认领，再在原 SDK 来源的借用期内调用 `context_env_prepare`，取得环境和两槽并立即保存实际来源有效组。prepare 以 TLS 中实际环境引用复用已有存储；不增加全局初始化标记或线程 ready 状态。VEH 仅取得这份环境和系统存储，失败沿 context 原取得方致命边界处理；线程身份配对、自有 HOST 栈、日志及 Uc 建立继续在原 VEH 外流程进行。

线程退出只清理实际配对的本线程资源。未接入线程直接返回 Windows 通知流程；已配对线程先结束消费者，再沿原 detach 释放其拥有资源。

### 首次线程接入与资源回收

公开构造在实际交接前按需准备环境及 HOST/GUEST 系统槽。未接入线程首次 NX 完成归属认领后，在原 SDK 来源的借用期内调用同一 prepare 取得环境及两槽，将系统来源有效组保存到 GUEST 槽；VEH 外才配对、取得原有 HOST 栈和建立唯一 Uc。HOST 入口直接导入该槽，不构造 CPU 中转副本。

首次接入发生在本真实线程尚无 Uc 时的受管 NX。后端模块已由 Windows 装载，当前 TEB 的系统 TLS 原表和模块索引可以定位模块块；`common_host_tls_slot == 0` 仅表示尚未配对。依据见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。

```mermaid
flowchart TD
    NX["GUEST：首次 NX 已完成我方归属认领"] --> STORAGE["VEH 来源借用期：本线程缺少环境时调用同一 prepare<br/>取得唯一环境及 HOST/GUEST 两槽"]
    STORAGE --> VEH["VEH：保存 SDK 来源至 GUEST 系统槽、记录有效组与 XSTATE 范围<br/>随后改写系统恢复落点"]
    VEH --> LAND["VEH 外 landing"]
    LAND --> HAS{"记录中已有 Uc？"}
    HAS -->|无| OPEN["runtime_thread_open<br/>尚无配对时先建立 GUEST 来源配对<br/>再取得所需 HOST 栈；日志在 HOST 入口取得"]
    OPEN --> SWITCH["context_transfer 安装独立 HOST 栈及环境"]
    SWITCH --> NEW["HOST runtime_thread_entry<br/>建立唯一 Uc，按来源有效组合入 NX 输入"]
    NEW --> REG["runtime_thread_register：关联到已有记录"]
    HAS -->|有| FRAME{"仍有实际 HOST 续行？"}
    FRAME -->|有| RESTORE["context_transfer 恢复该 HOST 帧"]
    FRAME -->|无| CALL["复用线程资源，建立本次真实 HOST 调用帧"]
    REG --> CORE["HOST：uc_emu_start_internal → runtime_execute"]
    RESTORE --> CORE
    CALL --> CORE
    CORE -->|无公开调用方且执行意外返回| FATAL["runtime-fault.log 记录实际 uc_err 与原因，终止"]
```

NX 输入仅含 Windows 来源有效组，缺席组按 [CONTEXT 转换规则](context.md#系统布局与复制)处理。系统异常指针的借用止于 VEH 返回，landing 消费保存值；VEH 仅在本线程实际缺槽时执行同一 prepare；不建立身份记录、持锁或运行 Uc，约束见 [VEH](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)。

### 线程资源取得接口

线程资源由 `runtime_thread_open` 在当前真实线程取得；完整取得、持有和回收关系见下一节图。日志 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，环境保存范围归 [context](context.md#线程环境字段)。

### 线程自有 HOST 栈

`RtlCreateUserStack` 返回的 StackBase、StackLimit、StackAllocationBase 用于形成 HOST 初始环境，最后一项对应 DeallocationStack。WoW64 首次 AMD64 NX 的 landing 直接运行本文件的 AMD64 `runtime_thread_open`，在原 GUEST 栈调用原生 `RtlCreateUserStack`，`ZeroBits=1` 将取得的真实 HOST 栈限定在低 31 位；commit/reserve 按原 x86 默认来源从 TEB32 的 PEB32 主映像 PE32 头读取后传入，避免原生入口用 AMD64 可选头解释 PE32 字段。reserve、commit、guard 和释放继续由原系统入口维护，不借用系统转换工作栈。取得后将同一 allocation 写入 PE32 TLS。当前代码仍把该低栈界限同时交付 HOST TEB32/TEB64，并通过统一 AMD64 现场恢复 x86 入口；这部分须按 [context 的原生接口边界](context.md#现场安装与续行原语)修正，不要求 Wine 为它改变系统工作帧。原 `context_env_open` 使用共享分配建立唯一 PE32 record，发布后由 context 建立原 `runtime_thread_entry` 的 HOST 执行环境。C32 日志工作在 HOST 入口补齐，不在高 GUEST 栈进行反向 ABI 调用。后续栈增长及即时 StackLimit 交 Windows；资源释放使用实际 allocation base，环境保存值按 [context](context.md#线程环境字段)维护。

目标 TEB 安装到系统完成 CPU/SP 安装之间，只执行现场恢复必需的 ABI 指令及系统 stub。安装实际返回时恢复来源环境，在发现处按 [common 致命终止](../L1-common/trace.md#致命终止)记录后端诊断并终止。

### 线程登记与回收

```mermaid
flowchart TD
    PUBLIC["HOST：公开构造<br/>context_init / runtime_init 按交接需要 prepare"] --> PAIRED{"common 定位槽已建立？"}
    PAIRED -->|否| HOSTPAIR["context_env_open(ORIGIN_HOST)"]
    PAIRED -->|是| PUBLICUC["runtime_init：建立公开 Uc"]
    HOSTPAIR --> PUBLICUC
    NATIVE["GUEST：首次认领 NX 在 SDK 借用期内 prepare 并保存<br/>随后进入 VEH 外 landing"] --> OPEN["runtime_thread_open<br/>context_env_open(ORIGIN_GUEST)<br/>RtlCreateUserStack 取得自有 HOST 栈"]
    OPEN --> FIRST["切入 HOST → runtime_thread_entry 建立线程 Uc"]
    HOSTPAIR --> PAIR["context 配对持有：身份句柄、线程记录<br/>TLS 借用记录指针；系统 TLS 根及模块块归 Windows"]
    OPEN --> PAIR
    PUBLICUC --> REGISTER["runtime_thread_register<br/>身份叶锁内写记录的唯一 Uc 槽"]
    FIRST --> REGISTER
    REGISTER --> LIVE["停止 / 返回 / callback / 继续：复用同一槽与配对"]
    LIVE --> CLOSE["Uc 关闭：先摘缓存登记，再清 Uc 槽<br/>释放 Uc 自有资源；配对与线程资源保留"]
    CLOSE --> REOPEN["本线程后续 Uc 复用记录"]
    REOPEN --> REGISTER
    OPEN --> THREAD["thread 的 TLS 持有 HOST 栈分配基址和日志句柄<br/>固定样本表按需建立；trace 只借用日志句柄"]
    PUBLIC --> THREAD
    DETACH["本线程 DLL_THREAD_DETACH → runtime_thread_detach"] --> PAIRED_EXIT{"本线程已配对？"}
    PAIRED_EXIT -->|否| SYSTEM
    PAIRED_EXIT -->|是| HASUC{"记录的 Uc 槽非空？"}
    HASUC -->|是| UNREG["先摘缓存登记，再清 Uc 槽，结束自有消费者"]
    HASUC -->|否| FREETHREAD
    UNREG --> WHICH{"Uc 由首次线程接入建立？"}
    WHICH -->|是| FREEUC["memory_script_close → uc_destroy<br/>释放线程自有 Uc"]
    WHICH -->|否| OWNER["公开 Uc 仍归其调用方关闭"]
    FREEUC --> FREETHREAD["释放 pending 的自有存储与数组<br/>样本通知结束后仅释放样本表 allocation<br/>释放自有 HOST 栈、关闭日志"]
    OWNER --> FREETHREAD
    FREETHREAD --> UNPAIR["context_env_close：身份叶锁内摘记录<br/>锁外释放 HOST/GUEST 系统存储及环境对象、关闭身份句柄、释放记录<br/>最后清 common 定位槽"]
    UNPAIR --> SYSTEM["Windows 继续通知及系统 TLS / 原 GUEST 栈回收"]
    PAIR -.持有至解除配对.-> UNPAIR
    THREAD -.持有至线程退出.-> FREETHREAD
```

线程记录整类通过 `common_shared_alloc/free` 取得归还，PE32 编译器交付唯一记录容量；native 首次配对在原 `context_env_open` 内调用原生 `NtDuplicateObject`，按四字节字段发布同一记录、链根及 TLS 引用，解除配对沿原关闭及释放边界处理。

身份叶锁为 `common_leaf_lock_t` 的单个四字节原子值；PE32 与 AMD64 对同一对象执行同宽 CAS acquire 与 release 存储，不将 PE32 SRWLOCK 交给 AMD64 系统锁接口。身份叶锁只保护记录链、身份字段和 Uc 槽；缓存字段使用 cache 叶锁。锁内不运行 Uc、不切域、不访问 guest 或调用分配 API，各类资源操作在锁外完成。跨线程查询仅借用记录，不延长目标寿命；样本负责 Get/Set、Suspend/Resume 及目标生命周期同步，具体时序见[线程控制](handler/thread.md#线程控制)。

配对、HOST 存储及线程资源取得的实际失败沿[失败边界](#失败边界)处理；样本句柄请求错误仍由原 Windows API 返回。系统终止和通知范围见 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)。

### 静态 TLS 寻址视图

用途是让受管主 EXE 的硬编码槽 0 和标准模块索引访问同一个系统样本数据块，同时保持 Python、后端及其他 DLL 的真实 TLS 行为。Windows 按模块索引维护各模块数据，依据见 [PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。runtime 不隔离所有模块，也不构造或同步第二套系统 TLS。

固定样本表只表示样本自身寻址，不镜像完整进程表。唯一存储是 `runtime_host_tls_t.runtime_tls_view`，完整声明见 [TLS 视图](#tls-视图与注销内部声明)。loader 成功登记样本载体后，交付 `runtime_main_tls_index_address`；runtime 直接读取该 VA 中的 DWORD 实际索引，按该索引建立固定样本表。

一个进程只服务一个样本，见 [后端生命周期](../L3-loader/init.md#后端生命周期)。带静态 TLS 的主 EXE 在各真实线程首次仿真前建立一次数组，之后内部无映像 Uc、同一样本的 raw 执行及真实 callback 继续使用它。独立 DLL、raw 或无静态 TLS 样本没有主 EXE 索引事实，直接使用系统原表。Uc 关闭和重建不改变进程样本身份。

```mermaid
flowchart LR
    EMU["样本仿真读取 TEB 静态 TLS 根"] --> REDIRECT["既有 TEB 字节改道"]
    REDIRECT --> VIEW["固定样本表，长度 n+1"]
    VIEW --> ZERO["槽 0"]
    VIEW --> INDEX["样本实际索引 n"]
    ZERO --> BLOCK["Windows 样本模块块"]
    INDEX --> BLOCK
    NATIVE["Python / 后端 / GUEST 原生 API / loader"] --> SYSTEM["真实 TEB → Windows 系统原表"]
    SYSTEM --> BLOCK
    SYSTEM --> HOST["宿主模块块"]
    SYSTEM --> DLL["共享 DLL 模块块"]
```

| 访问路径 | 寻址及边界 |
|---|---|
| 主 EXE 仿真自身静态 TLS | 样本表槽 0 和槽 n 均引用真实系统样本块，数组其余项清零，不表示其他模块 |
| 共享 DLL 的普通原生执行 | 使用真实 TEB 系统原表，不经过样本表；扩容、索引分配及模块块生命周期交 Windows |
| 独立 DLL/raw、无静态 TLS 样本 | 无主 EXE 别名；默认读取系统当前原表 |
| PE32 | TEB32 +0x2c，4 字节表项；切入 AMD64 不增加第二套样本表，TEB64 保留系统视图 |
| PE64 | TEB64 +0x58，8 字节表项 |
| 显式改写仿真 TLS 根 | 保留 guest 写入值，包括 0；不改真实 TEB，不接手自定义根的释放 |
| 公开 mem_read / mem_write | 按真实 VA 访问，不经仿真 TEB 改道；不返回另一份系统表镜像 |
| 原生槽 0 访问 | 本机制只提供仿真别名，不承诺改写未接管原生代码的槽 0 读取 |
| 明确不修改 | 样本指令、_tls_index、模板和初始化 guard/epoch；不复制数据块，不将样本表交系统释放 |

`runtime_tls_prepare` 保留在 `runtime_execute` 内每次 `vm_start` 前的原调用位置，实际资源只取得一次。表项宽度由既有样本 PE 布局决定，GUEST 根地址数值保留完整宽度，数组对象指针使用承载 ABI 宽度；不按当前 CS 增加位数状态，不使用 Windows 私有向量头或 HeapSize 获取容量。

```mermaid
flowchart TD
    EDGE["每次 vm_start 前，HOST、无项目锁、非 VEH"] --> PREP["runtime_tls_prepare"]
    PREP --> NEED{"主 EXE 索引已发布<br/>allocation 为空<br/>root_written 为 false？"}
    NEED -->|否，保留当前结果| VM["vm_start"]
    NEED -->|是| READ["读取 DWORD 索引 n<br/>真实 TEB 当前系统表的第 n 项"]
    READ --> FILL["common 分配 n+1 项清零数组<br/>槽 0 和槽 n 写同一样本块，设置默认 root"]
    FILL --> VM
    FILL -->|实际分配失败| FATAL["common：发现处写 runtime-fault.log 后终止"]
    LOAD["以后装载共享 DLL"] --> WINDOWS["Windows 更新真实系统表<br/>固定样本表不重建"]
    DETACH["线程 detach：样本通知及自有消费者结束"] --> FREE["仅释放 allocation<br/>系统原表、样本块及 guest 指针不释放"]
```

仿真 TEB 读写复用 [runtime_redirect_read/write](memory/uc_memory.md#uc-内存入口与页面视图)：`allocation` 非空或 `root_written` 为 true 时返回 `root`，否则返回真实 TEB 的当前字段。写入在当前可见值上按重叠字节合并，保存 `root` 并置 `root_written=true`；显式写入 0 同样有效。部分写入仍按对应 PE 的真实字段宽度处理，PE32 地址进入内部时零扩展。

数组及根值只由本线程使用，无额外锁；系统模板初始化和模块块管理归 Windows。后续 TLS 通知及 CRT 析构复用本线程 Uc，已有 Uc 关闭时按首次接入重新取得。样本通知先于后端 detach，依据见[系统模块期限](../../windows/thread.md#模块索引与数据块的期限)；进程退出与强制终止沿 Windows 原行为。

## 状态、所有权与期限

### 后端 TLS 定位

WoW64 AMD64 按实际 TEB64 的 WowTebOffset 找到 TEB32，读取 TEB32 的四字节 TLS 根、四字节模块表项以及 PE32 字段。TLS、record、call 和 Uc 仍保持 PE32 原布局与原所有者；所需字段位置由 PE32 编译器生成 `offsetof` 常量。TLS.context 唯一引用按 AMD64 编译器定义的环境，不能将其外层 TLS 或 record 强转为 AMD64 同名结构。静态样本表仍为四字节表项，仅供 TEB32 仿真寻址。


用途是让 HOST/GUEST 的执行、handler 和日志访问同一份后端线程元数据。这里的 HOST 指后端模块及权威存储归属：当前执行在 GUEST 或已进入 x64 时，仍借用同一个模块块。TEB32/TEB64 则是系统架构视图，不能分别命名为 HOST TEB 与 GUEST TEB。Windows 系统表中的后端模块块只有一份，`common_host_tls_slot` 保存其内部 `runtime_host_tls_block` 的完整地址；它与样本模块块使用不同系统索引，不为两端分别建立模板块。样本寻址数组归[静态 TLS 寻址视图](#静态-tls-寻址视图)。

```mermaid
flowchart LR
    TEB["真实线程 TEB"] --> SYSTEM["Windows 系统 TLS 原表<br/>系统维护扩容、模块块及回收"]
    SYSTEM --> MODULE["唯一后端模块块"]
    MODULE --> SLOT["common_host_tls_slot<br/>配对写地址，解除配对最后清除；0 表示未配对"]
    SLOT --> STATE["runtime_host_tls_block<br/>本线程唯一后端元数据"]
    HOST["HOST：直接访问模块变量"] --> STATE
    GUEST["GUEST：common_thread_tls + 权威 C 布局偏移<br/>按本构建布局借用"] --> STATE
    STATE -->|record 指针借用| RECORD["全局线程记录<br/>唯一 Uc 槽及缓存节点"]
    STATE --> CALL["唯一 call_state<br/>仅 HOST 读写"]
    SYSTEM --> SAMPLE["独立样本模块块"]
    SYSTEM --> OTHER["其它 DLL 共享模块块"]
```

`common_host_tls_slot` 的声明归 [common](../L1-common/core.md#tls-定位声明)。定位使用当前 TEB 的真实 TLS vector 和后端模块索引；字段偏移来自权威 C 布局，不保存业务值副本。系统模块索引及数据块依据见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)，WoW64 关系见 [Windows 平台依据](../../windows/wow64.md#跨模式执行与-wow64)。

### 线程状态与交接接口

全局记录、线程 TLS 与 Uc 的持有关系见[线程登记与回收](#线程登记与回收)，完整字段见[线程资源与身份公共声明](#线程资源与身份公共声明)和[后端线程 TLS 统一布局](#后端线程-tls-统一布局)。HOST CPU 槽的内容有效期归 [context](context.md#host-现场的唯一存储)，缓存节点的并发访问归 [cache](memory/cache.md#跨实例变更与所有权)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_thread_open` 取得线程资源失败 | 在发现处沿 [common 致命终止](../L1-common/trace.md#致命终止)写诊断日志后终止；不返回部分资源 |
| 配对建立取得自有身份句柄失败 | 沿 common 后端诊断日志记录后终止，不发布部分配对 |
| HOST 唯一存储取得、系统采集或安装实际失败 | 在身份锁外沿 common 致命边界处理；不改为样本权限错误，也不增加恢复协议 |
| 解除配对关闭自有身份句柄失败 | 在身份叶锁之外沿 common 后端诊断日志记录后终止；不关闭样本句柄 |
| `runtime_tls_prepare` 自有表分配失败 | 发现处写 `runtime-fault.log` 后终止，不交付残缺视图（[含准备流程](#静态-tls-寻址视图)） |
| 首次线程接入取得自有 HOST 栈失败 | 沿 common 致命边界处理；原 Windows GUEST 栈归系统，不进入自有释放路径 |
| 无公开调用方的执行意外返回 | 向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
| 样本输入句柄无效等请求错误 | 交原 Windows Get/Set 消费，不作为后端自有资源失败 |
| 进程退出 / TerminateThread | 沿 Windows 原行为，不补线程扫描 |
