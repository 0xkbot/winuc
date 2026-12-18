# thread.c：执行协作

对应目标源码：`src/backend/runtime/thread.c`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。


> 所属：[runtime 模块](runtime.md)。

本页连续定义 runtime 的线程接入、唯一 Uc 与身份索引、HOST 自有栈、GUEST 静态 TLS 寻址及线程退出回收。HOST 后端块的基础定位和日志存储归 common；runtime 使用该定位访问自己的唯一 Uc、环境与身份字段，不建立另一套线程状态层。

## 类型与接口

### 线程资源与身份公共声明

```c
/* 本真实线程在 VEH 外调用，调用时不持项目锁；取得实际需要的线程资源，后续复用。
 * 同步取得资源，可等待系统分配或日志 IO；取得方按本节线程期限负责回收。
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
 * 同步取得/扩展自有指针表，借用 GUEST 数据块，不运行 guest；可能等待系统分配。
 * 分配失败由发现处沿 common 致命边界处理，不返回部分视图。 */
void runtime_tls_prepare(void);
```


```c
/* runtime 模块声明；权威实体仅由 HOST 承载版本定义，不增加公开 C 导出。
 * GUEST / PE32 内嵌 AMD64 按下节定位该 HOST 实体，不使用自身同名 TLS 副本。 */
/* Uc建立写入，关闭或线程回收清除；执行开始、停止、返回均不改写。
 * HOST直接读，GUEST经common定位读取同一字段；context的环境字段独立保存，
 * 日志句柄由common持有，线程接入/detach只触发取得和关闭，不复制它们的状态。 */
extern __declspec(thread) uc_engine * __ptr64 runtime_thread_uc;
/* 调用方在当前 HOST 或 GUEST 中按统一内部接口访问，且不得持项目锁或位于 VEH 中。
 * Get/SetThreadContext handler使用本接口；本线程执行直接用runtime_thread_uc，不查索引。
 * handle 是目标线程的完整句柄值，只在本次调用中借用。
 * 按线程对象身份查索引，返回目标唯一 Uc 的借用指针；未登记返回 NULL。
 * 可能等待索引叶锁，不等待目标线程完成执行；只定位，不读写目标 CPU；调用方可在本次上下文中按目标数据布局普通读写，不执行目标 Uc。
 * 索引叶锁只保护定位，返回后由样本维持同步及生命周期，不延长对象寿命。 */
uc_engine * __ptr64 runtime_thread_cpu(uint64_t handle);
```

### TLS 视图与注销内部声明

```c
typedef struct runtime_tls_view {
    void * __ptr64 allocation; /* prepare维护最新自有分配头，扩容/线程回收使用；不接手GUEST数据块。 */
    uint64_t root; /* prepare设置默认entries，guest可显式改写；TEB改道读同一值，后续准备不覆盖guest改写。 */
    uint64_t capacity; /* prepare维护的最新entries字节容量（不含8字节头），仅用于扩容，不是系统TLS范围快照。 */
} runtime_tls_view_t;
/* 本线程的唯一视图存储；runtime_tls_prepare 写 allocation/capacity 并准备 root，
 * 仿真 TEB 访问读取或按 guest 显式写入更新 root。跨公开停止及 Uc 关闭保留，
 * DLL_THREAD_DETACH 释放自有表链；TLS 元数据本身随线程回收。 */
extern __declspec(thread) runtime_tls_view_t runtime_tls_view;
```


```c
/* 本线程可在当前 HOST 或 GUEST 上下文的 VEH 外调用，调用时不持项目锁。
 * Uc 关闭或线程回收在清除权威槽、释放 Uc 前调用本函数。
 * 叶锁内摘除本线程节点，锁外 CloseHandle 释放登记取得的身份句柄；不关闭样本句柄。
 * GUEST 通过 HOST 后端 TLS 的字段布局定位同一节点，不为注销切换上下文。
 * 本函数不运行 Uc，也不操作 TB/TLB；真实线程退出沿原 Windows 调用帧继续。
 * 返回后索引不再借用该槽；TLS 节点随线程存储存活，可供本线程后续 Uc 登记复用。
 * 实际自有句柄关闭失败沿 common 后端诊断日志记录后终止，无额外状态或失败返回。 */
void runtime_thread_unregister(void);
```

## 线程资源取得接口

runtime_thread_open 使用 runtime 的既有权威槽及本模块现场能力，取得本线程实际需要的资源；按原线程接入时点触发 common 日志资源取得，文件与句柄存储仍归 common。线程日志的完整 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，环境保存范围归 [context](context/context.md#线程环境字段)。

## 线程登记与回收

| 时点 / 调用方 | 动作与所有权 | 同步及失败边界 |
|---|---|---|
| 公开构造 | 本线程取得唯一 Uc，写入权威 TLS 槽后登记线程身份；由公开调用方关闭 | 不创建线程根的第二份 Uc |
| 新线程首次受管 NX | 在 VEH 外取得线程自有 HOST 栈；需要改变 ABI 时，先在 GUEST 内完成，再以相同 ABI 进入首次 HOST 入口。该入口建立唯一 Uc 并进入原 UC 执行核心 | 原 Windows GUEST 栈归系统；取得失败沿 common 致命边界 |
| 已有 Uc 的 callback | 直接复用 TLS Uc | 不发布临时执行绑定 |
| 跨线程 Get/Set | 线程身份索引直接定位目标唯一 Uc；停止期间仍可查询 | 样本负责同步及生命周期；未登记目标执行原 Windows Get/Set |
| 索引插入、移除、定位 | 叶锁只保护索引元数据 | 不运行 Uc、不切域、不访问 guest 内容；见 [线程控制](handler/thread.md#线程控制) |
| DLL_THREAD_DETACH | 撤销线程/缓存登记，清除 TLS；仅释放线程创建且无公开调用方的 Uc、自有 HOST 栈、日志及静态 TLS 表 | 公开 Uc 不转移所有权，仍由调用方关闭；不恢复旧帧、不执行 GUEST、不取消调用 |
| 无公开调用方的执行意外返回 | 向已建立的 `runtime-fault.log` 写实际 uc_err 和原因，再终止 | 记录与终止见 [common](../L1-common/trace.md#致命终止) |
| 进程退出 / TerminateThread | 沿 Windows 原行为 | 不补线程扫描；通知边界见 [DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain) |

## 后端执行栈

实际需要取得自有执行栈时，在取得位置直接调用 RtlCreateUserStack，取得方按对应 RtlFreeUserStack 释放。初始 StackBase、StackLimit、StackAllocationBase 来自系统结果，最后一项对应 DeallocationStack；后续增长和即时 StackLimit 交 Windows。资源生命周期归 [runtime 线程登记与回收](#线程登记与回收)。

HOST/GUEST 各自持有隔离的系统 TLS 数据块和动态 TLS/FLS 环境；同一真实线程不表示两端共享这些状态。受管主 EXE 的静态 TLS 寻址视图只在 GUEST 端建立，归 [runtime](#静态-tls-寻址视图)。激活上下文仍沿 Windows 原执行流程管理。不以 Fiber 替换这项环境交接，依据 [Microsoft Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers) 的 FLS 随 Fiber 切换语义。

目标 TEB 安装后到系统完成 CPU/SP 安装之间，只执行现场恢复必需的 ABI 指令及系统 stub，不运行普通 C 业务或其它 API。安装实际返回时恢复来源环境，在发现处按 [common 致命终止](../L1-common/trace.md#致命终止)写后端诊断日志并终止。


## 线程自有 HOST 栈

新真实线程首次接入所取得的 HOST 栈归 runtime 的本线程模块 TLS，独立于 Uc 自有样本栈和 Windows 原 GUEST 栈。取得方只为最终释放保留实际 allocation base；StackBase、即时 StackLimit 等环境字段由所属端的[环境保存布局](context/context.md#线程环境字段)维护，不保存整份 INITIAL_TEB 或第二份栈边界快照。

```c
/* runtime/thread.c 文件私有，HOST 后端 TLS 唯一持有。
 * VEH 外的 runtime_thread_open 取得 HOST 栈时，从系统分配结果写入实际 reservation 基址；
 * 未取得自有 HOST 栈时为 0。仅本线程 DLL_THREAD_DETACH 资源回收路径读取并配对释放。
 * 公开 Uc 关闭不释放此栈，GUEST 不取得所有权，不另保存原 Windows GUEST 栈的释放地址。 */
static __declspec(thread) gaddr_t runtime_thread_host_stack_allocation;
```

Uc 实际取得的样本栈由 [runtime 实例关闭](execute.md#实例关闭)释放；线程自有 HOST 栈按上述线程期限释放。Windows 原 GUEST 栈只借用，不进入任一自有栈释放路径。

## 首次线程接入与资源回收

首次接入指本真实线程尚未取得 Uc 时的受管 NX。当前后端模块已由 Windows 装载，其本线程模块 TLS 可按当前 TEB 的模块索引访问；common 的 `runtime_host_tls` 是配对环境建立后的定位槽，尚未写入该槽不表示当前模块 TLS 不存在。模块 TLS 的索引与数据区关系见 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。

VEH 在改写系统恢复现场之前，将本次 HOST 导入所需的原 CPU 值、原有效组及 XSTATE 有效范围保存到当前模块 TLS 的[单次 NX 输入存储](context/context_veh.md#nx-交接)。保存只消费本次 Windows 输入，不在 VEH 中取得资源、持锁、创建或运行 Uc。回调约束见 [VEH](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)，系统输入类型见 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers)。本流程不将原 EXCEPTION_POINTERS 或 CONTEXT 指针保留为跨 landing 的输入依据。

landing 在 VEH 外取得真正需要的 HOST 资源、建立配对环境和定位槽，将上述必要输入移交最终 HOST 权威存储后，由首次 HOST 入口消费。移交不转移原系统 TLS 数据块的所有权，不共享或复制整块系统 TLS；源槽不保留第二份有效输入，也不增加移交完成标记。首次 HOST 建立唯一 Uc 后，只按原有效组及本次源 ABI 合入输入；来源缺席组依 CPU 初态和[CONTEXT 转换规则](context/context.md#系统布局与复制)处理，不伪造完整来源现场。

```mermaid
flowchart TD
    NX["尚无 Uc 的真实线程首次受管 NX"] --> INPUT["VEH：当前已加载模块 TLS<br/>保存原必要 CPU 值与有效组，随后改写恢复落点"]
    INPUT --> ROOT["VEH 外 runtime_thread_open<br/>取得 HOST 栈和实际线程资源<br/>建立两端后端 TLS 块与定位槽"]
    ROOT --> MOVE["必要 NX 输入移交最终 HOST 权威存储<br/>原系统 TLS 归属不变，源槽结束本次输入有效期"]
    MOVE --> MODE["仍在 GUEST 及其独立栈内<br/>需要时完成本端 ABI 切换，准备首次 HOST CONTEXT"]
    MODE --> SWITCH["context_transfer：相同 ABI 下切入 HOST<br/>安装独立 HOST 栈，从首次 HOST 入口执行"]
    SWITCH --> UC["HOST：取得本线程唯一 Uc，写入 TLS<br/>按源有效组消费首次 GUEST 输入"]
    UC --> REGISTER["runtime_thread_register<br/>索引借用已写入的唯一 Uc 槽"]
    REGISTER --> CORE["原 UC 执行核心：uc_emu_start_internal<br/>沿用执行限制及正常收尾"]
    CORE --> EXEC["runtime_execute：同一执行循环"]
    DETACH["本线程 DLL_THREAD_DETACH"] --> FREE["撤销线程及缓存登记，清除 TLS 引用<br/>释放线程取得的 Uc 和自有资源<br/>公开 Uc 仍由其调用方关闭"]
```

已有 Uc 的真实 Windows callback 复用该 Uc，不再次创建 Uc 或取得首个 Uc 的资源。若当前仍有实际 HOST 续行，恢复该帧；若公开执行已经返回且续行槽为空，建立本次真实 HOST 调用帧，复用既有线程资源和 Uc，再进入原执行核心。是否已有 Uc 由唯一 runtime_thread_uc 槽直接表达，不能用 HOST 续行槽为空代替这个判断。首次接入只取得本线程实际需要的资源；失败及无公开调用方的执行意外返回见[线程登记与回收](#线程登记与回收)。

## 静态 TLS 寻址状态

本状态只保存 runtime 为本线程建立的 GUEST 仿真寻址视图，不替换任一端的系统 TLS 原表。唯一视图槽位于 HOST 后端模块 TLS，GUEST 经 runtime_thread_tls 借用同一槽。准备者根据 runtime_main_tls_index_address 取得主 EXE 的实际索引并准备自有表；仿真访存直接读取 root，guest 显式写入对应 TEB 字段时更新同一 root。完整准备与回收流程归 [runtime](#静态-tls-寻址视图)。

**类型及唯一存储位置：** `src/backend/runtime/runtime.h`、`src/backend/runtime/thread.c`。


runtime 直接使用上层交付的主 EXE 索引地址构造并回收自有别名表，不反向查询 loader。别名表只借用 GUEST 数据块，不负责释放它们；状态与算法归同一线程功能，不增加全局锁或资源所有者。

## 静态 TLS 寻址视图

主 EXE 的索引地址是上层装载成功时直接交付 runtime 的必要事实，不调用 loader 私有 getter，也不复制 PE 描述或当前索引数值。

用途：在已隔离的 GUEST TLS 环境内，让受管主 EXE 的槽 0 与实际模块索引指向同一 GUEST 数据块。runtime 在原执行边界直接读取 runtime_main_tls_index_address 中保存的索引 VA，再取得该 VA 中的当前 Windows 索引；现场转换和系统 TLS 安装不反向调用 loader。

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
| HOST / Python hook / 后端 | 使用 HOST TLS/FLS；准备 GUEST 仿真视图时显式访问 GUEST 已有环境 |
| 明确不修改 | 样本指令、_tls_index、模板、数据块内容、初始化 guard/epoch；不把仿真别名表安装为任何端的系统 TLS 原表 |
| 取指归属 | 普通模块及保留真实 X 的映像仍按 [memory](memory/access.md#取指归属判定)执行 |

**类型与接口位置：** `runtime_tls_allocation_t` 归 `src/backend/runtime/thread.c`；`runtime_tls_prepare` 声明归 `src/backend/runtime/runtime.h`，实现在同一 thread.c。`runtime_tls_view_t` 及唯一存储声明归 [本页线程寻址状态](#静态-tls-寻址状态)。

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


```mermaid
flowchart TD
    EDGE["runtime_execute 内部循环：每次 uc->vm_start 前<br/>HOST、无项目锁、非 VEH"] --> KIND{"raw 实例？"}
    KIND -->|是| VM["uc->vm_start"]
    KIND -->|否| PREP["runtime_tls_prepare"]
    PREP --> MAIN{"本线程存在适用的主 EXE 静态 TLS？"}
    MAIN -->|否，不建立别名| VM
    MAIN -->|是| TABLE["取得 GUEST 原表当前地址<br/>有效范围与实际模块索引"]
    TABLE --> ROOT{"guest 已显式改写 root？"}
    ROOT -->|是：保持改写| VM
    ROOT -->|否| FILL["准备完整当前 GUEST 表与主 EXE 别名<br/>扩容时 previous 串联旧分配"]
    FILL --> VM
    FILL -->|实际分配失败| FATAL["common：发现处写 runtime-fault.log 后终止<br/>不交付残缺视图"]
    DETACH["本线程 DLL_THREAD_DETACH"] --> FREE["锁外沿 previous 释放全部自有表<br/>不释放两端原表、被引用的数据块或 guest 指针"]
```

| 生命周期 / 边界 | 契约与依据 |
|---|---|
| GUEST 原表更换或表项更新 | 下一次准备使用当前结果；不保存初始化快照，不以 DLL 装载通知代替 TLS 初始化完成 |
| 有效表项范围 | 由实际平台 TLS vector 布局取得；不猜固定 64 项、不截断到样本索引、不枚举 PE 目录推导容量；见 [Windows 布局依据](../../windows.md#静态-tls-表与所有权) |
| 公开停止、重新 run、Uc 关闭 | 不释放线程视图，不重新初始化 TLS 数据 |
| 后续 TLS 通知 / CRT 析构 | 复用本线程 Uc；此前 Uc 已关闭则在实际接入时重新取得；不注册替代析构列表、不提前调用 _cexit，见 [CRT exit](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/exit-exit-exit) |
| 旧表地址仍被代码缓存 | 保留旧分配至线程 detach；保证既有模块项仍可读取，不承诺包含后来新增项；见 [Microsoft /GT](https://learn.microsoft.com/en-us/cpp/build/reference/gt-support-fiber-safe-thread-local-storage) |
| raw 关闭 | 不清除存活主 EXE 的索引描述；后续本线程 Uc 仍可借用原视图 |
| 访问与同步 | 只由本线程准备和使用，不因可被跨线程定位而加全局锁；不另取动态 TLS/FLS 索引 |
| 数据块回收 | 归所属环境原所有者；别名表只借用数据，不接管回收；进程退出沿系统回收 |


## 线程 TLS 定位与唯一 Uc 身份索引

runtime 在本线程 HOST 后端 TLS 持有唯一 Uc 与跨线程身份索引，直接参与前文的接入与回收流程；基础 HOST 块定位由 [common](../L1-common/core.md#tls-定位声明)提供。HOST/GUEST 的系统 TLS 数据块、动态 TLS/FLS 仍各自隔离，定位同一份后端元数据不合并两端环境。

## 线程状态与交接接口


不另存“当前执行”或“当前日志状态”的定位。

线程 ID 直接取自当前真实线程；日志 IO 契约归 [trace](../L1-common/trace.md#职责与输出)，TEB 字段归 [context](context/context.md#线程环境字段)。

## 后端 TLS 定位

用途：两端系统 TLS 数据块、动态 TLS/FLS 保持隔离；执行、handler 和日志仍按需要访问同一份后端线程元数据。

```mermaid
flowchart LR
    H["HOST 系统 TLS vector"] --> HB["HOST 后端模块 TLS 块<br/>唯一 Uc 引用、日志句柄、各模块状态"]
    G["GUEST 系统 TLS vector"] --> GB["GUEST 后端模块 TLS 块<br/>仅保存 HOST 块借用地址"]
    GB -.-> HB
    H --> HO["HOST 其它模块 TLS / 动态 TLS / FLS"]
    G --> GO["GUEST 其它模块 TLS / 动态 TLS / FLS"]
    READ["GUEST / C64 消费者<br/>runtime_thread_tls + HOST 字段布局"] --> HB
```

基础定位的完整声明与字段生命周期归 [common 后端 TLS 基础定位](../L1-common/core.md#tls-定位声明)。runtime 不重复声明或持有该槽；两端环境建立代码仍在原时点写入 common 的定位槽。

| 定位步骤 / 数据 | 生产者、消费者与有效期 |
|---|---|
| 两端定位槽 | 配对环境建立、消费者进入前，由 context/runtime 的实际建立代码写入同一 HOST 块地址；执行开始、停止及返回不改写；随各自 TLS 块回收 |
| 当前模块 TLS 块 | 按当前真实线程 TEB 的实际 TLS vector 与后端模块索引定位；不按 TID 查全局表 |
| HOST 字段偏移 | 来自 HOST 编译布局；所属模块提供其权威字段的偏移。只读布局事实不保存第二份 Uc、句柄或业务值 |
| HOST 消费 | 可直接使用本端 TLS 声明；Uc 仍为逻辑 CPU 的唯一所有者 |
| GUEST 消费 | 通过定位入口及 HOST 字段偏移借用所需 state 或句柄；不将 GUEST 同名变量当作权威值 |
| PE32 内嵌 AMD64 | 按实际 WoW64 TEB 关系定位后端模块 TLS 块，再按统一内部指针与布局访问；系统 TEB/TLS 定位在外部布局边界处理，不假定两种系统 TLS 表相同 |
| 派生消费 | call_state 归 [dispatch](api/call.md#待返回状态与接口)，门代码链归 [syscall](api/syscall.md#门帧与适配)，缓存登记归 [translation](memory/cache.md#实例缓存登记接口)；各模块唯一维护自己的字段 |
| 关闭与线程回收 | Uc 关闭由各模块释放所属资源并清引用；线程日志及环境仍按线程期限保留。回收 HOST 块前结束 GUEST 对它的借用；GUEST 不释放指向的 HOST 块 |

本定位只提供后端自有数据地址，不共享两端系统表或其它模块数据块，不另建线程资源聚合结构。模块索引及数据块寻址依据 [PE TLS](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)，WoW64 关系见 [Windows 平台依据](../../windows.md#跨模式执行与-wow64)。

## 线程身份索引

用途：将 Get/Set 调用方提供的真实线程句柄按对象身份关联到已登记线程的唯一 Uc。身份比较消费 common 已有的私有 NtCompareObjects 职责；不按句柄数值相等判断，也不通过 GetThreadId 增加样本句柄的查询权限前提。

GetThreadContext 需要 THREAD_GET_CONTEXT，SetThreadContext 需要 THREAD_SET_CONTEXT，而 GetThreadId 需要 THREAD_QUERY_INFORMATION 或 THREAD_QUERY_LIMITED_INFORMATION；因此前两者的合法输入不保证满足线程 ID 查询条件。依据：[GetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadcontext)、[SetThreadContext](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadcontext)、[GetThreadId](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadid)。对象比较的公开职责见 [CompareObjectHandles](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-compareobjecthandles)；该 Win32 接口的公开说明不替代私有 NT 入口的精确结果分类，也不作为新增公共调用入口。

```c
/* runtime 线程/thread.c 文件私有；节点由 HOST 后端 TLS 唯一持有，指针布局统一为 64 位。
 * 链接和查询由身份索引叶锁保护；不保存第二份 Uc 或执行期活动状态。 */
typedef struct runtime_thread_index {
    _Alignas(8) uint64_t identity_handle; /* 登记取得的真实当前线程句柄；查询比较对象身份，摘链后由取得方关闭。 */
    uc_engine * __ptr64 * __ptr64 uc_slot; /* 登记借用 &runtime_thread_uc；命中时读取唯一权威槽，不延长 Uc 寿命。 */
    struct runtime_thread_index * __ptr64 next; /* 登记/注销在叶锁内串链和摘链，仅借用各线程 TLS 节点。 */
} runtime_thread_index_t;
static __declspec(thread) runtime_thread_index_t thread_index_entry;
static runtime_thread_index_t * __ptr64 thread_index_head;
static SRWLOCK thread_index_lock = SRWLOCK_INIT;

/* runtime_int.h 内部协作，无新增公开 C 导出。
 * 本线程在 HOST 的 VEH 外调用，调用时不持项目锁；唯一 Uc 已写入 runtime_thread_uc。
 * 锁外 DuplicateHandle 将本线程 GetCurrentThread 伪句柄转换为自有真实句柄，
 * 源/目标均为本进程，不继承，使用 DUPLICATE_SAME_ACCESS；随后锁内发布本线程节点。
 * 同步调用可等待系统资源和索引叶锁；不取得样本句柄、不执行或挂起目标 Uc。
 * 自有句柄取得实际失败沿 common 后端诊断日志记录后终止，不发布部分登记。 */
void runtime_thread_register(void);
```

自身真实句柄的取得使用 [DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle) 对当前线程伪句柄的既有转换能力，独立于 CreateThread 交给样本的句柄；资源由登记方取得、注销方释放，不因样本关闭创建句柄而改变。


查询在当前 HOST/GUEST 上下文中通过统一内部接口读取同一索引，只在真实同对象匹配后解引用 uc_slot；释放索引锁后 handler 才读写目标虚拟 CPU。比较结果按实际系统语义消费，不把私有 NtCompareObjects 的全部非零值归并为“未登记”或后端致命失败。样本输入句柄无效等实际请求错误交原 Windows Get/Set 消费；不通过后端身份取得错误替代原 API 结果。后端自有身份句柄的取得、关闭失败才属于本节资源失败边界，实际后端失败的记录与终止沿 [common 致命终止](../L1-common/trace.md#致命终止)。

| 时点 | 索引动作与期限 |
|---|---|
| 公开构造或首次线程接入建立唯一 Uc | 写入 runtime_thread_uc 后调用 runtime_thread_register；登记指向权威槽，不复制 Uc |
| 普通 callback、停止、执行返回及继续 | 保留同一登记，不发布临时绑定 |
| Uc 关闭 | runtime_thread_unregister 摘链并关闭身份句柄后，才清除槽及释放 Uc |
| DLL_THREAD_DETACH | 在清除 TLS 和释放线程资源前撤销仍由本线程持有的登记；公开 Uc 所有权仍归公开调用方 |

索引叶锁只保护节点与链接，不运行 Uc、不访问 guest 内容、不切 ABI 或 HOST/GUEST。查询返回后的目标同步和使用期限仍由样本维持，不增加挂起、引用保护、权限预检或生命周期拒绝。

## 模块协作

| 实际调用方 | 本模块交付的数据与动作 |
|---|---|
| 公开构造与首次 HOST 接入 | 建立唯一 Uc 后写入 runtime_thread_uc，再登记身份；Uc 的取得与运行归调用方 |
| context 配对环境建立 | 写入已有定位槽；两端消费者进入前完成，执行开始和停止不改写 |
| 日志资源取得与释放 | 线程接入和 detach 在原时点触发 common 取得或关闭日志；句柄唯一存储及 IO 归 common |
| Get/SetThreadContext | 按系统对象身份取得目标唯一 Uc；调用方在返回后按原同步前提使用 |
| Uc 关闭与真实线程回收 | 上层先撤销索引借用，再清槽及释放所属资源；不因数据注销切换上下文 |

首次接入及整体线程回收的执行时序归 [runtime 线程资源](#首次线程接入与资源回收)。本页只定义索引和定位槽的写者、消费者及有效期，不接管 Windows 线程生命周期。
