# thread：唯一 Uc、线程身份与线程环境

所属：[runtime 模块](runtime.md)。实现归 `src/backend/runtime/thread.c`，公共声明与 runtime 内部共享声明统一归 `thread.h`；文件私有声明随对应接口定义。

本篇定义 runtime 的线程接入、唯一 Uc 与身份索引、HOST 自有栈、GUEST 静态 TLS 寻址及线程退出回收的目标契约。HOST 后端块的基础定位和日志 IO 归 common；runtime 使用该定位访问自己的唯一 Uc、环境与身份字段，不建立另一套线程状态层。

## 用途

每个真实线程最多有一个存活的 Uc。线程配对时，context 建立身份记录并持有真实线程句柄。记录内的唯一 Uc 槽和缓存登记节点随实例登记、注销，记录本身保留到解除配对。环境、日志及仿真视图属于本线程 HOST 后端模块 TLS。取得和回收见[线程登记与回收](#线程登记与回收)，两端访问同一存储的关系见[后端 TLS 定位](#后端-tls-定位)。

环境字段的保存与安装归 [context](context.md#线程环境字段)；执行入口与宿主续行归 [execute](execute.md#执行入口与宿主续行)。

相关文档：[runtime](runtime.md)、[context](context.md)、[execute](execute.md)、[trace](../L1-common/trace.md#职责与输出)。

## 类型与接口

### 线程资源与身份公共声明

```c
/* 当前真实线程、VEH 外、无项目锁；同步取得资源，可等待系统分配或日志 IO。
 * 调用方交付实际环境归属。尚无配对时按 origin 建立，返回配对期间借用的本线程 TLS 块。
 * GUEST 来源尚无 Uc 时按需取得独立 HOST 栈；资源及失败边界见本篇。 */
runtime_host_tls_t * runtime_thread_open(context_env_origin_t origin);
/* thread.h：本位数 HOST 原生入口，由首次 NX 在独立 HOST 栈上进入。
 * 取得或复用本线程唯一 Uc，导入本次 x86 或 AMD64 NX 来源有效组，进入原 UC 核心。
 * 没有公开调用方；执行意外返回按本模块既有致命边界处理，不返回到 GUEST 假帧。 */
void runtime_thread_entry(void);
```

```c
/* thread.h 声明，runtime/thread.c 唯一进程期存储，初态为 0。
 * loader 仅在带静态 TLS 的主 EXE 装载成功、发布前，写入其真实 AddressOfIndex VA。
 * DLL/raw 或无映像构造不覆盖存活主 EXE 的事实，公开 Uc 关闭也不清除。
 * runtime_tls_prepare 读取该地址中的当前 Windows 索引；不改写索引，不取得映像引用。
 * 地址借用至该进程期映像结束，系统回收映像；无额外锁、分配或失败返回。 */
extern gaddr_t runtime_main_tls_index_address;
```

```c
/* 当前真实线程 HOST、无项目锁、非 VEH；每次进入 runtime_execute 时调用一次。
 * 数组来自 common 私有堆，元素借用 Windows 模块块；不取得系统 TLS 锁或改真实根。
 * 保留 guest 显式根值；实际分配可阻塞，失败沿 common，不交付部分视图。 */
void runtime_tls_prepare(void);
```

```c
/* 供全局身份链定位已配对线程及其 Uc。 */
typedef struct runtime_thread_record {
    HANDLE identity_handle; /* 配对拥有的真实线程句柄，摘链后在锁外关闭。 */
    BYTE * teb; /* 配对期间借用的承载 ABI TEB。 */
    uc_engine * uc; /* 唯一 Uc 槽，登记与清除受身份叶锁保护。 */
    struct runtime_thread_record * next; /* 身份叶锁内维护的下一条借用记录。 */
    runtime_cache_registration_t cache; /* 由缓存叶锁管理的登记节点。 */
} runtime_thread_record_t;
/* thread.h：调用方在当前 HOST 或 GUEST 中按统一内部接口访问，且不得持项目锁或位于 VEH 中。
 * 线程 handler 用本接口定位目标记录及其中的唯一 Uc，并定位目标 context；Get/Set 在原调用成功后查询。
 * 本线程执行直接读 TLS 块 record.uc。
 * handle 是目标线程的完整句柄值，只在本次调用中借用。
 * 按线程对象身份查全局身份链，返回内嵌记录的借用指针；未配对返回 NULL，已配对的 Uc 槽可为空。
 * 可能等待身份叶锁，不等待目标线程完成执行；只定位，不读写目标 CPU；调用方可在本次上下文中按目标数据布局普通读写，不执行目标 Uc。
 * 身份叶锁只保护定位，返回后由样本维持同步及生命周期，不延长对象寿命。 */
runtime_thread_record_t * runtime_thread_find(HANDLE handle);
```

### TLS 视图与注销内部声明

```c
/* GUEST 仿真读取静态 TLS 时使用的寻址视图。 */
typedef struct runtime_tls_view {
    void *allocation; /* 线程自有的固定数组，槽 0 与样本索引借用同一个系统块。 */
    gaddr_t root; /* 仿真 TEB 改道使用的 TLS 根值。 */
    bool root_written; /* 样本显式写过 root，包含写入零。 */
} runtime_tls_view_t;
```

```c
/* 本线程 HOST/GUEST、VEH 外、无项目锁；清空身份叶锁保护的唯一 Uc 槽。
 * 调用方须在释放 Uc 前完成注销和缓存摘除；返回后记录仍可借用，Uc 槽为 NULL。
 * 不运行 Uc、不操作 TB/TLB。 */
void runtime_thread_unregister(void);
```

### 线程自有 HOST 栈声明

分配基址保存在下文 `runtime_host_tls_t.host_stack_allocation`。系统栈字段语义见[线程自有 HOST 栈](#线程自有-host-栈)，其取得和释放见[线程登记与回收](#线程登记与回收)。

### 线程身份索引

用途：将 Get/Set 调用方提供的真实线程句柄按对象身份关联到已登记线程的唯一 Uc。身份比较在当前真实调用帧直接使用 CompareObjectHandles；不按句柄数值相等判断，也不通过 GetThreadId 增加样本句柄的查询权限前提。

身份查询返回目标 TLS 内嵌记录。handler 从中取得唯一 Uc，context 从成员地址定位所属 TLS 并借用该记录的 TEB 地址。Uc 中的 GUEST 逻辑 CPU 不等于目标真实线程执行 HOST 后端时的系统现场。Get/Set handler 直接读写前者；Suspend 原调用成功后，先采集已暂停目标的 HOST CONTEXT，保存到目标 context 的唯一 `host_context`，再安装 Uc 表示的 GUEST 现场及环境；Resume 从同一 context 槽恢复 HOST 现场及环境，再调用原入口。暂停现场包括实际恢复需要的整数、控制、段、浮点/XSTATE 和硬件调试寄存器，不受普通函数 ABI 非易失寄存器范围限制。栈边界、错误值及异常环境仍使用目标既有 context 字段，不在身份记录中再存一套环境，见[线程职责](handler/thread.md#线程职责)。

GetThreadContext 需要 THREAD_GET_CONTEXT，SetThreadContext 需要 THREAD_SET_CONTEXT，而 GetThreadId 需要 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION；因此前两者的合法输入不保证满足线程 ID 查询条件。本次绑定的原 Get/Set 先消费请求，权限或参数失败直接返回原错误；成功后 handler 才通过身份匹配定位 Uc，执行自定义 CPU 任务。身份匹配只用于关联，不取代原调用，也不增加权限预查。依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext)、[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext)、[GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid)。对象身份按 [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles) 的 BOOL 结果消费。

`CompareObjectHandles` 遇到不同对象时可更新调用方的 `LastErrorValue` 和 `LastStatusValue`。`runtime_thread_find` 在扫描前从当前承载 ABI 的真实 TEB 读取这两个值，扫描结束后写回原值，再交付匹配结果。PE32 的 AMD64 handler 经 x86 原型进入身份查询时，读写的是该次查询所在的 TEB32。

```c
/* 全局线程记录的唯一身份链与叶锁，归 runtime/thread.c。
 * 身份叶锁内定位/维护记录及 Uc 槽，并可为 RUN 等待复制已登记的线程句柄。 */
static runtime_thread_record_t * thread_record_head;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;

/* 本线程的配对建立帧交付真实身份句柄的所有权及借用的 TEB 地址，身份叶锁内发布记录。 */
void runtime_thread_identity_open(runtime_thread_record_t *record, HANDLE identity, BYTE *teb);
/* 本线程配对结束时先摘链，再在锁外关闭自有句柄，实际关闭失败沿 common。 */
void runtime_thread_identity_close(runtime_thread_record_t *record);

/* 后端镜像 DllMain 的 DLL_THREAD_DETACH 转发入口，VEH 外、无项目锁。
 * 经 common_thread_tls() 取本线程块与记录；回收次序见线程登记与回收图。
 * 样本 TLS 载体后于后端装载，其线程通知先完成；公开 Uc 不转移所有权。
 * 其余 DllMain reason 沿 Unicorn 原处理。 */
void runtime_thread_detach(void);
```

配对建立时使用 [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) 将当前线程伪句柄转为自有真实句柄：源、目标均为本进程，不继承，使用 DUPLICATE_SAME_ACCESS。context 将其交付 thread。Uc 注销时保留句柄，解除配对时由 thread 摘链并在释放身份叶锁后关闭。

### 后端线程 TLS 统一布局

普通函数调用与 syscall 共用 [call 的 `call_state_t` 与 `call_pending_t`](api.md#待返回状态与接口)，由 `call_return` 在 HOST 观察实际返回并打印日志。syscall 只是实际 ABI 不同的特殊函数调用，不另建线程状态或返回消费者；这些日志记录不参与调用执行、恢复栈或选择续行。Windows 的真实调用关系留在 GUEST 原调用流程中。

`runtime_host_tls_t` 是项目自有的后端每线程元数据结构，实例 `runtime_host_tls_block` 位于 HOST 后端模块的静态 TLS 数据块中。它持有日志、内嵌线程记录、环境保存值、仿真视图及日志待返回记录。结构定义在 `thread.h`，字段按承载 ABI 的内部布局声明。

两种构建的 `runtime_host_tls_block` 均在 `thread.c` 定义，每个真实线程在系统维护的后端静态 TLS 中有一份实例。HOST 直接访问该对象，GUEST 经 `common_thread_tls()` 借用同一对象。全局身份链借用 `record` 成员，其中的 Uc 槽也是本线程执行所用的槽。

PE32 的首次 AMD64 NX 由 VEH 写入同一 TLS 块中 `context` 持有的数值输入及有效组。生产、消费与有效期见 [NX 输入](context.md#nx-输入的保存与消费)。

```c
/* 后端在每个真实线程的静态 TLS 中持有的元数据。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file; /* 线程日志句柄，trace 按 uint64_t 借读块首。 */
    runtime_thread_record_t record; /* 配对期间由身份链借用。 */
    gaddr_t host_stack_allocation; /* 线程自有 HOST 栈的分配基址。 */
    context_thread_env_t context; /* 线程配对环境和待交接现场。 */
    call_state_t call; /* 普通调用和 syscall 共用，限本线程 HOST 访问。 */
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

## 执行流程

### GUEST 实例接入与初始化

公开构造和首次受管 NX 共用本线程的 Uc 接入和 GUEST CPU 初始化。创建逻辑 CPU 后，使用本线程配对记录中的 TEB 和进程段模板建立该 Uc 的初始段缓存及默认 GDT。公开构造在返回前为实例分配启动栈，并保留 Unicorn 延迟初始化，脚本可在首次 CPU 操作前设置型号。首次 NX 使用 Windows 原 GUEST 栈和调用帧，在切到 HOST 后取得实例并将系统交付的有效现场合入初值。 [初始段模板与线程绑定](context.md#初始段模板与线程绑定)

```c
typedef enum runtime_guest_start {
    RUNTIME_GUEST_START_DEFAULT, /* 使用公开实例的启动栈与 CPU 初态。 */
    RUNTIME_GUEST_START_NX,      /* 从 Windows 交付的 GUEST 现场继续。 */
} runtime_guest_start_t;

/* 本线程 HOST、VEH 外、无项目锁。公开构造先分配 GUEST 栈，再准备线程资源。
 * NX 路径已在 landing 准备配对及 HOST 栈。两条路径均设置接管标志并发布唯一 Uc。
 * 公开构造的 GUEST 栈分配实际失败时返回 UC_ERR_NOMEM。 */
uc_err runtime_thread_register(uc_engine *uc, runtime_guest_start_t start);
/* Unicorn 创建并 reset 逻辑 CPU 后调用，Uc 已接入本线程。
 * 安装 Windows CPU 初态和 SP；首次 NX 合入实际有效组，然后登记缓存。 */
void runtime_thread_init_guest(uc_engine *uc, runtime_guest_start_t start);
```

```mermaid
flowchart TD
    PUBLIC["公开构造：已有 Uc"] -->|DEFAULT，取得启动栈| ATTACH["runtime_thread_register：发布唯一 Uc"]
    NX["首次 NX：切入 HOST，取得本线程 Uc"] -->|新建 Uc，沿用原 GUEST 栈| ATTACH
    ATTACH -->|公开 Uc 首次需要 CPU| CORE["uc_init_engine：创建并 reset 逻辑 CPU"]
    ATTACH -->|NX 新 Uc| CORE
    NX -->|已有 Uc 尚未创建 CPU| CORE
    CORE --> GUEST["runtime_thread_init_guest：设置 Windows CPU 初态和 SP"]
    GUEST -->|NX 来源| IMPORT["合入 Windows 交付的现场有效组"]
    GUEST -->|公开实例| CACHE["登记缓存，结束初始化"]
    IMPORT --> CACHE
    NX -->|已有 Uc 且 CPU 已建立| REUSE["直接合入本次 NX 现场"]
    CACHE --> READY["调用方使用逻辑 CPU"]
    REUSE --> READY
```

### 首次线程接入与资源回收

首次接入发生在本线程的受管 NX 没有可恢复的 HOST 续行时。它可复用已有配对和 Uc，也可建立缺少的资源。PE32 的 x86 和 AMD64 VEH 从该真实线程的 TEB32 系统 TLS 原表及模块索引定位同一块。`common_host_tls_slot == 0` 表示尚未配对。系统已发布 PE32 模块 TLS 才有首次 AMD64 NX 输入的存储。依据见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)及[异常处理范围](exception.md#异常处理范围)。

```mermaid
flowchart TD
    NX["GUEST：真实线程进入受管地址"] --> VEH["按来源模式保存本次输入及有效组"]
    VEH --> LAND["系统在原 GUEST 栈上恢复到同位数 landing"]
    LAND --> FRAME{"有可恢复的 HOST 续行？"}
    FRAME -->|有| RESTORE["在同位数 HOST 落点恢复原调用帧"]
    FRAME -->|无| OPEN["取得或复用线程配对、HOST 栈和日志"]
    OPEN --> SWITCH["安装同位数 HOST 入口和独立 HOST 环境"]
    SWITCH --> ENTRY["runtime_thread_entry：取得或建立唯一 Uc"]
    ENTRY --> IMPORT["初始化逻辑 CPU 或复用已有 CPU<br/>导入来源有效组，结束本次输入期限"]
    IMPORT --> CORE["HOST：从原 GUEST PC 执行同一 Uc"]
    RESTORE --> CORE
    CORE -->|无公开调用方且执行意外返回| FATAL["runtime-fault.log 记录实际 uc_err 与原因，终止"]
```

首次 AMD64 NX 的系统恢复与 HOST 入口使用 AMD64 SDK 现场。AMD64 VEH 在系统记录借用期内把数值现场和有效组写入 PE32 模块 TLS。AMD64 GUEST 落点在 VEH 外经固定 ABI 取得线程资源。到达 AMD64 HOST 入口后，经同一 HOST 端内的 ABI 交接进入 PE32 的 `runtime_thread_entry`，直接向唯一 Uc 合入该输入。先前已关闭 Uc 的线程复用其配对，按需取得 HOST 栈，并将新实例登记至原记录。

NX 接入需要创建逻辑 CPU 时，直接以 NX 来源调用 `uc_init_engine`。已创建逻辑 CPU 的 Uc 只合入本次输入。两条路径均在导入完成后通过 `uc->get_pc(uc)` 取得本次起点。

NX 输入仅含 Windows 来源有效组，缺席组按 [CONTEXT 转换规则](context.md#系统布局与复制)处理。系统异常指针的借用止于 VEH 返回，landing 消费保存值；VEH 中不取得资源、持锁或运行 Uc，约束见 [VEH](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)。

### 线程资源取得接口

`runtime_thread_open(origin)` 统一建立或复用本线程配对和日志。公开构造由 `runtime_thread_register` 在实例 GUEST 栈分配成功后从 HOST 调用。首次受管 NX 的落点从 GUEST 调用，沿用 Windows 原 GUEST 栈，尚无 Uc 时按需取得独立 HOST 栈。实例自有 GUEST 栈随 [实例关闭](execute.md#实例关闭)释放，线程自有 HOST 栈随线程回收。日志 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，环境保存范围归 [context](context.md#线程环境字段)。

### 线程自有 HOST 栈

`RtlCreateUserStack` 返回的 StackBase、StackLimit、StackAllocationBase 用于形成 HOST 初始环境，最后一项对应 DeallocationStack。后续栈增长及即时 StackLimit 交 Windows；资源释放使用实际 allocation base，环境保存值按 [context](context.md#线程环境字段)维护。

PE32 首次 AMD64 接入使用同一真实 HOST 栈。AMD64 HOST 入口用实际 ABI 对齐栈并保留 shadow space；进入 PE32 `runtime_thread_entry` 时在同一栈上排列 x86 调用帧。新建线程先取得该栈，已有线程复用其 HOST 栈。栈分配和回收仍归 thread。见 [NX 落点](context.md#nx-落点)。

目标 TEB 安装到系统完成 CPU/SP 安装之间，只执行现场恢复必需的 ABI 指令及系统 stub。安装实际返回时恢复来源环境，在发现处按 [common 致命终止](../L1-common/trace.md#致命终止)记录后端诊断并终止。

### 线程登记与回收

后端收到 `DLL_THREAD_ATTACH` 时不建立配对或 Uc。系统提供静态 TLS 块后，后端用定位槽和记录中的 Uc 槽分别判断线程是否已配对、是否已登记实例。

| 本线程状态 | 实际持有的资源 | 后续动作 |
|---|---|---|
| `common_host_tls_slot` 为空 | 系统维护静态 TLS 块，记录尚未登记 | 首次接入由 context 建立配对。未接入就退出时无配对资源可释放 |
| 已配对，`record->uc` 为空 | 记录、身份句柄、环境及该线程已取得的资源 | 公开构造或两种模式的首次受管 NX 接入在原记录登记新实例 |
| 已配对，Uc 槽有值 | 记录借用当前实例，缓存使用该记录的登记节点 | 停止、返回和继续沿用该 Uc。关闭按[实例关闭](execute.md#实例关闭)撤销登记 |

```mermaid
flowchart TD
    PUBLIC["HOST：公开构造，runtime_thread_register 取得 Uc 自有 GUEST 栈"] -->|ORIGIN_HOST| OPEN
    NATIVE["GUEST：首次受管 NX，沿用 Windows 原 GUEST 栈"] -->|ORIGIN_GUEST| OPEN
    OPEN["runtime_thread_open<br/>按来源建立或复用配对，GUEST 接入按需取得 HOST 栈<br/>取得或复用线程日志"]
    OPEN -->|公开构造| PUBLICUC["填入 GUEST 栈边界"]
    OPEN -->|首次受管 NX| FIRST["切入 HOST → runtime_thread_entry 取得唯一 Uc"]
    OPEN --> PAIR
    PAIR["配对持有身份句柄和唯一 HOST 现场存储<br/>身份链借用静态 TLS 内嵌记录"]
    PUBLICUC --> REGISTER["runtime_thread_register<br/>设置 Windows 接管标志，身份叶锁内发布 Uc"]
    FIRST -->|新建 Uc| REGISTER
    FIRST -->|复用 Uc| IMPORT["导入 NX 现场"]
    REGISTER -->|首次受管 NX| IMPORT
    REGISTER -->|公开构造| LIVE["停止 / 返回 / callback / 继续：复用同一槽与配对"]
    IMPORT --> LIVE
    LIVE -->|公开 Uc，所属线程退出前关闭| CLOSE["先摘缓存登记，再清 Uc 槽<br/>释放 Uc 自有资源；配对与线程资源保留"]
    CLOSE -->|再次公开构造，复用记录| PUBLIC
    OPEN --> THREAD["线程 TLS 持有日志句柄和按需取得的 HOST 栈分配基址<br/>固定样本表按需建立；trace 只借用日志句柄"]
    DETACH["本线程 DLL_THREAD_DETACH → runtime_thread_detach"] --> HASPAIR{"本线程已配对？"}
    HASPAIR -->|否| SYSTEM
    HASPAIR -->|是| HASUC{"记录的 Uc 槽非空？"}
    HASUC -->|是| UNREG["先摘缓存登记，再清 Uc 槽，结束自有消费者"]
    HASUC -->|否| FREETHREAD
    UNREG --> WHICH{"Uc 由首次线程接入建立？"}
    WHICH -->|是| FREEUC["memory_script_close → uc_destroy<br/>释放线程自有 Uc"]
    WHICH -->|否| OWNER["公开 Uc 未按约定关闭<br/>detach 不代为销毁或移交实例"]
    FREEUC --> FREETHREAD["call_close 释放待返回记录<br/>样本通知结束后仅释放样本表 allocation<br/>释放自有 HOST 栈、关闭日志"]
    OWNER --> FREETHREAD
    FREETHREAD --> UNPAIR["context_env_close：thread 摘链并在锁外关闭身份句柄<br/>context 释放 HOST 存储后清空 common_host_tls_slot"]
    UNPAIR --> SYSTEM["Windows 继续通知及系统 TLS / 原 GUEST 栈回收"]
    PAIR -.持有至解除配对.-> UNPAIR
    THREAD -.持有至线程退出.-> FREETHREAD
```

已配对线程退出时，无论 Uc 槽是否有值，都在结束实例消费者后调用 [`call_close(&tls->call)`](api.md#调用记录释放)。该接口只回收调用记录。线程日志句柄由 `runtime_thread_detach` 关闭，之后才由 context [解除配对](context.md#配对环境建立与回收)。

身份叶锁只保护记录链、身份字段和 Uc 槽；缓存字段使用 cache 叶锁。锁内不运行 Uc、不切域、不访问 guest、不等待线程退出。RUN 等待持锁复制链上受保护的身份句柄，随后在锁外等待和关闭副本。线程控制查询仅借用记录，不延长目标寿命；样本负责 Get/Set、Suspend/Resume 及目标生命周期同步，具体时序见[线程控制](handler/thread.md#线程控制)。

配对、HOST 存储及线程资源取得的实际失败沿[失败边界](#失败边界)处理；样本句柄请求错误仍由原 Windows API 返回。系统终止和通知范围见 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)。

### 运行结束时等待工作线程

`loader_run` 在目标正常完成后调用以下接口。目标执行时间单位为纳秒，等待与目标共用以微秒计的预算。工作线程全部结束时返回 `true`，预算到期时仍有活动线程则返回 `false`。

```c
bool runtime_thread_wait(uint64_t timeout_us, uint64_t target_ns);
```

RUN 正常完成后，当前 HOST 从身份链选择其它仍登记内部 Uc 的线程。内部 Uc 由首次受管 NX 建立，其实例没有由公开构造分配的 GUEST 栈。判断使用已有 Uc 槽及栈的所有权，线程来历以受管接入为准。脚本启动且按同一路径接入的线程也在范围内。尚未执行受管代码的挂起线程和全程原生执行的线程没有该登记。

```mermaid
flowchart LR
    RUN["loader_run 正常完成"] --> FIND["身份锁内定位其它内部 Uc<br/>复制本次等待的身份句柄"]
    FIND -->|链上没有候选| DONE["等待完成"]
    FIND -->|取得句柄| WAIT["锁外等待 Windows 线程对象并关闭副本"]
    WAIT -->|线程发出信号| FIND
    WAIT -->|预算用尽| TIMEOUT["RUN 返回超时"]
```

Windows 线程对象发出信号后继续查找，等待期间已登记的新线程也参与。各次等待共用 RUN 的剩余预算，预算耗尽时直接观察候选线程对象的信号。复制和等待的实际失败沿 common 致命边界。线程沿系统流程调度和退出，线程退出前的 Uc 清理及摘链由原 detach 路径完成。等待者只持有临时可等待句柄。依据 [WaitForSingleObject](https://learn.microsoft.com/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject) 与 [线程退出信号](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitthread)。

### 静态 TLS 寻址视图

用途是让受管主 EXE 的硬编码槽 0 和标准模块索引访问同一个系统样本数据块，同时保持 Python、后端及其他 DLL 的真实 TLS 行为。Windows 按模块索引维护各模块数据，依据见 [PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。runtime 不隔离所有模块，也不构造或同步第二套系统 TLS。

固定样本表只表示样本自身寻址。唯一视图为同一线程后端 TLS 内的 `runtime_host_tls_t.context.guest_tls`，由 thread 在配对期间管理数组期限。完整声明见 [TLS 视图](#tls-视图与注销内部声明)。loader 成功登记样本载体后，交付 `runtime_main_tls_index_address`；runtime 直接读取该 VA 中的 DWORD 实际索引，按该索引建立固定样本表。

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
| PE32 | TEB32 +0x2c，4 字节表项。同一 Uc 的 AMD64 指令显式访问 TEB32 的该字段时使用同一张表。见 [WoW64 线程环境](context.md#wow64-线程环境) |
| PE64 | TEB64 +0x58，8 字节表项 |
| 显式改写仿真 TLS 根 | 保留 guest 写入值，包括 0；不改真实 TEB，不接手自定义根的释放 |
| 公开 mem_read / mem_write | 按真实 VA 访问，不经仿真 TEB 改道；不返回另一份系统表镜像 |
| 原生槽 0 访问 | 本机制只提供仿真别名，不承诺改写未接管原生代码的槽 0 读取 |
| 明确不修改 | 样本指令、_tls_index、模板和初始化 guard/epoch；不复制数据块，不将样本表交系统释放 |

`runtime_execute` 在进入仿真循环前调用一次 `runtime_tls_prepare`。同一次执行中的后续 `vm_start` 直接使用本线程当前的 TLS 视图。表项宽度由既有样本 PE 布局决定，GUEST 根地址数值保留完整宽度，数组对象指针使用承载 ABI 宽度；不按当前 CS 增加位数状态，不使用 Windows 私有向量头或 HeapSize 获取容量。

```mermaid
flowchart TD
    EDGE["runtime_execute 入口，HOST、无项目锁、非 VEH"] --> PREP["runtime_tls_prepare"]
    PREP --> NEED{"主 EXE 索引已发布<br/>allocation 为空<br/>root_written 为 false？"}
    NEED -->|否，保留当前结果| VM["进入仿真循环"]
    NEED -->|是| READ["读取 DWORD 索引 n<br/>真实 TEB 当前系统表的第 n 项"]
    READ --> FILL["common 分配 n+1 项清零数组<br/>槽 0 和槽 n 写同一样本块，设置默认 root"]
    FILL --> VM
    FILL -->|实际分配失败| FATAL["common：发现处写 runtime-fault.log 后终止"]
    LOAD["以后装载共享 DLL"] --> WINDOWS["Windows 更新真实系统表<br/>固定样本表不重建"]
    DETACH["线程 detach：样本通知及自有消费者结束"] --> FREE["仅释放 allocation<br/>系统原表、样本块及 guest 指针不释放"]
```

仿真 TEB 读写复用 [memory_access_redirect_read/write](memory/uc_memory.md#uc-内存入口与页面视图)：`allocation` 非空或 `root_written` 为 true 时返回 `root`，否则返回真实 TEB 的当前字段。写入在当前可见值上按重叠字节合并，保存 `root` 并置 `root_written=true`；显式写入 0 同样有效。部分写入仍按对应 PE 的真实字段宽度处理，PE32 地址进入内部时零扩展。

数组及根值只由本线程使用，无额外锁；系统模板初始化和模块块管理归 Windows。后续 TLS 通知及 CRT 析构复用本线程 Uc，已有 Uc 关闭时按首次接入重新取得。样本通知先于后端 detach，依据见[系统模块期限](../../windows/thread.md#模块索引与数据块的期限)；进程退出与强制终止沿 Windows 原行为。

## 状态、所有权与期限

### 后端 TLS 定位

每种构建中，HOST/GUEST 的执行、handler 和日志都访问本线程同一份后端元数据。这里的 HOST 指后端模块及权威存储归属。TEB32/TEB64 是系统架构视图，不能分别命名为 HOST TEB 与 GUEST TEB。Windows 系统表中的后端模块块只有一份，`common_host_tls_slot` 保存其内部 `runtime_host_tls_block` 的完整地址；它与样本模块块使用不同系统索引，不为两端分别建立模板块。样本寻址数组归[静态 TLS 寻址视图](#静态-tls-寻址视图)。

```mermaid
flowchart LR
    TEB["真实线程 TEB"] --> SYSTEM["Windows 系统 TLS 原表<br/>系统维护扩容、模块块及回收"]
    SYSTEM --> MODULE["唯一后端模块块"]
    MODULE --> SLOT["common_host_tls_slot<br/>配对写地址，解除配对最后清除；0 表示未配对"]
    SLOT --> STATE["runtime_host_tls_block<br/>本线程唯一后端元数据"]
    HOST["HOST：直接访问模块变量"] --> STATE
    GUEST["GUEST：common_thread_tls + 权威 C 布局偏移<br/>按本构建布局借用"] --> STATE
    STATE -->|内嵌| RECORD["线程记录<br/>身份句柄、承载 ABI 的 TEB、唯一 Uc 槽及缓存节点"]
    INDEX["全局身份链"] -.->|配对期间借用| RECORD
    STATE --> CALL["唯一 call_state<br/>仅 HOST 读写"]
    STATE --> NX["context 的 NX 数值输入及有效组"]
    SYSTEM --> AMD64["AMD64 VEH 按实际 TEB32 与模块偏移定位"]
    AMD64 --> NX
    SYSTEM --> SAMPLE["独立样本模块块"]
    SYSTEM --> OTHER["其它 DLL 共享模块块"]
```

`common_host_tls_slot` 的声明归 [common](../L1-common/core.md#tls-定位声明)。定位使用当前 TEB 的真实 TLS vector 和后端模块索引；字段偏移来自权威 C 布局，不保存业务值副本。系统模块索引及数据块依据见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)，WoW64 关系见 [Windows 平台依据](../../windows/wow64.md#跨模式执行与-wow64)。

### 线程状态与交接接口

全局记录、线程 TLS 与 Uc 的持有关系见[线程登记与回收](#线程登记与回收)，完整字段见[线程资源与身份公共声明](#线程资源与身份公共声明)和[后端线程 TLS 统一布局](#后端线程-tls-统一布局)。HOST CPU 槽的内容有效期归 [context](context.md#host-现场的唯一存储)，缓存节点的并发访问归 [cache](memory/cache.md#跨实例变更与所有权)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_thread_open` 打开线程日志文件失败 | 线程接入沿原流程继续；日志输出沿 [trace 失败边界](../L1-common/trace.md#失败边界)处理 |
| 配对建立取得自有身份句柄失败 | 沿 common 后端诊断日志记录后终止，不发布部分配对 |
| HOST 唯一存储取得、系统采集或安装实际失败 | 在身份锁外沿 common 致命边界处理；不改为样本权限错误，也不增加恢复协议 |
| 解除配对关闭自有身份句柄失败 | 在身份叶锁之外沿 common 后端诊断日志记录后终止；不关闭样本句柄 |
| `runtime_tls_prepare` 自有表分配失败 | 发现处写 `runtime-fault.log` 后终止，不交付残缺视图（[含准备流程](#静态-tls-寻址视图)） |
| 首次线程接入取得自有 HOST 栈失败 | 沿 common 致命边界处理；原 Windows GUEST 栈归系统，不进入自有释放路径 |
| 首次 NX 接入创建 Uc 或初始化逻辑 CPU 失败 | 记录实际 `uc_err` 并沿 common 致命边界终止 |
| 无公开调用方的执行意外返回 | 向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
| 样本输入句柄无效等请求错误 | 交原 Windows Get/Set 消费，不作为后端自有资源失败 |
| 进程退出 / TerminateThread | 沿 Windows 原行为，不补线程扫描 |
