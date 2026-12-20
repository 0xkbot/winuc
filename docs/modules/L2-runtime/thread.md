# thread：唯一 Uc、线程身份与线程环境

所属：[runtime 模块](runtime.md)。实现归 `src/backend/runtime/thread.c`，公共声明归 `runtime.h`，runtime 内部共享声明归 `runtime_int.h`；文件私有声明随对应接口定义。

本篇定义 runtime 的线程接入、唯一 Uc 与身份索引、HOST 自有栈、GUEST 静态 TLS 寻址及线程退出回收的目标契约。HOST 后端块的基础定位和日志存储归 common；runtime 使用该定位访问自己的唯一 Uc、环境与身份字段，不建立另一套线程状态层。

## 用途

Windows 接管实例中，每个真实线程只有一个存活的 Uc，并与一对 HOST/GUEST 环境配对。身份句柄、唯一 Uc 槽、Suspend 保存的 HOST 系统现场和缓存登记节点放在同一条全局线程记录中；线程环境、调用记录和视图仍由 HOST 后端模块 TLS 块持有。执行开始、停止和返回不改变配对，Windows 的真实 callback 复用同一 Uc。Uc 关闭后记录及环境继续保留，到真实线程解除配对时才摘链释放。

- 全局线程记录挂进程期链，链由叶锁保护；本线程经 TLS 块中的记录指针直接取得自己那一条，其他线程经对象身份比较定位目标记录。TLS 块以 HOST 后端模块 TLS 为权威，GUEST 仅按[后端 TLS 定位](#后端-tls-定位)借用；样本与宿主模块按系统索引使用不同 TLS 数据块，其他 DLL 共用系统环境。资源归属直接使用 Uc 或所属模块 TLS，不保留统一实例中转。
- 首次线程接入只发生在尚无 Uc 的真实线程首次受管 NX；已有 Uc 的 Windows callback 直接复用，不重新进入首次接入。
- 线程环境字段（栈边界、错误值及异常环境）的保存与安装归 [context](context/context.md#线程环境字段)；执行入口与宿主续行归 [execute](execute.md#执行入口与宿主续行)；Uc 自有资源的关闭顺序归 [execute 实例关闭](execute.md#实例关闭)。

相关文档：[runtime](runtime.md)、[context](context/context.md)、[execute](execute.md)、[trace](../L1-common/trace.md#职责与输出)。

## 类型与接口

### 线程资源与身份公共声明

```c
/* 本真实线程在 VEH 外调用，调用时不持项目锁；取得实际需要的线程资源，后续复用。
 * 同步取得资源，可等待系统分配或日志 IO；取得方按本节线程期限负责回收。
 * 尚无配对（common_host_tls_slot 为 0）时调用 context_env_open(CONTEXT_ENV_ORIGIN_GUEST)：
 * 保留当前 GUEST 的非 TLS 环境，建立 HOST 必要初值、线程记录和唯一后端定位槽。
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
/* 当前真实线程，HOST、无项目锁、非 VEH；在每次 vm_start 前调用。
 * 主 EXE 索引地址非 0、allocation 为空且 root_written=false 时，建立一次样本表：
 * 读取 AddressOfIndex 中的 DWORD n 及真实 TEB 当前原表的第 n 项，
 * 按样本 PE 表项宽度取得 ((uint64_t)n + 1) 项清零数组，槽 0 和槽 n 写入同一样本块。
 * 后续调用不复制整表、不扩容、不重新初始化数据块；保留 guest 显式根值。
 * 数组来自 common 私有堆，元素只借用 Windows 模块块；不取得系统 TLS 锁、不修改真实根。
 * 可以等待实际存储分配；失败沿 common 致命边界，不交付部分视图。 */
void runtime_tls_prepare(void);
```

```c
/* runtime_int.h；配对建立时发布，解除配对时摘链；Uc 关闭不删除记录。
 * 身份叶锁保护链和 Uc 槽；缓存字段按 cache 模块的叶锁契约访问。
 * 本线程经 TLS 块 record 指针取得，不保存第二份 Uc，也不为系统 TLS 更新保存地址。
 * Suspend/Resume 在身份锁外读写暂停现场；样本负责这些调用及目标生命周期的同步，
 * 身份锁不保护样本操作顺序，不跨原 Windows 调用或现场安装持有。 */
typedef struct runtime_thread_record {
    uint64_t identity_handle;    /* 配对取得的真实当前线程句柄；解除配对摘链后锁外关闭。 */
    uc_engine * UC_HOST_PTR runtime_thread_uc;   /* 唯一 Uc 权威槽；Uc 建立写入，关闭或线程回收清除；执行开始/停止/返回不改写。 */
    /* 首次需要保存暂停 HOST 现场时从 common 私有堆取得，按实际目标系统格式及
     * g_context_size 初始化；可容纳本次恢复所需的 CPU/XSTATE 与调试组。
     * allocation 拥有原分配，context 借用其中 InitializeContext2 定位的 CONTEXT。
     * 配对建立时两指针为空；分配及布局初始化均在身份锁外完成。
     * Suspend 捕获后写入现场，Resume 安装后该次内容结束使用；存储留待后续复用。
     * 不按指针值推断系统挂起状态或次数；Uc 关闭保留，解除配对在锁外释放 allocation。 */
    void * UC_HOST_PTR suspended_host_allocation;
    void * UC_HOST_PTR suspended_host_context;
    struct runtime_thread_record * UC_HOST_PTR next; /* 身份链指针，身份叶锁内维护；仅借用各线程记录。 */
    runtime_cache_registration_t cache;      /* 缓存登记节点；cache 叶锁保护，见 [cache](memory/cache.md#缓存事件与登记内部声明)。 */
} runtime_thread_record_t;
/* runtime_int.h：调用方在当前 HOST 或 GUEST 中按统一内部接口访问，且不得持项目锁或位于 VEH 中。
 * 线程 handler 用本接口定位目标记录及其中的唯一 Uc、暂停 HOST 现场；Get/Set 在原调用成功后查询。
 * 本线程执行直接读 TLS 块 record->runtime_thread_uc，不查索引。
 * handle 是目标线程的完整句柄值，只在本次调用中借用。
 * 按线程对象身份查全局线程记录，返回记录的借用指针；未配对返回 NULL，记录的 Uc 槽仍可为空。
 * 可能等待身份叶锁，不等待目标线程完成执行；只定位，不读写目标 CPU；调用方可在本次上下文中按目标数据布局普通读写，不执行目标 Uc。
 * 身份叶锁只保护定位，返回后由样本维持同步及生命周期，不延长对象寿命。 */
runtime_thread_record_t * runtime_thread_find(uint64_t handle);
```

### TLS 视图与注销内部声明

```c
/* runtime_int.h；唯一实例在 runtime_host_tls_t 内，仅本线程访问，无新增锁。 */
typedef struct runtime_tls_view {
    /* common 私有堆取得的固定样本数组，线程 detach 释放。
     * 长度为样本实际索引 n + 1，表项按 PE32 的 4 字节或 PE64 的 8 字节排列。
     * 槽 0 和槽 n 只借用同一个 Windows 样本数据块；其余项清零，不表示其他模块。 */
    void * UC_HOST_PTR allocation;
    /* 仿真 TEB 可见根，默认指向 allocation；guest 可显式改写，包括写入 0。
     * 自定义地址只借用，不转移所有权。 */
    gaddr_t root;
    /* 区分尚未建立默认视图与 guest 已显式写入根值，后续 prepare 不覆盖。 */
    bool root_written;
} runtime_tls_view_t;
/* prepare 建立 allocation 和默认 root，仿真 TEB 写入更新 root 并置 root_written。
 * 跨停止、继续及 Uc 关闭保留，线程 detach 仅释放 allocation。
 * 不以 root 的数值推断是否显式写入，也不释放 root 指向的 guest 自有对象。 */
```

```c
/* 本线程可在当前 HOST 或 GUEST 上下文的 VEH 外调用，调用时不持项目锁。
 * Uc 关闭或线程回收在清除权威槽、释放 Uc 前调用本函数。
 * 身份叶锁内清空全局线程记录的 Uc 槽；不摘链，不关闭配对取得的身份句柄。
 * GUEST 经 common_thread_tls() 取得同一记录，不为注销切换上下文。
 * 本函数不运行 Uc，也不操作 TB/TLB；真实线程退出沿原 Windows 调用帧继续。
 * 返回后身份查询仍可取得记录，其中 Uc 槽为 NULL；本线程后续 Uc 复用原记录。
 * 无资源分配、释放或失败返回。 */
void runtime_thread_unregister(void);
```

### 线程自有 HOST 栈声明

```c
/* runtime/thread.c 字段 runtime_host_tls_t.runtime_thread_host_stack_allocation。
 * VEH 外的 runtime_thread_open 取得 HOST 栈时，从系统分配结果写入实际 reservation 基址；
 * 未取得自有 HOST 栈时为 0。仅本线程 DLL_THREAD_DETACH 资源回收路径读取并配对释放。
 * 公开 Uc 关闭不释放此栈，GUEST 不取得所有权，不另保存原 Windows GUEST 栈的释放地址。 */
```

### 线程身份索引

用途：将 Get/Set 调用方提供的真实线程句柄按对象身份关联到已登记线程的唯一 Uc。身份比较消费 common 已有的私有 NtCompareObjects 职责；不按句柄数值相等判断，也不通过 GetThreadId 增加样本句柄的查询权限前提。

身份查询返回同一条线程记录，handler 从中取得唯一 Uc 或暂停 HOST 现场，不再另设只返回 Uc 的查询接口。Uc 中的 GUEST 逻辑 CPU 不等于目标真实线程执行 HOST 后端时的系统现场。Get/Set handler 直接读写前者；Suspend 原调用成功后，先采集已暂停目标的 HOST CONTEXT，保存到记录的 `suspended_host_context`，再安装 Uc 表示的 GUEST 现场及环境；Resume 从记录恢复 HOST 现场及环境，再调用原入口。暂停现场包括实际恢复需要的整数、控制、段、浮点/XSTATE 和硬件调试寄存器，不受普通函数 ABI 非易失寄存器范围限制。栈边界、错误值及异常环境仍使用目标既有 context 字段，不在身份记录中再存一套环境，见[线程职责](handler/thread.md#线程职责)。

GetThreadContext 需要 THREAD_GET_CONTEXT，SetThreadContext 需要 THREAD_SET_CONTEXT，而 GetThreadId 需要 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION；因此前两者的合法输入不保证满足线程 ID 查询条件。本次绑定的原 Get/Set 先消费请求，权限或参数失败直接返回原错误；成功后 handler 才通过身份匹配定位 Uc，执行自定义 CPU 任务。身份匹配只用于关联，不取代原调用，也不增加权限预查。依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext)、[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext)、[GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid)。对象比较的公开职责见 [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles)；该 Win32 接口的公开说明不替代私有 NT 入口的精确结果分类，也不作为新增公共调用入口。

```c
/* 全局线程记录的唯一身份链与叶锁，归 runtime/thread.c。
 * 身份叶锁内只定位/维护记录及 Uc 槽，不访问 guest 内容或分配释放资源。 */
static runtime_thread_record_t * thread_record_head;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;

/* runtime_int.h 内部协作，无新增公开 C 导出。
 * 本线程在 HOST 的 VEH 外调用，调用时不持项目锁；配对记录已发布。
 * 身份叶锁内写入唯一 Uc 槽；记录借用 uc 至 unregister，资源所有权仍归原取得方。
 * 不重建记录或身份句柄，不执行或挂起目标 Uc。
 * 可能等待身份叶锁；无资源分配或失败返回。 */
void runtime_thread_register(uc_engine * uc);
/* runtime_int.h 内部协作；后端镜像 DllMain 的 DLL_THREAD_DETACH 转发入口，VEH 外、无项目锁。
 * 一律经 common_thread_tls() 取本线程 TLS 块与记录，不直接访问 HOST 编译版本的 TLS 变量。
 * 清除 Uc 槽及缓存登记；释放线程创建且无公开调用方的 Uc、自有 HOST 栈和日志。
 * 本线程门出口消费者结束后，以 common_free 释放 syscall_gates.frames；匹配记录不占样本栈。
 * 样本 TLS 载体后于后端装载，其线程通知先完成；本入口结束自有消费者后仅释放样本表 allocation。
 * 最后调用 context_env_close：摘链，锁外释放暂停现场存储、关闭身份句柄和释放记录，清唯一定位槽。
 * 真实系统 TLS 原表及模块块继续交 Windows 回收，不恢复 origin、不执行 GUEST、不取消调用。
 * 后端镜像 DllMain 只转交 DLL_THREAD_DETACH；其余 reason 沿 Unicorn 原处理。 */
void runtime_thread_detach(void);
```

配对建立时使用 [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) 将当前线程伪句柄转为自有真实句柄：源、目标均为本进程，不继承，使用 DUPLICATE_SAME_ACCESS。该句柄独立于样本句柄，解除配对后在身份叶锁之外关闭；Uc 注销不关闭它。

### 后端线程 TLS 统一布局

`runtime_host_tls_t` 是项目自有的后端每线程元数据结构，实例 `runtime_host_tls_block` 位于 HOST 后端模块的静态 TLS 数据块中。它持有日志、线程记录指针、环境保存值、仿真视图及调用状态；不是 Windows TLS 指针表，也不新增线程环境或执行实例。结构定义在 `runtime_int.h`，字段按承载 ABI 的内部布局声明。

HOST 直接访问该对象；GUEST 与 PE32 内嵌 AMD64 经 `common_thread_tls()` 加 `offsetof(runtime_host_tls_t, 字段)` 借用同一对象（偏移来自同一承载布局；内嵌 AMD64 用显式4字节指针字段，不采用默认8字节解释）。嵌入 AMD64 编译单元只包含定义，不定义线程变量，不产生 `.tls` 节。Windows 维护唯一系统模块块；身份、唯一 Uc 槽和缓存登记只在全局线程记录中持有，不保存系统更新使用的跨线程 TLS 地址。

```c
/* runtime_int.h；HOST 承载版本在 runtime/thread.c 唯一定义变量 runtime_host_tls_block。
 * 首字段为 common_host_tls_t（common.h，含 thread_log_file）；其余字段归各模块所有。 */
typedef struct runtime_host_tls {
    common_host_tls_t common;                        /* 块首：thread_log_file 归 trace；common 经 common_thread_tls 访问 */
    runtime_thread_record_t * UC_HOST_PTR record;        /* 本线程全局线程记录指针；配对建立时写 */
    runtime_tls_view_t runtime_tls_view;             /* thread：静态 TLS 寻址视图 */
    gaddr_t runtime_thread_host_stack_allocation;    /* thread：线程自有 HOST 栈分配基址 */
    context_thread_env_t context;                    /* context：两端线程环境保存值、续行槽与 NX 输入，类型见 context 的线程环境保存值声明 */
    call_state_t call;                               /* call：仅 HOST 读写 */
    syscall_state_t syscall;                         /* syscall：仅 HOST 读写 */
    runtime_syscall_gate_stack_t syscall_gates;      /* syscall：线程 TLS 调用/返回匹配队列；HOST 扩容，GUEST 返回消费，detach 释放数组，见 syscall 的原生门代码与返回出口 */
} runtime_host_tls_t;

/* runtime/thread.c 的 HOST 承载版本唯一定义；与上述完整布局使用同源头。 */
extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

## 执行流程

### 首次线程接入与资源回收

首次接入指本真实线程尚未取得 Uc 时的受管 NX。当前后端模块已由 Windows 装载，其本线程模块 TLS 可按当前 TEB 的模块索引访问；common 的 `common_host_tls_slot` 是配对环境建立后写入 HOST 后端块地址的定位槽，尚未写入该槽（值为 0）不表示当前模块 TLS 不存在。模块 TLS 的索引与数据区关系见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。

VEH 在改写系统恢复现场之前，将本次 HOST 导入所需的原 CPU 值、原有效组及 XSTATE 有效范围保存到当前模块 TLS 的[单次 NX 输入存储](context/context.md#nx-交接)。保存只消费本次 Windows 输入，不在 VEH 中取得资源、持锁、创建或运行 Uc。回调约束见 [VEH](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)，系统输入类型见 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers)。本流程不将原 EXCEPTION_POINTERS 或 CONTEXT 指针保留为跨 landing 的输入依据。

landing 在 VEH 外取得真正需要的 HOST 资源、建立非 TLS 配对环境和唯一定位槽，由首次 HOST 入口原地消费同一后端模块块中的必要输入。不移动输入、不复制整块系统 TLS，也不增加移交完成标记。首次 HOST 建立唯一 Uc 后，只按原有效组及本次源 ABI 合入输入；来源缺席组依 CPU 初态和[CONTEXT 转换规则](context/context.md#系统布局与复制)处理，不伪造完整来源现场。

```mermaid
flowchart TD
    NX["尚无 Uc 的真实线程首次受管 NX"] --> INPUT["VEH：当前已加载模块 TLS<br/>保存原必要 CPU 值与有效组，随后改写恢复落点"]
    INPUT --> ROOT["VEH 外 runtime_thread_open<br/>取得 HOST 栈和实际线程资源<br/>context_env_open(ORIGIN_GUEST)：建立 HOST 非 TLS 环境，写唯一定位槽"]
    ROOT --> SWITCH["context_transfer：安装首次 HOST 现场和独立环境<br/>WoW64 直接进入 HOST x86 入口"]

    SWITCH --> UC["HOST：取得本线程唯一 Uc<br/>按源有效组消费首次 GUEST 输入"]
    UC --> REGISTER["runtime_thread_register<br/>在已有配对记录中关联唯一 Uc"]
    REGISTER --> CORE["原 UC 执行核心：uc_emu_start_internal<br/>沿用执行限制及正常收尾"]
    CORE --> EXEC["runtime_execute：同一执行循环"]
    DETACH["本线程 DLL_THREAD_DETACH → runtime_thread_detach"] --> FREE["清除 Uc 和缓存登记，结束自有资源消费者<br/>释放固定样本表，context_env_close 摘链<br/>系统 TLS 交 Windows 最终回收<br/>公开 Uc 仍由其调用方关闭"]
```

已有 Uc 的真实 Windows callback 复用该 Uc，不再次创建 Uc 或取得首个 Uc 的资源。若当前仍有实际 HOST 续行，恢复该帧；若公开执行已经返回且续行槽为空，建立本次真实 HOST 调用帧，复用既有线程资源和 Uc，再进入原执行核心。是否已有 Uc 由唯一 runtime_thread_uc 槽直接表达，不能用 HOST 续行槽为空代替这个判断。首次接入只取得本线程实际需要的资源；失败及无公开调用方的执行意外返回见[线程登记与回收](#线程登记与回收)。

### 线程资源取得接口

runtime_thread_open 使用 runtime 的既有权威槽及本模块现场能力，取得本线程实际需要的资源；按原线程接入时点触发 common 日志资源取得，文件与句柄存储仍归 common。线程日志的完整 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，环境保存范围归 [context](context/context.md#线程环境字段)。

### 线程自有 HOST 栈

新真实线程首次接入所取得的 HOST 栈归 runtime 的本线程模块 TLS，独立于 Uc 自有样本栈和 Windows 原 GUEST 栈；取得声明见[本页线程自有 HOST 栈声明](#线程自有-host-栈声明)。取得方只为最终释放保留实际 allocation base；StackBase、即时 StackLimit 等环境字段由所属端的[环境保存布局](context/context.md#线程环境字段)维护，不保存整份 INITIAL_TEB 或第二份栈边界快照。

实际需要取得自有执行栈时，在取得位置直接调用 RtlCreateUserStack，取得方按对应 RtlFreeUserStack 释放。初始 StackBase、StackLimit、StackAllocationBase 来自系统结果，最后一项对应 DeallocationStack；后续增长和即时 StackLimit 交 Windows。资源生命周期归 [runtime 线程登记与回收](#线程登记与回收)。

Uc 实际取得的样本栈由 [runtime 实例关闭](execute.md#实例关闭)释放；线程自有 HOST 栈按线程期限释放。Windows 原 GUEST 栈只借用，不进入任一自有栈释放路径。

目标 TEB 安装后到系统完成 CPU/SP 安装之间，只执行现场恢复必需的 ABI 指令及系统 stub，不运行普通 C 业务或其它 API。安装实际返回时恢复来源环境，在发现处按 [common 致命终止](../L1-common/trace.md#致命终止)写后端诊断日志并终止。

### 线程登记与回收

`context_env_open` 建立配对时取得身份句柄并发布唯一线程记录。公开构造或首次线程接入建立 Uc 后，由 `runtime_thread_register` 在身份叶锁内写入该记录的 `runtime_thread_uc`；不复制 Uc。查询经 `runtime_thread_find` 按对象身份匹配并借用同一记录；handler 在释放身份叶锁后读取唯一 Uc 槽及所需暂停现场，进行转换和目标 CPU 读写。比较结果按实际系统语义消费，不把私有 NtCompareObjects 的全部非零值归并为“未登记”或后端致命失败。样本输入句柄无效等实际请求错误交原 Windows Get/Set 消费；不通过后端身份取得错误替代原 API 结果。后端自有身份句柄的取得、关闭失败才属于本节资源失败边界，实际后端失败沿 [common 致命终止](../L1-common/trace.md#致命终止)。

| 时点 / 调用方 | 动作与所有权 | 同步及失败边界 |
|---|---|---|
| 公开构造（初始化线程） | 后端初始化时已由 InitOnce 建立配对及记录（origin HOST）；`runtime_init` 取得本线程唯一 Uc，调用 `runtime_thread_register` 发布到记录；由公开调用方关闭 | 不创建线程根的第二份 Uc；登记不复制 Uc |
| 其它线程公开构造 | `common_host_tls_slot` 为 0 时，由 `context_env_open(CONTEXT_ENV_ORIGIN_HOST)` 建立配对及记录；随后同上一行 | 每线程一次配对，线程期限 |
| 新线程首次受管 NX | VEH 外 `runtime_thread_open` 取得线程自有 HOST 栈，`context_env_open(CONTEXT_ENV_ORIGIN_GUEST)` 配对及发布记录；准备首次 HOST 现场，同一 context_transfer 安装独立环境，HOST 入口建立并登记唯一 Uc，进入原 UC 核心 | 原 Windows GUEST 栈归系统；取得失败沿 common 致命边界 |
| 已有 Uc 的 callback / 普通 callback / 停止 / 执行返回及继续 | 直接复用记录中的 Uc，保留同一登记 | 不发布临时执行绑定 |
| 跨线程 Get/Set | 原调用成功后，`runtime_thread_find` 按对象身份匹配记录，handler 读取唯一 Uc 槽；停止期间仍可查询 | 样本负责同步及生命周期；尚无 Uc 时返回原调用结果；见 [线程控制](handler/thread.md#线程控制) |
| 跨线程 Suspend/Resume | 同一身份记录保存暂停前 HOST CONTEXT；Suspend 捕获后安装 GUEST，Resume 从记录恢复 HOST，包含硬件调试组；非 CPU 环境复用目标 context 字段 | 身份锁仅用于定位，现场处理在锁外；样本负责调用同步与有效期，不另设挂起计数或调度 |
| 记录插入、移除、定位 | 身份叶锁只保护记录链、身份字段和 Uc 槽；系统 TLS 不使用该记录 | 身份叶锁内不运行 Uc、不切域、不访问 guest 内容或调用分配 API；配对环境及资源取得在锁外 |
| Uc 关闭 | `runtime_thread_unregister` 清记录 Uc 槽，撤销缓存登记后才释放 Uc；其它所属资源由 runtime_close 释放 | 保留记录、身份句柄、暂停现场存储、线程日志、配对环境及固定样本表；系统 TLS 仍由 Windows 维护 |
| 日志资源取得与释放 | 线程接入和 detach 在原时点触发 common 取得或关闭日志 | 句柄唯一存储及 IO 归 common，见 [trace](../L1-common/trace.md#职责与输出) |
| DLL_THREAD_DETACH（`runtime_thread_detach`） | 经 `common_thread_tls()` 取块与记录；清 Uc/缓存登记，释放线程创建且无公开调用方的 Uc、自有 HOST 栈和日志；门出口消费者结束后释放 syscall_gates.frames；样本通知及自有消费者结束后仅释放固定样本表 allocation，再由 `context_env_close` 摘链并锁外释放暂停现场存储、关闭身份句柄、释放记录 | 公开 Uc 不转移所有权；不恢复 origin，系统 TLS 原表及模块块交 Windows 最终回收 |
| 无公开调用方的执行意外返回 | 向已建立的 `runtime-fault.log` 写实际 uc_err 和原因，再终止 | 记录与终止见 [common](../L1-common/trace.md#致命终止) |
| 进程退出 / TerminateThread | 沿 Windows 原行为 | 不补线程扫描；通知边界见 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain) |

身份叶锁只保护记录链与身份字段，不运行 Uc、不访问 guest 内容、不切 ABI 或 HOST/GUEST。查询返回后的目标同步和使用期限仍由样本维持，不增加挂起、引用保护、权限预检或生命周期拒绝。

### 静态 TLS 寻址视图

用途是让受管主 EXE 的硬编码槽 0 和标准模块索引访问同一个系统样本数据块，同时保持 Python、后端及其他 DLL 的真实 TLS 行为。Windows 按模块索引维护各模块数据，依据见 [PE TLS 规范](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。runtime 不隔离所有模块，也不构造或同步第二套系统 TLS。

固定样本表只表示样本自身寻址，不镜像完整进程表。唯一存储是 `runtime_host_tls_t.runtime_tls_view`，完整声明见 [TLS 视图](#tls-视图与注销内部声明)。loader 成功登记样本载体后，交付 `runtime_main_tls_index_address`；runtime 直接读取该 VA 中的 DWORD 实际索引，不重新解析 PE、不调用 loader getter、不保存另一份索引或表容量。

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

| 生命周期 / 边界 | 契约 |
|---|---|
| 数据初始化 | 系统先登记载体并建立本线程样本块；prepare 只写指针，不复制模板或重置变量 |
| 系统原表扩容 | 后来 DLL 的更新由 Windows 完成；载体保留期间，固定样本表继续借用同一个样本模块块 |
| 访问与同步 | 数组和根值仅本线程准备、使用；不取得系统 TLS 锁，不增加后端全局锁 |
| 停止、继续、重新 run、Uc 关闭 | 保留数组及 guest 显式根值，不重新初始化 TLS 数据 |
| 后续 TLS 通知 / CRT 析构 | 复用本线程 Uc；此前 Uc 已关闭则按首次接入重新取得，不注册替代析构列表或提前调用 _cexit |
| 线程退出 | 载体后于后端装载；样本线程通知结束后，后端 detach 释放 allocation，系统继续释放模块块及原表；顺序依据见 [系统模块期限](../../windows/thread.md#模块索引与数据块的期限) |
| 进程退出 / 强制终止 | 沿 Windows 原行为，不补通知、扫描或析构 |

## 状态、所有权与期限

### 后端 TLS 定位

用途是让 HOST/GUEST 的执行、handler 和日志访问同一份后端线程元数据。这里的 HOST 指后端模块及权威存储归属：当前执行在 GUEST 或已进入 x64 时，仍借用同一个模块块。TEB32/TEB64 则是系统架构视图，不能分别命名为 HOST TEB 与 GUEST TEB。Windows 系统表中的后端模块块只有一份，`common_host_tls_slot` 保存其内部 `runtime_host_tls_block` 的完整地址；它与样本模块块使用不同系统索引，不为两端分别建立模板块。样本寻址数组归[静态 TLS 寻址视图](#静态-tls-寻址视图)。

```mermaid
flowchart LR
    TEB["真实 TEB"] --> SYSTEM["Windows 系统 TLS 原表"]
    SYSTEM --> MODULE["后端模块块<br/>common 定位槽 + runtime_host_tls_block"]
    MODULE --> SLOT["common_host_tls_slot"]
    SLOT --> STATE["唯一后端元数据<br/>日志、记录定位、环境保存值、样本表、调用记录"]
    READ["HOST/GUEST/C64 消费者<br/>common_thread_tls + 字段偏移"] --> STATE
    SYSTEM --> SAMPLE["独立样本模块块"]
    SYSTEM --> OTHER["共享 DLL 模块块"]
```

基础定位的完整声明与字段生命周期归 [common 后端 TLS 基础定位](../L1-common/core.md#tls-定位声明)。runtime 不重复声明或持有该槽；配对建立代码写入 common 的定位槽，并在 TLS 块的 record 字段写入本线程全局记录指针。

| 定位步骤 / 数据 | 生产者、消费者与有效期 |
|---|---|
| 定位槽 `common_host_tls_slot` | 唯一后端模块块中的 common 独立变量；`context_env_open` 写本线程后端元数据地址，`context_env_close` 在消费者结束后清除；0 表示尚未配对 |
| 当前模块 TLS 块 | 按当前真实线程 TEB 的实际 TLS vector 与后端模块索引定位；不按 TID 查全局表 |
| HOST 字段偏移 | 来自 HOST 编译布局；所属模块提供其权威字段的偏移。只读布局事实不保存第二份 Uc、句柄或业务值 |
| HOST 消费 | 可直接使用 `runtime_host_tls_block`；Uc 槽与身份信息经块内 `record` 指针读取全局线程记录 |
| GUEST 消费 | 经 `common_thread_tls()` 与 HOST 字段偏移借用所需 state；不建立 GUEST 同名副本 |
| PE32 内嵌 AMD64 | 按实际 WoW64 TEB 关系定位后端模块 TLS 块，再按 PE32 字段宽度及偏移读取同一对象；系统 TEB/TLS 定位在外部布局边界处理，不假定两种系统 TLS 表相同 |
| 派生消费 | 缓存登记在全局线程记录的 cache 字段（[cache](memory/cache.md#跨实例变更与所有权)）；call_state 与 syscall_state 只由 HOST 读写，不经 GUEST 定位；各模块唯一维护自己的字段 |
| 关闭与线程回收 | Uc 关闭由各模块释放所属资源并清引用；线程日志及环境仍按线程期限保留。后端收尾结束定位借用；模块块由 Windows 回收，GUEST 不释放它 |

本定位只提供后端自有数据地址，不另建系统表或线程资源聚合结构；系统原表共用，模块数据按各自索引区分。模块索引及数据块寻址依据 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)，WoW64 关系见 [Windows 平台依据](../../windows/wow64.md#跨模式执行与-wow64)。

### 线程状态与交接接口

runtime 在全局线程记录中持有唯一 Uc 槽与跨线程身份索引，在归该真实线程所有的 HOST 后端 TLS 中持有环境、视图与调用记录，直接参与[首次线程接入与资源回收](#首次线程接入与资源回收)和[线程登记与回收](#线程登记与回收)流程。状态与接口的归属如下：

| 状态 / 接口 | 权威存储与写者 | 读者与期限 |
|---|---|---|
| `runtime_thread_record_t` 与身份链 | 配对建立发布、解除配对摘链；身份叶锁保护记录链及 Uc 槽 | `runtime_thread_find` 按对象身份定位；期限覆盖配对，不依赖 Uc |
| `runtime_thread_uc` | 全局记录字段；Uc 建立时写入，关闭或线程回收时清除 | 本线程执行经 `record->runtime_thread_uc` 读取；GUEST 经 `common_thread_tls()->record` 读取；停止、返回不改写 |
| `suspended_host_allocation` / `suspended_host_context` | 全局记录字段；首次需要时取得堆存储并以实际目标系统格式初始化，Suspend 采集 HOST CONTEXT 写入；索引锁外访问 | Resume 恢复实际 HOST 指令现场（含调试组）；内容捕获至对应安装消费有效，存储跨 Uc 关闭保留，解除配对锁外释放 allocation |
| 缓存登记节点 `cache` | 全局记录字段，cache 叶锁保护；`runtime_cache_attach` 发布，`runtime_cache_detach` 撤销 | 其它线程发布事件时遍历；见 [cache](memory/cache.md#跨实例变更与所有权) |
| `runtime_tls_view` | `runtime_host_tls_t.runtime_tls_view` 字段；`runtime_tls_prepare` 一次建立 `allocation` 和默认 `root`；仿真 TEB 写入更新 `root` 与 `root_written` | 仿真寻址读取 `root`；跨公开停止及 Uc 关闭保留，DLL_THREAD_DETACH 仅释放 allocation |
| `runtime_thread_host_stack_allocation` | `runtime_host_tls_t.runtime_thread_host_stack_allocation` 字段；`runtime_thread_open` 取得 HOST 栈时写入 | 仅本线程 DLL_THREAD_DETACH 资源回收读取并配对释放；公开 Uc 关闭不释放 |
| 配对非 TLS 环境与栈视图 | 配对建立时写入各端保存字段，归 [context](context/context.md#线程环境字段) | 随环境切换保存、安装；按线程期限保留，不归本页 Uc 资源 |

不另存“当前执行”或“当前日志状态”的定位。线程 ID 直接取自当前真实线程；日志 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，TEB 字段归 [context](context/context.md#线程环境字段)。日志句柄由 common 持有，线程接入和 detach 只触发取得和关闭，不复制它们的状态。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_thread_open` 取得线程资源失败 | 在发现处沿 [common 致命终止](../L1-common/trace.md#致命终止)写诊断日志后终止；不返回部分资源 |
| 配对建立取得自有身份句柄失败 | 沿 common 后端诊断日志记录后终止，不发布部分配对 |
| 暂停 HOST 现场存储分配、系统采集或安装实际失败 | 在身份锁外沿 common 致命边界处理；不改为样本权限错误，也不增加恢复协议 |
| 解除配对关闭自有身份句柄失败 | 在身份叶锁之外沿 common 后端诊断日志记录后终止；不关闭样本句柄 |
| `runtime_tls_prepare` 自有表分配失败 | 发现处写 `runtime-fault.log` 后终止，不交付残缺视图（[含准备流程](#静态-tls-寻址视图)） |
| 首次线程接入取得自有 HOST 栈失败 | 沿 common 致命边界处理；原 Windows GUEST 栈归系统，不进入自有释放路径 |
| 无公开调用方的执行意外返回 | 向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
| 样本输入句柄无效等请求错误 | 交原 Windows Get/Set 消费，不作为后端自有资源失败 |
| 进程退出 / TerminateThread | 沿 Windows 原行为，不补线程扫描 |
