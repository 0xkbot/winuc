# thread：唯一 Uc、线程身份与线程环境

本模块属 [runtime](runtime.md)，实现在 `src/backend/runtime/thread.c`。线程入口与记录声明归 `thread.h`，TLS 视图类型声明在 `context/environment.h`。

## 用途

每个真实线程最多有一个存活的 Uc。公开构造和首次受管 NX 通过本模块取得线程资源并登记唯一 Uc。公开 Uc 由构造线程关闭，线程自有资源随线程退出回收。 [配对环境](context.md#配对环境建立与回收) · [执行入口与宿主续行](execute.md#执行入口与宿主续行)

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
/* 本线程 HOST/GUEST、VEH 外、无项目锁；依次摘除缓存登记、清空唯一 Uc 槽、等待 hook 归还。
 * 调用方在释放 Uc 前完成注销。返回后记录仍可借用，Uc 槽为 NULL。 */
void runtime_thread_unregister(void);
```

### 线程身份索引

`runtime_thread_find` 通过 `CompareObjectHandles` 将样本线程句柄与配对持有的真实句柄按对象身份比较，返回目标 TLS 的内嵌记录。Get/Set 的原调用分别处理 `THREAD_GET_CONTEXT`、`THREAD_SET_CONTEXT` 权限，成功后 handler 才定位目标 Uc。直接比较对象身份可以使用原调用接受的句柄，避免要求 `GetThreadId` 所需的 `THREAD_QUERY_INFORMATION` 或 `THREAD_QUERY_LIMITED_INFORMATION`。 [GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext) · [SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext) · [GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid) · [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles)

身份扫描从当前实际 ABI 的 TEB 保存和恢复 `LastErrorValue`、`LastStatusValue`，以保留原调用的错误值。PE32 的 AMD64 handler 经固定 x86 原型查询时使用 TEB32。调用方在锁外消费记录，具体目标上下文和请求次序见[线程控制](handler/thread.md#线程职责)。

```c
/* 全局线程记录的唯一身份链与叶锁，归 runtime/thread.c。
 * 链表维护、身份查询、Uc 槽与 RUN 候选扫描统一使用同一对独占加锁和解锁入口。 */
static runtime_thread_record_t * thread_record_head;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;

/* 本线程的配对建立帧交付真实身份句柄的所有权及借用的 TEB 地址，身份叶锁内发布记录。 */
void runtime_thread_identity_open(runtime_thread_record_t *record, HANDLE identity, BYTE *teb);
/* 本线程配对结束时先摘链，再在锁外关闭自有句柄，实际关闭失败沿 common。 */
void runtime_thread_identity_close(runtime_thread_record_t *record);
/* 在 HOST 取得身份独占锁并借用链头。即使链为空也须配对解锁。 */
const runtime_thread_record_t *runtime_thread_identity_lock(void);
/* 调用方持有身份独占锁。等待期间释放该锁，返回时重新持锁并交付当前链头。 */
const runtime_thread_record_t *runtime_thread_identity_wait(CONDITION_VARIABLE *condition);
/* 结束身份链遍历及对节点的借用。 */
void runtime_thread_identity_unlock(void);

/* 后端镜像 DllMain 的 DLL_THREAD_DETACH 转发入口，VEH 外、无项目锁。
 * 经 common_thread_tls() 取本线程块与记录；回收次序见线程登记与回收图。
 * 样本 TLS 载体后于后端装载，其线程通知先完成；公开 Uc 不转移所有权。
 * 其余 DllMain reason 沿 Unicorn 原处理。 */
void runtime_thread_detach(void);
```

配对建立时用 `DuplicateHandle` 将当前线程伪句柄转成自有真实句柄，源与目标均为本进程，使用 `DUPLICATE_SAME_ACCESS`，句柄不可继承。context 将所有权交给 thread，直至解除配对。 [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle)

### 后端线程 TLS 统一布局

两种构建都在 `thread.c` 定义 `runtime_host_tls_block`。每个真实线程在后端模块的静态 TLS 中有一份实例，字段按承载 ABI 布局。普通调用和 syscall 共用 `call`，其待返回记录及消费者见 [API](api.md#待返回状态与接口)。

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

公开构造先取得 Uc 自有 GUEST 栈。首次受管 NX 沿用 Windows 原 GUEST 栈及调用帧。两条路径都在所属 HOST 立即创建逻辑 CPU，通过 `runtime_thread_init_guest` 使用该线程的 TEB 和进程段模板建立初始段缓存与默认 GDT。初始化后安装当前有效的进程级 hook，再发布 Uc 和缓存登记。公开构造的 CPU 型号在接管前应用。 [初始段模板与线程绑定](context.md#初始段模板与线程绑定) · [接入时安装 hook](../L0-patches/unicorn/hook.md#调用流程)

```c
typedef enum runtime_guest_start {
    RUNTIME_GUEST_START_DEFAULT, /* 使用公开实例的启动栈与 CPU 初态。 */
    RUNTIME_GUEST_START_NX,      /* 从 Windows 交付的 GUEST 现场继续。 */
} runtime_guest_start_t;

/* 本线程 HOST、VEH 外、无项目锁。公开构造先分配 GUEST 栈，再准备线程资源。
 * NX 路径已在 landing 准备配对及 HOST 栈。两条路径均初始化逻辑 CPU，安装当前 hook，再发布唯一 Uc 和缓存登记。
 * 公开构造的 GUEST 栈分配实际失败时返回 UC_ERR_NOMEM，初始化或安装失败返回原 UC 状态。 */
uc_err runtime_thread_register(uc_engine *uc, runtime_guest_start_t start);
/* Unicorn 创建并 reset 逻辑 CPU 后调用，Uc 尚未发布。
 * 安装 Windows CPU 初态和 SP；首次 NX 合入实际有效组。 */
void runtime_thread_init_guest(uc_engine *uc, runtime_guest_start_t start);
```

### 首次线程接入与资源回收

受管 NX 没有可恢复的 HOST 续行时，从系统恢复的同位数落点接入线程。已存在 HOST 续行的回调按 [NX 交接](context.md#nx-交接)原路交回。

```mermaid
flowchart TD
    NX["GUEST：VEH 保存 NX 来源有效组"] --> LAND["系统在原 GUEST 栈恢复到同位数首次落点"]
    LAND --> OPEN["VEH 外：runtime_thread_open(CONTEXT_ENV_ORIGIN_GUEST)<br/>取得或复用配对及线程资源"]
    OPEN --> SWITCH["context：安装 HOST 环境与入口"]
    SWITCH --> ENTRY["HOST：runtime_thread_entry"]
    ENTRY -->|Uc 槽为空| CREATE["uc_open → runtime_thread_register(NX)"]
    ENTRY -->|已有 Uc| IMPORT["直接合入 NX 有效组"]
    CREATE --> INIT["初始化 CPU，合入有效组<br/>安装 hook，再发布 Uc 和缓存登记"]
    IMPORT --> CORE["uc_emu_start 从 Uc 当前 PC 执行"]
    INIT --> CORE
    CORE -->|意外返回| FATAL["runtime-fault.log 记录实际 uc_err 后终止"]
```

PE32 的两种 VEH 使用同一 TEB32 的系统 TLS 原表及后端模块索引。系统已发布 PE32 模块 TLS 时，AMD64 VEH 才能在系统记录借用期内将数值现场及有效组写入本线程块。AMD64 落点在 VEH 外经固定 ABI 取得资源，切到 AMD64 HOST 入口后按 HOST 端内 ABI 进入 PE32 `runtime_thread_entry`。缺席的 CPU 组按 [CONTEXT 转换规则](context.md#系统布局与复制)处理。 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section) · [异常处理范围](exception.md#异常处理范围)

### 线程资源取得接口

`runtime_thread_open(origin)` 建立或复用配对及线程日志。公开构造在实例 GUEST 栈分配成功后从 HOST 调用。首次受管 NX 落点从 GUEST 调用，尚无 Uc 时按需取得线程自有 HOST 栈。 [线程日志](../L1-common/trace.md#职责与输出)

### 线程自有 HOST 栈

`RtlCreateUserStack` 返回的 StackBase、StackLimit、StackAllocationBase 形成 HOST 初始环境，最后一项同时作为 DeallocationStack 和释放基址，记录于 `runtime_host_tls_t.host_stack_allocation`。后续栈增长及即时 StackLimit 由 Windows 维护。PE32 首次 AMD64 接入在这张栈上按实际 ABI 对齐、保留 shadow space，再排列 PE32 `runtime_thread_entry` 的 x86 调用帧。现场安装及失败处理见 [context](context.md#现场安装与续行原语)。 [栈字段](context.md#线程环境字段) · [NX 落点](context.md#nx-落点)

### 线程登记与回收

Windows 为线程提供静态 TLS 块。后端在公开构造和首次受管 NX 接入时按需配对，`common_host_tls_slot` 和 `record.uc` 分别表示配对和 Uc 登记状态。

```mermaid
flowchart TD
    PAIR["context 建立配对：取得自有身份句柄及唯一 HOST 现场存储<br/>身份链借用 TLS 内嵌记录"]
    PAIR --> LIVE["登记 Uc 与缓存<br/>执行、停止、返回、callback、继续沿用同一槽"]
    LIVE -->|公开 Uc 在所属线程退出前关闭| CLOSE["摘缓存、清 Uc 槽并等待 hook 归还<br/>释放 Uc 自有资源，保留配对及线程资源"]
    CLOSE -->|同线程再次取得实例| LIVE
    DETACH["DLL_THREAD_DETACH → runtime_thread_detach"] --> HASPAIR{"已配对？"}
    HASPAIR -->|否| SYSTEM
    HASPAIR -->|是| HASUC{"Uc 槽有值？"}
    HASUC -->|有| UNREG["摘缓存、清 Uc 槽并等待 hook 归还"]
    UNREG -->|首次 NX 自建 Uc| FREEUC["memory_script_close → uc_destroy"]
    UNREG -->|公开 Uc| FREETHREAD
    HASUC -->|无| FREETHREAD
    FREEUC --> FREETHREAD["call_close 释放待返回记录<br/>样本通知及自有消费者结束后释放样本表和自有 HOST 栈<br/>关闭线程日志"]
    FREETHREAD --> UNPAIR["context_env_close：摘链、锁外关闭身份句柄<br/>释放 HOST 现场存储并清定位槽"]
    UNPAIR --> SYSTEM["Windows 回收静态 TLS 与原 GUEST 栈"]
    PAIR -.持有至解除配对.-> UNPAIR
```

公开 Uc 由构造线程销毁，detach 仅销毁首次 NX 自建的 Uc。身份叶锁保护记录链、身份字段、Uc 槽及进程级 hook 更新的交接，缓存登记节点使用 cache 叶锁。关闭与线程退出都经 `runtime_thread_unregister` 撤销 Uc 登记。该函数先完成缓存摘除，再持身份锁清空 Uc 槽，并等待在途 hook 更新归还该 Uc。身份链节点的借用到释放身份锁为止，锁外的 hook 更新只借用 Uc。执行 Uc、跨端切换、访问 guest 和等待线程退出均在锁外。 [进程级 hook 同步](../L0-patches/unicorn/hook.md#调用流程) · [实例关闭](execute.md#实例关闭) · [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)

### 运行结束时等待工作线程

`loader_run` 在目标正常完成后按剩余预算等待。超时单位为微秒，零为不限时。已消耗的目标执行时间按纳秒传入。

```c
bool runtime_thread_wait(uint64_t timeout_us, uint64_t target_ns);
```

候选为其它仍在身份链登记内部 Uc 的线程，以 Uc 没有公开构造取得的 GUEST 栈为准。脚本启动的线程按同一受管 NX 路径接入后也包含在内。尚未进入受管代码或全程原生执行的线程没有该登记。

```mermaid
flowchart LR
    RUN["loader_run 正常完成"] --> FIND["身份锁内定位其它内部 Uc<br/>复制有 SYNCHRONIZE 权限的候选线程句柄"]
    FIND -->|没有候选| DONE["返回 true"]
    FIND -->|取得副本| WAIT["按剩余预算在锁外等待句柄并关闭副本"]
    WAIT -->|线程对象发出信号| FIND
    WAIT -->|预算用尽且仍有活动线程| TIMEOUT["返回 false"]
```

预算耗尽时直接观察候选线程对象是否有信号。每次收到退出信号后重新查找，期间新登记的线程也可进入等待。实际复制、等待或关闭副本失败沿 [common 致命边界](../L1-common/trace.md#致命终止)处理。 [WaitForSingleObject](https://learn.microsoft.com/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject) · [线程退出信号](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitthread)

### 静态 TLS 寻址视图

固定样本表让受管主 EXE 仿真的硬编码槽 0 和标准模块索引访问同一系统样本块。loader 登记载体后发布 `runtime_main_tls_index_address`。此地址和固定表跨 Uc 关闭保留，同一样本的内部 Uc、raw 执行及真实 callback 仿真继续使用该视图。独立 DLL/raw 或无静态 TLS 的样本默认使用系统原表。 [PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section) · [后端生命周期](../L3-loader/init.md#后端生命周期)

```mermaid
flowchart TD
    EXEC["runtime_execute 入口 → runtime_tls_prepare"] --> NEED{"主 EXE 索引已发布<br/>allocation 为空且 guest 未显式写根？"}
    NEED -->|是| READ["读实际 DWORD 索引 n，从真实 TEB 的系统表取第 n 项"]
    READ --> FILL["分配 n+1 项清零数组<br/>槽 0 与槽 n 借用同一 Windows 样本块<br/>将数组地址保存为默认 root"]
    FILL --> VM
    NEED -->|否| VM["进入仿真循环<br/>TEB 字节改道消费当前视图"]
    NATIVE["Python、后端、GUEST 原生 API 及 DLL"] --> SYSTEM["真实 TEB → 系统原表<br/>扩容、模板初始化、模块块回收归 Windows"]
    FILL -.线程持有.-> FREE["线程 detach 在样本通知及消费者结束后<br/>只释放自有 allocation"]
```

| 访问路径 | 契约 |
|---|---|
| PE32 仿真 TEB32 | 字段偏移 `0x2c`，固定表项 4 字节。同一 Uc 内 AMD64 指令显式读 TEB32 对应字段时也使用该视图 |
| PE64 仿真 TEB64 | 字段偏移 `0x58`，固定表项 8 字节 |
| 样本显式写仿真根 | 在当前可见值上按实际字段宽度合并重叠字节，保存 `root` 并置 `root_written`。写入零有效，PE32 地址零扩展。真实 TEB 及样本指针的所有权沿原路径 |
| 公开 `mem_read` / `mem_write` | 按真实 VA 读写，仿真 TEB 改道仅供样本指令 |

`runtime_host_tls_t.context.guest_tls` 由本线程独占。仿真 TEB 读取在 `allocation` 非空或 `root_written` 为真时返回 `root`，否则读取系统当前字段。同一次执行的后续 `vm_start` 直接使用当前视图。固定表按样本 PE 布局建立，系统原表扩容时沿用原数组。仿真改道只替换根字段的访问，样本指令、`_tls_index`、模板及初始化 guard/epoch 继续按原路径使用。 [完整声明](#tls-视图与注销内部声明) · [TEB 改道](memory/uc_memory.md#uc-内存入口与页面视图) · [WoW64 环境](context.md#wow64-线程环境)

TLS 通知和 CRT 析构复用该线程的 Uc，实例已关闭时按首次接入重新取得。样本通知先于后端 detach，进程退出与强制终止沿 Windows 原行为。 [系统模块期限](../../windows/thread.md#模块索引与数据块的期限)

## 状态、所有权与期限

### 后端 TLS 定位

HOST 和 GUEST 访问本线程后端静态 TLS 中的同一份元数据。TEB32/TEB64 表示系统架构视图，两端执行归属各由自身续行的现场、栈和环境决定。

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

定位按当前 TEB 的真实 TLS vector、模块索引和权威 C 布局偏移取得该线程块。 [定位槽声明](../L1-common/core.md#tls-定位声明) · [Windows WoW64](../../windows/wow64.md#跨模式执行与-wow64)

### 线程状态与交接接口

现有布局见[后端线程 TLS](#后端线程-tls-统一布局)。HOST 现场有效期归 [context](context.md#host-现场的唯一存储)，缓存节点的并发访问归 [cache](memory/cache.md#跨实例变更与所有权)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_thread_open` 打开线程日志文件失败 | 线程接入沿原流程继续；日志输出沿 [trace 失败边界](../L1-common/trace.md#失败边界)处理 |
| 配对建立取得自有身份句柄失败 | 沿 common 后端诊断日志记录后终止，不发布部分配对 |
| HOST 唯一存储取得、系统采集或安装实际失败 | 在身份锁外沿 common 致命边界处理；不改为样本权限错误，也不增加恢复协议 |
| 解除配对关闭自有身份句柄失败 | 在身份叶锁之外写后端诊断日志并终止 |
| `runtime_tls_prepare` 自有表分配失败 | 发现处写 `runtime-fault.log` 后终止，不交付残缺视图（[含准备流程](#静态-tls-寻址视图)） |
| 首次线程接入取得自有 HOST 栈失败 | 写后端诊断日志并终止，Windows 继续拥有原 GUEST 栈 |
| 公开实例 GUEST 栈分配失败 | 记录 `RtlCreateUserStack` 的实际状态，构造返回 `UC_ERR_NOMEM` |
| 首次 NX 接入创建 Uc、初始化逻辑 CPU 或安装 hook 失败 | 记录实际 `uc_err` 并沿 common 致命边界终止 |
| 无公开调用方的执行意外返回 | 向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
| 样本输入句柄无效等请求错误 | 交原 Windows Get/Set 消费，不作为后端自有资源失败 |
| 进程退出 / TerminateThread | 沿 Windows 原行为，不补线程扫描 |
