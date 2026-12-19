# thread：唯一 Uc、线程身份与线程环境

所属：[runtime 模块](runtime.md)。实现归 `src/backend/runtime/thread.c`，公共声明归 `runtime.h`，runtime 内部共享声明归 `runtime_int.h`；文件私有声明随对应接口定义。

本篇定义 runtime 的线程接入、唯一 Uc 与身份索引、HOST 自有栈、GUEST 静态 TLS 寻址及线程退出回收。HOST 后端块的基础定位和日志存储归 common；runtime 使用该定位访问自己的唯一 Uc、环境与身份字段，不建立另一套线程状态层。

## 用途

Windows 接管实例中，每个真实线程只有一个存活的 Uc，并与一对 HOST/GUEST 环境配对。身份句柄、唯一 Uc 槽、缓存登记节点以及系统 TLS 更新所需的借用地址放在同一条全局线程记录中；线程环境、调用记录和视图仍由 HOST 后端模块 TLS 块持有。执行开始、停止和返回不改变配对，Windows 的真实 callback 复用同一 Uc。Uc 关闭后记录及环境继续保留，到真实线程解除配对时才摘链释放。

- 全局线程记录挂进程期链，链由叶锁保护；本线程经 TLS 块中的记录指针直接取得自己那一条，其他线程经对象身份比较定位目标记录。TLS 块以 HOST 后端模块 TLS 为权威，GUEST 仅按[后端 TLS 定位](#后端-tls-定位)借用；HOST/GUEST 的系统 TLS 数据块、动态 TLS 仍各自隔离。资源归属直接使用 Uc 或所属模块 TLS，不保留统一实例中转。
- 原生系统 TLS 更新借同一记录找到隐藏端环境；记录期限由线程配对决定，不依赖 Uc 是否存活，不增加另一条线程链或另一份 Uc。
- 首次线程接入只发生在尚无 Uc 的真实线程首次受管 NX；已有 Uc 的 Windows callback 直接复用，不重新进入首次接入。
- 线程环境字段（TEB、TLS、栈视图）的保存与安装归 [context](context/context.md#线程环境字段)；执行入口与宿主续行归 [execute](execute.md#执行入口与宿主续行)；Uc 自有资源的关闭顺序归 [execute 实例关闭](execute.md#实例关闭)。

相关文档：[runtime](runtime.md)、[context](context/context.md)、[execute](execute.md)、[trace](../L1-common/trace.md#职责与输出)。

## 类型与接口

### 线程资源与身份公共声明

```c
/* 本真实线程在 VEH 外调用，调用时不持项目锁；取得实际需要的线程资源，后续复用。
 * 同步取得资源，可等待系统分配或日志 IO；取得方按本节线程期限负责回收。
 * 尚无配对（common_host_tls_slot 为 0）时调用 context_env_open(CONTEXT_ENV_ORIGIN_GUEST)：
 * 本线程 Windows 原 vector 归 GUEST，合成 HOST 环境、建立同一线程记录并写定位槽。
 * 不打开目标线程，不分配另一份 Uc；实际资源失败按 common 致命边界处理。 */
void runtime_thread_open(void);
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
/* 当前真实线程，HOST、无项目锁、非 VEH；读取 GUEST 当前有效原表并建立主 EXE 别名。
 * 读取原表时使用 context 的系统 TLS 锁，不另建后端全局锁；不跨 vm_start 持锁。
 * 同步取得/扩展自有指针表，借用 GUEST 数据块，不运行 guest；可能等待系统分配。
 * 分配失败由发现处沿 common 致命边界处理，不返回部分视图。 */
void runtime_tls_prepare(void);
```

```c
/* runtime_int.h；配对建立时发布，解除配对时摘链；Uc 关闭不删除记录。
 * 身份叶锁保护链和 Uc 槽；host_tls/teb 在发布后固定，实际环境读写用系统 TLS/PEB 锁。
 * 本线程经 TLS 块 record 指针取得；系统 TLS 更新借用同一记录，不保存第二份 Uc。 */
typedef struct runtime_thread_record {
    _Alignas(8) uint64_t identity_handle;    /* 配对取得的真实当前线程句柄；解除配对摘链后锁外关闭。 */
    uc_engine * __ptr64 runtime_thread_uc;   /* 唯一 Uc 权威槽；Uc 建立写入，关闭或线程回收清除；执行开始/停止/返回不改写。 */
    struct runtime_thread_record * __ptr64 next; /* 身份链指针，身份叶锁内维护；仅借用各线程记录。 */
    runtime_cache_registration_t cache;      /* 缓存登记节点；cache 叶锁保护，见 [cache](memory/cache.md#缓存事件与登记内部声明)。 */
    gaddr_t host_tls;                        /* 借用 HOST 后端元数据块，系统 TLS 更新读取隐藏端字段；不取得块所有权。 */
    gaddr_t teb;                             /* 借用样本固定静态 TLS 布局对应的 TEB；配对期间有效，不随执行模式改选。 */
} runtime_thread_record_t;
/* runtime.h：调用方在当前 HOST 或 GUEST 中按统一内部接口访问，且不得持项目锁或位于 VEH 中。
 * Get/SetThreadContext handler使用本接口；本线程执行直接读 TLS 块 record->runtime_thread_uc，不查索引。
 * handle 是目标线程的完整句柄值，只在本次调用中借用。
 * 按线程对象身份查全局线程记录，返回目标唯一 Uc 的借用指针；未配对或 Uc 槽为空返回 NULL。
 * 可能等待身份叶锁，不等待目标线程完成执行；只定位，不读写目标 CPU；调用方可在本次上下文中按目标数据布局普通读写，不执行目标 Uc。
 * 身份叶锁只保护定位，返回后由样本维持同步及生命周期，不延长对象寿命。 */
uc_engine * __ptr64 runtime_thread_cpu(uint64_t handle);
```

### TLS 视图与注销内部声明

```c
typedef struct runtime_tls_view {
    void * __ptr64 allocation; /* prepare维护最新自有分配头，扩容/线程回收使用；不接手GUEST数据块。 */
    uint64_t root; /* prepare设置默认entries，guest可显式改写；TEB改道读同一值，后续准备不覆盖guest改写。 */
    uint64_t capacity; /* prepare维护的最新entries字节容量（不含8字节头），仅用于扩容，不是系统TLS范围快照。 */
} runtime_tls_view_t;
/* 本线程的唯一视图存储（runtime_host_tls_t.runtime_tls_view 字段）；runtime_tls_prepare 写
 * allocation/capacity 并准备 root，仿真 TEB 访问读取或按 guest 显式写入更新 root。
 * 跨公开停止及 Uc 关闭保留，DLL_THREAD_DETACH 释放自有表链；TLS 元数据本身随线程回收。 */
```

```c
/* 本线程可在当前 HOST 或 GUEST 上下文的 VEH 外调用，调用时不持项目锁。
 * Uc 关闭或线程回收在清除权威槽、释放 Uc 前调用本函数。
 * 身份叶锁内清空全局线程记录的 Uc 槽；不摘链，不关闭配对取得的身份句柄。
 * GUEST 经 common_thread_tls() 取得同一记录，不为注销切换上下文。
 * 本函数不运行 Uc，也不操作 TB/TLB；真实线程退出沿原 Windows 调用帧继续。
 * 返回后身份查询取得 NULL，系统 TLS 更新仍可借用该记录；本线程后续 Uc 复用原记录。
 * 无资源分配、释放或失败返回。 */
void runtime_thread_unregister(void);
```

### 静态 TLS 表分配类型

```c
/* runtime/thread.c 文件私有；自有表头为统一 64 位结构。
 * entries 是样本指令实际读取的 TLS 表字节，属于外部布局边界，按映像 ABI 排列。 */
typedef struct runtime_tls_allocation {
    /* runtime_tls_prepare 扩容时写入前一自有表头；仅线程回收沿链读取并释放。
     * 老表保留至本线程 DLL_THREAD_DETACH，不转移所引用 GUEST 数据块的所有权。 */
    struct runtime_tls_allocation * __ptr64 previous;
    /* prepare 按样本 ABI 写入 GUEST 当前 TLS 指针及主 EXE 别名；仿真寻址读取。
     * 数组存储由本节点拥有，元素只借用 GUEST 数据，节点在线程回收时释放。 */
    BYTE entries[]; /* 每项占 PE32 的 4 字节或 PE64 的 8 字节，不使用宿主 uintptr_t 决定宽度。 */
} runtime_tls_allocation_t;
```

`runtime_tls_allocation_t` 归 `src/backend/runtime/thread.c`，只描述仿真别名表，来自 common 私有堆；它不属于 Windows 原向量分配，也不混入 context 的隐藏端退休向量链。表项宽度由样本 PE 固定，不随 GUEST 当前执行模式变化。`runtime_tls_prepare` 声明归 `src/backend/runtime/runtime.h`，实现在同一文件。`runtime_tls_view_t` 及唯一存储声明见[本页 TLS 视图与注销内部声明](#tls-视图与注销内部声明)。

### 线程自有 HOST 栈声明

```c
/* runtime/thread.c 字段 runtime_host_tls_t.runtime_thread_host_stack_allocation。
 * VEH 外的 runtime_thread_open 取得 HOST 栈时，从系统分配结果写入实际 reservation 基址；
 * 未取得自有 HOST 栈时为 0。仅本线程 DLL_THREAD_DETACH 资源回收路径读取并配对释放。
 * 公开 Uc 关闭不释放此栈，GUEST 不取得所有权，不另保存原 Windows GUEST 栈的释放地址。 */
```

### 线程身份索引

用途：将 Get/Set 调用方提供的真实线程句柄按对象身份关联到已登记线程的唯一 Uc。身份比较消费 common 已有的私有 NtCompareObjects 职责；不按句柄数值相等判断，也不通过 GetThreadId 增加样本句柄的查询权限前提。

GetThreadContext 需要 THREAD_GET_CONTEXT，SetThreadContext 需要 THREAD_SET_CONTEXT，而 GetThreadId 需要 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION；因此前两者的合法输入不保证满足线程 ID 查询条件。依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext)、[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext)、[GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid)。对象比较的公开职责见 [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles)；该 Win32 接口的公开说明不替代私有 NT 入口的精确结果分类，也不作为新增公共调用入口。

```c
/* 全局线程记录的唯一身份链与叶锁，归 runtime/thread.c；context 的原生 TLS 更新也借用此链。
 * 身份叶锁内只定位/维护记录，不操作 TLS 数据或分配释放资源；环境更新期限由系统锁保护。 */
static runtime_thread_record_t * __ptr64 thread_record_head;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;

/* runtime_int.h 内部协作，无新增公开 C 导出。
 * 本线程在 HOST 的 VEH 外调用，调用时不持项目锁；配对记录已发布。
 * 身份叶锁内写入唯一 Uc 槽；记录借用 uc 至 unregister，资源所有权仍归原取得方。
 * 不重建记录或身份句柄，不执行或挂起目标 Uc。
 * 可能等待身份叶锁；无资源分配或失败返回。 */
void runtime_thread_register(uc_engine * __ptr64 uc);
/* runtime_int.h 内部协作；后端镜像 DllMain 的 DLL_THREAD_DETACH 转发入口，VEH 外、无项目锁。
 * 一律经 common_thread_tls() 取本线程 TLS 块与记录，不直接访问 HOST 编译版本的 TLS 变量。
 * 清除 Uc 槽及缓存登记；仅释放线程创建且无公开调用方的 Uc、自有 HOST 栈、日志及仿真别名表。
 * 上述消费者结束后，最后调用 context_env_close：摘链、结束定位借用，释放隐藏端及后端保留旧表。
 * 当前已安装环境留给 Windows 后续通知和最终回收，不恢复 origin、不执行 GUEST、不取消调用。
 * 后端镜像 DllMain 只转交 DLL_THREAD_DETACH；其余 reason 沿 Unicorn 原处理。 */
void runtime_thread_detach(void);
```

配对建立时使用 [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) 将当前线程伪句柄转为自有真实句柄：源、目标均为本进程，不继承，使用 DUPLICATE_SAME_ACCESS。该句柄独立于样本句柄，解除配对后在系统锁和身份叶锁之外关闭；Uc 注销不关闭它。

### 后端线程 TLS 统一布局

`runtime_host_tls_t` 是项目自有的后端每线程元数据结构，实例 `runtime_host_tls_block` 位于 HOST 后端模块的静态 TLS 数据块中。它持有日志、线程记录指针、环境保存值、仿真视图及调用状态；不是 Windows TLS 指针表，也不新增线程环境或执行实例。结构定义在 `runtime_int.h`，字段按统一 64 位内部布局声明。

HOST 直接访问该对象；GUEST 与 PE32 内嵌 AMD64 经 `common_thread_tls()` 加 `offsetof(runtime_host_tls_t, 字段)` 借用同一对象（偏移来自同源头，两 ABI 相同）。嵌入 AMD64 编译单元只包含定义，不定义线程变量，不产生 `.tls` 节。原生 TLS 更新经全局记录的 `host_tls` 借用其中隐藏端字段，按 context 的系统锁契约访问；身份、唯一 Uc 槽和缓存登记仍只在全局线程记录中持有。

```c
/* runtime_int.h；HOST 承载版本在 runtime/thread.c 唯一定义变量 runtime_host_tls_block。
 * 首字段为 common_host_tls_t（common.h，含 thread_log_file）；其余字段归各模块所有。 */
typedef struct runtime_host_tls {
    common_host_tls_t common;                        /* 块首：thread_log_file 归 trace；common 经 common_thread_tls 访问 */
    runtime_thread_record_t * __ptr64 record;        /* 本线程全局线程记录指针；配对建立时写 */
    runtime_tls_view_t runtime_tls_view;             /* thread：静态 TLS 寻址视图 */
    gaddr_t runtime_thread_host_stack_allocation;    /* thread：线程自有 HOST 栈分配基址 */
    context_thread_env_t context;                    /* context：两端线程环境保存值、续行槽与 NX 输入，类型见 context 的线程环境保存值声明 */
    context_tls_retired_vector_t * __ptr64 context_tls_retired_vectors; /* context：隐藏端已替换旧表链，只拥有表，不拥有数据块。 */
    call_state_t call;                               /* call：仅 HOST 读写 */
    syscall_state_t syscall;                         /* syscall：仅 HOST 读写 */
    runtime_syscall_gate_stack_t syscall_gates;      /* syscall：在途门帧栈，见 syscall 的门栈 */
} runtime_host_tls_t;

/* runtime/thread.c 的 HOST 承载版本唯一定义；与上述完整布局使用同源头。 */
extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

## 执行流程

### 首次线程接入与资源回收

首次接入指本真实线程尚未取得 Uc 时的受管 NX。当前后端模块已由 Windows 装载，其本线程模块 TLS 可按当前 TEB 的模块索引访问；common 的 `common_host_tls_slot` 是配对环境建立后写入 HOST 后端块地址的定位槽，尚未写入该槽（值为 0）不表示当前模块 TLS 不存在。模块 TLS 的索引与数据区关系见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。

VEH 在改写系统恢复现场之前，将本次 HOST 导入所需的原 CPU 值、原有效组及 XSTATE 有效范围保存到当前模块 TLS 的[单次 NX 输入存储](context/context.md#nx-交接)。保存只消费本次 Windows 输入，不在 VEH 中取得资源、持锁、创建或运行 Uc。回调约束见 [VEH](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)，系统输入类型见 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers)。本流程不将原 EXCEPTION_POINTERS 或 CONTEXT 指针保留为跨 landing 的输入依据。

landing 在 VEH 外取得真正需要的 HOST 资源、建立配对环境和定位槽，将上述必要输入移交最终 HOST 权威存储后，由首次 HOST 入口消费。移交不转移原系统 TLS 数据块的所有权，不共享或复制整块系统 TLS；源槽不保留第二份有效输入，也不增加移交完成标记。首次 HOST 建立唯一 Uc 后，只按原有效组及本次源 ABI 合入输入；来源缺席组依 CPU 初态和[CONTEXT 转换规则](context/context.md#系统布局与复制)处理，不伪造完整来源现场。

```mermaid
flowchart TD
    NX["尚无 Uc 的真实线程首次受管 NX"] --> INPUT["VEH：当前已加载模块 TLS<br/>保存原必要 CPU 值与有效组，随后改写恢复落点"]
    INPUT --> ROOT["VEH 外 runtime_thread_open<br/>取得 HOST 栈和实际线程资源<br/>context_env_open(ORIGIN_GUEST)：合成 HOST 环境，写定位槽"]
    ROOT --> MOVE["必要 NX 输入移交最终 HOST 权威块<br/>原系统 TLS 归属不变，源槽结束本次输入有效期"]
    MOVE --> SWITCH["context_transfer：安装首次 HOST 现场和独立环境<br/>WoW64 直接进入 HOST x86 入口"]

    SWITCH --> UC["HOST：取得本线程唯一 Uc<br/>按源有效组消费首次 GUEST 输入"]
    UC --> REGISTER["runtime_thread_register<br/>在已有配对记录中关联唯一 Uc"]
    REGISTER --> CORE["原 UC 执行核心：uc_emu_start_internal<br/>沿用执行限制及正常收尾"]
    CORE --> EXEC["runtime_execute：同一执行循环"]
    DETACH["本线程 DLL_THREAD_DETACH → runtime_thread_detach"] --> FREE["清除 Uc 和缓存登记，结束自有资源消费者<br/>context_env_close 摘链并释放隐藏端及保留旧表<br/>当前环境交 Windows 最终回收<br/>公开 Uc 仍由其调用方关闭"]
```

已有 Uc 的真实 Windows callback 复用该 Uc，不再次创建 Uc 或取得首个 Uc 的资源。若当前仍有实际 HOST 续行，恢复该帧；若公开执行已经返回且续行槽为空，建立本次真实 HOST 调用帧，复用既有线程资源和 Uc，再进入原执行核心。是否已有 Uc 由唯一 runtime_thread_uc 槽直接表达，不能用 HOST 续行槽为空代替这个判断。首次接入只取得本线程实际需要的资源；失败及无公开调用方的执行意外返回见[线程登记与回收](#线程登记与回收)。

### 线程资源取得接口

runtime_thread_open 使用 runtime 的既有权威槽及本模块现场能力，取得本线程实际需要的资源；按原线程接入时点触发 common 日志资源取得，文件与句柄存储仍归 common。线程日志的完整 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，环境保存范围归 [context](context/context.md#线程环境字段)。

### 线程自有 HOST 栈

新真实线程首次接入所取得的 HOST 栈归 runtime 的本线程模块 TLS，独立于 Uc 自有样本栈和 Windows 原 GUEST 栈；取得声明见[本页线程自有 HOST 栈声明](#线程自有-host-栈声明)。取得方只为最终释放保留实际 allocation base；StackBase、即时 StackLimit 等环境字段由所属端的[环境保存布局](context/context.md#线程环境字段)维护，不保存整份 INITIAL_TEB 或第二份栈边界快照。

实际需要取得自有执行栈时，在取得位置直接调用 RtlCreateUserStack，取得方按对应 RtlFreeUserStack 释放。初始 StackBase、StackLimit、StackAllocationBase 来自系统结果，最后一项对应 DeallocationStack；后续增长和即时 StackLimit 交 Windows。资源生命周期归 [runtime 线程登记与回收](#线程登记与回收)。

Uc 实际取得的样本栈由 [runtime 实例关闭](execute.md#实例关闭)释放；线程自有 HOST 栈按线程期限释放。Windows 原 GUEST 栈只借用，不进入任一自有栈释放路径。

目标 TEB 安装后到系统完成 CPU/SP 安装之间，只执行逆序释放已持系统锁、现场恢复必需的 ABI 指令及系统 stub，不运行普通 C 业务或其它 API。安装实际返回时恢复来源环境，在发现处按 [common 致命终止](../L1-common/trace.md#致命终止)写后端诊断日志并终止。

### 线程登记与回收

`context_env_open` 建立配对时取得身份句柄并发布唯一线程记录。公开构造或首次线程接入建立 Uc 后，由 `runtime_thread_register` 在身份叶锁内写入该记录的 `runtime_thread_uc`；不复制 Uc。查询经 `runtime_thread_cpu` 按对象身份匹配，只在匹配后读取唯一槽；释放身份叶锁后 handler 才读写目标虚拟 CPU。比较结果按实际系统语义消费，不把私有 NtCompareObjects 的全部非零值归并为“未登记”或后端致命失败。样本输入句柄无效等实际请求错误交原 Windows Get/Set 消费；不通过后端身份取得错误替代原 API 结果。后端自有身份句柄的取得、关闭失败才属于本节资源失败边界，实际后端失败沿 [common 致命终止](../L1-common/trace.md#致命终止)。

| 时点 / 调用方 | 动作与所有权 | 同步及失败边界 |
|---|---|---|
| 公开构造（初始化线程） | 后端初始化时已由 InitOnce 建立配对及记录（origin HOST）；`runtime_init` 取得本线程唯一 Uc，调用 `runtime_thread_register` 发布到记录；由公开调用方关闭 | 不创建线程根的第二份 Uc；登记不复制 Uc |
| 其它线程公开构造 | `common_host_tls_slot` 为 0 时，由 `context_env_open(CONTEXT_ENV_ORIGIN_HOST)` 建立配对及记录；随后同上一行 | 每线程一次配对，线程期限 |
| 新线程首次受管 NX | VEH 外 `runtime_thread_open` 取得线程自有 HOST 栈，`context_env_open(CONTEXT_ENV_ORIGIN_GUEST)` 配对及发布记录；准备首次 HOST 现场，同一 context_transfer 安装独立环境，HOST 入口建立并登记唯一 Uc，进入原 UC 核心 | 原 Windows GUEST 栈归系统；取得失败沿 common 致命边界 |
| 已有 Uc 的 callback / 普通 callback / 停止 / 执行返回及继续 | 直接复用记录中的 Uc，保留同一登记 | 不发布临时执行绑定 |
| 跨线程 Get/Set | `runtime_thread_cpu` 按对象身份匹配记录并读唯一 Uc 槽；停止期间仍可查询 | 样本负责同步及生命周期；未登记目标执行原 Windows Get/Set；见 [线程控制](handler/thread.md#线程控制) |
| 记录插入、移除、定位 | 身份叶锁只保护记录链、身份字段和 Uc 槽；环境建立、切换、系统更新和解除配对另用 context 的系统锁 | 身份叶锁内不运行 Uc、不切域、不访问 guest 内容或调用分配 API；见 [TLS 同步](context/context.md#tls-同步与分配责任) |
| Uc 关闭 | `runtime_thread_unregister` 清记录 Uc 槽，撤销缓存登记后才释放 Uc；其它所属资源由 runtime_close 释放 | 保留记录、身份句柄、线程日志及环境；系统 TLS 更新继续覆盖该线程 |
| 日志资源取得与释放 | 线程接入和 detach 在原时点触发 common 取得或关闭日志 | 句柄唯一存储及 IO 归 common，见 [trace](../L1-common/trace.md#职责与输出) |
| DLL_THREAD_DETACH（`runtime_thread_detach`） | 经 `common_thread_tls()` 取块与记录；清 Uc/缓存登记，仅释放线程创建且无公开调用方的 Uc、自有 HOST 栈、日志及仿真别名表；消费者结束后 `context_env_close` 解除配对、释放隐藏端及保留旧表，摘链后锁外关闭身份句柄和释放记录 | 公开 Uc 不转移所有权；不恢复 origin，当前环境继续用于系统后续通知及最终一次回收 |
| 无公开调用方的执行意外返回 | 向已建立的 `runtime-fault.log` 写实际 uc_err 和原因，再终止 | 记录与终止见 [common](../L1-common/trace.md#致命终止) |
| 进程退出 / TerminateThread | 沿 Windows 原行为 | 不补线程扫描；通知边界见 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain) |

身份叶锁只保护记录链与身份字段，不运行 Uc、不访问 guest 内容、不切 ABI 或 HOST/GUEST。查询返回后的目标同步和使用期限仍由样本维持，不增加挂起、引用保护、权限预检或生命周期拒绝。

### 静态 TLS 寻址视图

本状态只保存 runtime 为本线程建立的 GUEST 仿真寻址视图，不替换任一端的系统 TLS 原表。唯一视图槽位于 `runtime_host_tls_t.runtime_tls_view`（HOST 后端模块 TLS），GUEST 经 `common_thread_tls()` 借用同一槽。准备者根据 `runtime_main_tls_index_address` 取得主 EXE 的实际索引并准备自有表；仿真访存直接读取 root，guest 显式写入对应 TEB 字段时更新同一 root。raw 与未装载实例不阻止该准备：只要进程期主 EXE 索引地址非 0，它们在本线程 `vm_start` 前同样准备别名，别名对它们无害。

主 EXE 的索引地址是上层装载成功时直接交付 runtime 的必要事实，不调用 loader 私有 getter，也不复制 PE 描述或当前索引数值。runtime 直接使用上层交付的主 EXE 索引地址构造并回收自有别名表，不反向查询 loader。别名表只借用 GUEST 数据块，不负责释放它们；状态与算法归同一线程功能，不增加全局锁或资源所有者。

用途：在已隔离的 GUEST TLS 环境内，让受管主 EXE 的槽 0 与实际模块索引指向同一 GUEST 数据块。runtime 在原执行边界直接读取 `runtime_main_tls_index_address` 中保存的索引 VA，再取得该 VA 中的当前 Windows 索引；现场转换和系统 TLS 安装不反向调用 loader。

```mermaid
flowchart LR
    EMU["仿真读取 TEB 的 TLS 指针"] --> REDIRECT["TEB 字节改道"]
    REDIRECT --> VIEW["本线程 GUEST 指针表"]
    VIEW --> ZERO["槽 0"]
    VIEW --> INDEX["主 EXE 实际模块索引项"]
    ZERO --> BLOCK["同一个 GUEST TLS 数据块"]
    INDEX --> BLOCK
    VIEW --> OTHER["其它表项：GUEST 原表当前指针值"]
    GN["GUEST 原生 API / loader / 异常"] --> GS["GUEST TLS 原表"]
    GS --> BLOCK
    HN["HOST / Python hook / 后端"] --> HS["HOST TLS 表"]
    HS --> HB["HOST TLS 数据块"]
```

| 适用范围 | 寻址规则 / 禁止事项 |
|---|---|
| 带静态 TLS 的受管主 EXE | 提供槽 0 别名，指向 GUEST 环境中该映像的实际模块数据块 |
| DLL、raw、无 TLS directory 的映像 | 不建立主 EXE 别名 |
| PE32 | TEB32 +0x2c，4 字节表项；切入 AMD64 不新增样本静态 TLS，TEB64 保持本端视图 |
| PE64 | TEB64 +0x58，8 字节表项 |
| 仿真访问 | 改道读取表指针；后续访问同一真实数据块 |
| GUEST 原生代码 / loader / 异常分派 | 使用已安装的 GUEST TLS 原表；仿真别名不承诺改写原生槽 0 读取 |
| HOST / Python hook / 后端 | 使用 HOST TLS；准备 GUEST 仿真视图时显式访问 GUEST 已有环境 |
| 明确不修改 | 样本指令、_tls_index、模板、数据块内容、初始化 guard/epoch；不把仿真别名表安装为任何端的系统 TLS 原表 |
| 取指归属 | 普通模块及保留真实 X 的映像仍按 [memory](memory/access.md#取指归属判定)执行 |

```mermaid
flowchart TD
    EDGE["runtime_execute 内部循环：每次 uc->vm_start 前<br/>HOST、无项目锁、非 VEH"] --> PREP["runtime_tls_prepare"]
    PREP --> MAIN{"runtime_main_tls_index_address 非 0？"}
    MAIN -->|否，不建立别名| VM
    MAIN -->|是| TABLE["取得 GUEST 原表当前地址<br/>有效范围与实际模块索引"]
    TABLE --> ROOT{"guest 已显式改写 root？"}
    ROOT -->|是：保持改写| VM
    ROOT -->|否| FILL["准备完整当前 GUEST 表与主 EXE 别名<br/>扩容时 previous 串联旧分配"]
    FILL --> VM
    FILL -->|实际分配失败| FATAL["common：发现处写 runtime-fault.log 后终止<br/>不交付残缺视图"]
    DETACH["本线程 DLL_THREAD_DETACH → runtime_thread_detach"] --> FREE["锁外沿 previous 释放全部自有表<br/>不释放两端原表、被引用的数据块或 guest 指针"]
```

| 生命周期 / 边界 | 契约与依据 |
|---|---|
| GUEST 原表更换或表项更新 | 下一次准备使用当前结果；不保存初始化快照，不以 DLL 装载通知代替 TLS 初始化完成 |
| 有效表项范围 | 由实际平台 TLS vector 布局取得；不猜固定 64 项、不截断到样本索引、不枚举 PE 目录推导容量；见 [Windows 布局依据](../../windows.md#静态-tls-表与所有权) |
| 公开停止、重新 run、Uc 关闭 | 不释放线程视图，不重新初始化 TLS 数据 |
| 后续 TLS 通知 / CRT 析构 | 复用本线程 Uc；此前 Uc 已关闭则在实际接入时重新取得；不注册替代析构列表、不提前调用 _cexit，见 [CRT exit](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/exit-exit-exit) |
| 旧表地址仍被代码缓存 | 保留旧分配至线程 detach；保证既有模块项仍可读取，不承诺包含后来新增项；见 [Microsoft /GT](https://learn.microsoft.com/en-us/cpp/build/reference/gt-support-fiber-safe-thread-local-storage) |
| raw 关闭 | 不清除存活主 EXE 的索引描述；后续本线程 Uc 仍可借用原视图 |
| 访问与同步 | 别名表只由本线程准备和使用；采集系统原表用实际系统 TLS 锁，与原生装载更新同步，不另建后端全局锁；不另取动态 TLS 索引 |
| 数据块回收 | 归所属环境原所有者；别名表只借用数据，不接管回收；进程退出沿系统回收 |

## 状态、所有权与期限

### 后端 TLS 定位

用途：两端系统 TLS 数据块、动态 TLS 保持隔离；执行、handler 和日志仍按需要访问同一份后端线程元数据。HOST/GUEST 各自持有隔离的系统 TLS 数据块和动态 TLS 环境；同一真实线程不表示两端共享这些状态。受管主 EXE 的静态 TLS 寻址视图只在 GUEST 端建立，归[静态 TLS 寻址视图](#静态-tls-寻址视图)。不以 Fiber 替换这项环境交接。

```mermaid
flowchart LR
    H["HOST 系统 TLS vector"] --> HB["HOST 后端模块 TLS 块<br/>本线程自用状态：日志句柄、环境保存值、视图、调用记录"]
    G["GUEST 系统 TLS vector"] --> GB["GUEST 后端模块 TLS 块<br/>模板初值块；common_host_tls_slot 保存 HOST 块地址"]
    GB -.-> HB
    H --> HO["HOST 其它模块 TLS / 动态 TLS"]
    G --> GO["GUEST 其它模块 TLS / 动态 TLS"]
    READ["GUEST / C64 消费者<br/>common_thread_tls + HOST 字段布局"] --> HB
```

基础定位的完整声明与字段生命周期归 [common 后端 TLS 基础定位](../L1-common/core.md#tls-定位声明)。runtime 不重复声明或持有该槽；配对建立代码写入 common 的定位槽，并在 TLS 块的 record 字段写入本线程全局记录指针。

| 定位步骤 / 数据 | 生产者、消费者与有效期 |
|---|---|
| 定位槽 `common_host_tls_slot` | 每端模块 TLS 块中的 common 变量；配对建立时由 `context_env_open` 写入本线程 HOST 块地址；0 表示尚未配对；执行开始、停止及返回不改写；随各自 TLS 块回收 |
| 当前模块 TLS 块 | 按当前真实线程 TEB 的实际 TLS vector 与后端模块索引定位；不按 TID 查全局表 |
| HOST 字段偏移 | 来自 HOST 编译布局；所属模块提供其权威字段的偏移。只读布局事实不保存第二份 Uc、句柄或业务值 |
| HOST 消费 | 可直接使用 `runtime_host_tls_block`；Uc 槽与身份信息经块内 `record` 指针读取全局线程记录 |
| GUEST 消费 | 经 `common_thread_tls()` 与 HOST 字段偏移借用所需 state；不将 GUEST 同名块当作权威值 |
| PE32 内嵌 AMD64 | 按实际 WoW64 TEB 关系定位后端模块 TLS 块，再按统一内部指针与布局访问；系统 TEB/TLS 定位在外部布局边界处理，不假定两种系统 TLS 表相同 |
| 派生消费 | 缓存登记在全局线程记录的 cache 字段（[cache](memory/cache.md#跨实例变更与所有权)）；call_state 与 syscall_state 只由 HOST 读写，不经 GUEST 定位；各模块唯一维护自己的字段 |
| 关闭与线程回收 | Uc 关闭由各模块释放所属资源并清引用；线程日志及环境仍按线程期限保留。回收 HOST 块前结束 GUEST 对它的借用；GUEST 不释放指向的 HOST 块 |

本定位只提供后端自有数据地址，不共享两端系统表或其它模块数据块，不另建线程资源聚合结构。模块索引及数据块寻址依据 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)，WoW64 关系见 [Windows 平台依据](../../windows.md#跨模式执行与-wow64)。

### 线程状态与交接接口

runtime 在全局线程记录中持有唯一 Uc 槽与跨线程身份索引，在本线程 HOST 后端 TLS 持有只供本线程使用的环境、视图与调用记录，直接参与[首次线程接入与资源回收](#首次线程接入与资源回收)和[线程登记与回收](#线程登记与回收)流程。状态与接口的归属如下：

| 状态 / 接口 | 权威存储与写者 | 读者与期限 |
|---|---|---|
| `runtime_thread_record_t` 与身份链 | 配对建立发布、解除配对摘链；身份叶锁保护记录链及 Uc 槽 | `runtime_thread_cpu` 按对象身份定位；系统 TLS 更新借用 `host_tls`/`teb`；期限覆盖配对，不依赖 Uc |
| `runtime_thread_uc` | 全局记录字段；Uc 建立时写入，关闭或线程回收时清除 | 本线程执行经 `record->runtime_thread_uc` 读取；GUEST 经 `common_thread_tls()->record` 读取；停止、返回不改写 |
| 缓存登记节点 `cache` | 全局记录字段，cache 叶锁保护；`runtime_cache_attach` 发布，`runtime_cache_detach` 撤销 | 其它线程发布事件时遍历；见 [cache](memory/cache.md#跨实例变更与所有权) |
| `runtime_tls_view` | `runtime_host_tls_t.runtime_tls_view` 字段；`runtime_tls_prepare` 写 `allocation`/`capacity` 并准备 `root`，仿真 TEB 访问按 guest 显式写入更新 `root` | 仿真寻址读取 `root`；跨公开停止及 Uc 关闭保留，DLL_THREAD_DETACH 释放自有表链 |
| `runtime_thread_host_stack_allocation` | `runtime_host_tls_t.runtime_thread_host_stack_allocation` 字段；`runtime_thread_open` 取得 HOST 栈时写入 | 仅本线程 DLL_THREAD_DETACH 资源回收读取并配对释放；公开 Uc 关闭不释放 |
| `context_tls_retired_vectors` | HOST 块中唯一链头；context 在隐藏端表替换时入链，解除配对时释放表与节点 | 只拥有保留旧表，数据块按当前两端根归属；见 [context](context/context.md#tls-同步与分配责任) |
| 配对环境与 TEB/TLS/栈视图 | 配对建立时写入各端保存字段，归 [context](context/context.md#线程环境字段) | 随环境切换保存、安装；按线程期限保留，不归本页 Uc 资源 |

不另存“当前执行”或“当前日志状态”的定位。线程 ID 直接取自当前真实线程；日志 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，TEB 字段归 [context](context/context.md#线程环境字段)。日志句柄由 common 持有，线程接入和 detach 只触发取得和关闭，不复制它们的状态。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_thread_open` 取得线程资源失败 | 在发现处沿 [common 致命终止](../L1-common/trace.md#致命终止)写诊断日志后终止；不返回部分资源 |
| 配对建立取得自有身份句柄失败 | 沿 common 后端诊断日志记录后终止，不发布部分配对 |
| 解除配对关闭自有身份句柄失败 | 在系统锁及身份叶锁之外沿 common 后端诊断日志记录后终止；不关闭样本句柄 |
| `runtime_tls_prepare` 自有表分配失败 | 发现处写 `runtime-fault.log` 后终止，不交付残缺视图（[含准备流程](#静态-tls-寻址视图)） |
| 首次线程接入取得自有 HOST 栈失败 | 沿 common 致命边界处理；原 Windows GUEST 栈归系统，不进入自有释放路径 |
| 无公开调用方的执行意外返回 | 向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
| 样本输入句柄无效等请求错误 | 交原 Windows Get/Set 消费，不作为后端自有资源失败 |
| 进程退出 / TerminateThread | 沿 Windows 原行为，不补线程扫描 |
