# runtime：初始化、真实线程与原 Unicorn 执行

WinUc 封装 UC 并增加 Windows API 复用能力；Python 脚本通过 Uc 使用 UC 的执行及分析能力，见[项目定位](README.md#项目定位)。底层通过原 `uc_open` / `uc_ctl` 接入 Windows 后端，不新增公开 C 函数；Python 方法的封装契约与当前实现见[Python 绑定](#python-绑定)。原子操作、取指与代码缓存的既有实现契约见下文 [emu](#emu)。

## 共源状态与 Windows 布局访问

后端自有的 runtime_fields_t / native_fields32_t 使用同一固定记录：exception_list、stack_base、stack_limit、deallocation 均为 uint64_t，guaranteed_stack_bytes、last_error、last_status 为原32位标量。该记录是 Windows TEB 字段的本次视图，不是 TEB 的原始二进制结构；读写真实 TEB 时按实际 x86/x64 字宽访问。runtime_instance_t 的宿主地址槽固定为64位指针，两个编译版本使用一致布局，Windows32字段按原宽度读写，不增加来源或窄化检查。

纯 CPU 与 Windows CONTEXT 的导入、导出、实际捕获由 context_state.c 共源生成两种 ABI。context_state_export / context_state_import 只读写调用方给出的 CPU 与系统布局；import 仅合入 ContextFlags 指定的有效组。context_state_capture 用于实际交接捕获，保留既有默认浮点初态及兼容模式隐藏寄存器语义。CONTEXT 存储由 common_context_storage_size / common_context_init 按本次 ABI 提供。CPU 访问器仍只在所属 HOST 读取、写回 Uc，不另建 CPU 状态。

Windows WoW64 所必需的首次 NX、HOST 续行、TEB 安装、callback 返回和异常桥保留在 context_wow64.c；HOST 取得的配置与入口接线归 context_carrier.c。两者只承担真实 ABI 交接，不再含另写一份的 CPU/CONTEXT 转换算法；实际 AMD64 关闭展开的算法由 context_unwind.c 在正常 x64 与 PE32 内 AMD64 构建间共用。

实际机器模式与环境切换只保留在 common_native_call64、context_native_call32、context_enter_guest_cpu / 原生执行与callback返回这些真实边界：前者是HOST内部调用，第二类访问C32所有者，第三类安装和恢复实际Windows续行。各业务函数直接使用所属ABI的共源编译结果，不各自检测CS、保存通用现场或维护另一套切换状态机。

## 执行入口与宿主续行

`uc_emu_start` 负责 begin/until/count/timeout、嵌套层、hook 异常及 uc_err 返回。接管实例只在该函数的实际执行段进入 runtime；原生交接沿同一个内部循环进行，不重新初始化执行限制。在 hook 内发起嵌套调用时，后端建立实际 C 帧；嵌套调用返回时不恢复 CPU 的入场快照。

```mermaid
sequenceDiagram
    participant P as Python 脚本
    participant F as Uc
    participant U as uc_emu_start
    participant E as runtime
    participant W as Windows
    P->>F: emu_start(begin, until, timeout, count)
    F->>U: uc_emu_start
    U->>E: 按上次保存的句柄逐一 ResumeThread
    U->>U: 建立本轮超时线程
    U->>E: 建立本次 C 帧，恢复 guest 环境
    E->>W: 原生 API / 真实 callback / 异常
    W->>E: NX 返回，导入本次真实 CPU
    E-->>U: stop / 地址退出 / 数量 / 超时 / 错误
    E-->>U: 保存当前 guest 环境，返回实际执行段
    U->>U: 完成原 Unicorn 收尾，回收本轮超时线程
    U->>E: 从 runtime 私有样本线程索引 复制目标句柄，排除当前调用线程
    E->>E: 逐一 SuspendThread，保存成功挂起的句柄
    U-->>F: 返回 uc_err
    F-->>P: 返回本次执行结果
    P->>F: 寄存器、context、内存读取和修改
    P->>F: emu_start，提交下一次执行参数
```

公开停止不取消 callback、不运行额外 finally，也不解除存活的执行绑定。原生调用阻塞期间，后端保留停止请求，待控制返回后端后再处理；后端不把任意 HOST/JIT 暂停点捕获为 guest CPU 现场。真实原生调用帧留在原线程的 guest 栈上。继续执行时，后端从当前 Uc 状态开始，由 Windows 完成普通 ret、分派及展开。

后端没有固定主线程入口、运行器、退出码返回协议或永久停放线程。样本创建的真实线程首次触发 NX 时，后端为它建立线程期 HOST 栈和自有内部 Uc。公开实例和内部线程根的仿真故障均先投递 Windows；该线程根的最终未处理异常沿 Windows 线程启动帧终止。

## 线程状态与交接接口

```c
typedef struct runtime_thread runtime_thread_t;
typedef struct runtime_frame runtime_frame_t;
typedef struct native_fields32 {
    uint64_t exception_list, stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields32_t;
typedef native_fields32_t runtime_fields_t;
struct runtime_frame {
    runtime_thread_t *thread;
    uc_engine *uc;
    CONTEXT *host_context;
    runtime_fields_t host_env;
    call_scope_t calls; /* dispatch 拥有记录，当前执行帧持有消费范围 */
};
```

`resume` 用于定位真实 HOST 续行；`active` 只发布当前实际的 HOST CPU 访问绑定。公开实例保存自身当前的 guest 环境，包括 x86 ExceptionList；执行返回和再次进入时均不重建初态。线程表的跨线程读取受 `threads_lock` 保护，真实续行由本线程使用；实例 sample 遵循 UC 的执行同步前提，不附加共享锁。

公开初始化结果直接返回给调用方，实例只保留初始 SP、装载归属与自有栈分配基址。sample 常驻所属实例；切入 GUEST 时安装该实例的字段，切出时将实际字段直接写回同一实例，不经 TLS sample 搬运。首次 NX 尚未建立实例时，静态 TLS 暂存该次引导现场；建立内部 Uc 后立即交给实例。NX 输入的存储由 Windows loader 拥有。

实例内的 `runtime_memory_exception_t` 保存跨 QEMU 退出传递的实际访存异常，`runtime_exception_facts_t` 保存 CPU 故障生产处提供的原因。两者分别由对应退出分支消费；投递在实际 HOST 帧上组成 Windows 记录，不保存线程期异常副本。

```c
/* 设计摘录；完整内部布局归 runtime_int.h，CPU 故障事实归 exception 文档。 */
typedef struct runtime_instance {
    void * __ptr64 guest_allocation; /* Owned GUEST stack reservation, released by uc_close. */
    runtime_fields_t sample; /* 当前实例离开实际执行帧后保存的 guest 环境。 */
    native_fields64_t sample64; /* 同一实例的真实 TEB64 样本字段视图。 */
    gaddr_t initial_sp; /* Installed once by lazy CPU initialization. */
    void * __ptr64 startup_storage; /* 实例拥有的可写启动 CONTEXT 存储，首次 run 取得，关闭释放。 */
    struct runtime_startup * __ptr64 startup; /* 仅借用当前 run 的调用帧和启动阶段，返回即撤销。 */
    bool loaded_image; /* This instance acquired loader ownership. */
    call_state_t * __ptr64 calls; /* Instance-owned pending call records, shared by its nested scopes. */
    void * __ptr64 native_owner; /* Held only while the oldest real native call remains on its stack. */
    gaddr_t native_stack; /* Reservation of the oldest native entry SP. */
    runtime_native_entry_t native_entry; /* Raw entry facts, valid while native_owner is held. */
    HANDLE * __ptr64 paused_threads; /* 本次分析停止实际取得的 SuspendThread 配对。 */
    uint64_t paused_count;
    runtime_memory_exception_t exception;
    runtime_exception_facts_t cpu_fault;
    runtime_exit_t exit;
    gaddr_t syscall_continuation;
    runtime_syscall_gate_t syscall_gate;
    uint64_t region_version;
} runtime_instance_t;
struct runtime_thread {
    runtime_frame_t *resume;        /* 本线程当前真实 HOST 续行 */
    runtime_frame_t *active;        /* 当前 HOST CPU 访问，threads_lock 下发布 */
    runtime_frame_t *root;          /* 自有内部 Uc 的线程期根；没有时为 NULL */
    INITIAL_TEB host_stack;         /* 首次 NX 建立；真实线程结束后释放 */
    gaddr_t host_native_allocation; /* 首次AMD64根的独立HOST64栈，真实线程结束后释放 */
    runtime_nx_input_t *nx_input;   /* 首次 runtime 初始化前为 NULL；此后借用本线程静态交接输入 */
    runtime_identity_t identity;    /* 真实 tid、复制句柄与日志 */
    struct runtime_thread *next;        /* runtime 私有执行资源索引 */
    struct runtime_thread *sample_next; /* runtime 私有样本线程索引 */
};
```

`runtime_execute` 返回本次执行是否为最外层公开执行。只有最外层公开执行在 `uc_emu_start` 收尾后暂停样本线程索引中除当前调用线程外的线程。内部线程根及嵌套执行不另行取得分析挂起配对。

公开实例的 CPU 是寄存器、context、hook 和仿真的共同权威来源。`sample` 只保存 TEB 栈字段及两个错误值；`host_context` 只用于真实 Windows 交接的宿主续行。下一次执行时，两者都不覆盖分析端修改后的 CPU。

### 执行边界

真实 SuspendThread / ResumeThread 的挂起计数归 Windows。接管实例执行 timer join 时，等待真实 Windows 线程句柄结束，不以 QEMU 回调的 exited 标记代替线程结束；普通实例保留原分支。

本轮超时线程 join 及 Unicorn 原收尾完成后，后端才执行分析暂停。它只保存本次成功取得的线程句柄配对集合，继续时对每项执行一次 ResumeThread，不维护软件计数。关闭实例时也归还该实例尚持有的真实挂起配对，不终止线程；样本自身的线程和指针生命周期仍由调用方安排。

挂起线程前，后端以 Windows HeapLock 锁住私有堆，保证其他样本线程不持有堆的临界区；挂起完成后立即 HeapUnlock，分析端不跨暂停持有堆锁。依据：[HeapLock](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaplock)。region 写者排除与暂停读者的资源寿命归 [region](region.md#分析暂停期间的元数据)。

内部 Uc 没有用户 hook；公开 Uc 的 hook、count、until 仅覆盖该 Uc 仿真执行。

### 线程登记与回收

每个真实 Windows 线程只有一份 runtime 记录和身份句柄；runtime 私有资源索引负责实际调用绑定、对象查找与真实终止后的回收，runtime 私有样本线程索引只索引应暂停的样本对象。两个索引指向同一记录，不复制身份、CPU、资源或挂起计数，不保存来源标签。

公开调用中的 `runtime_thread_attach` 只取得执行承载资源，不将调用脚本的线程加入样本暂停索引。创建 handler 成功取得本进程线程对象后，调用 `runtime_thread_created`；实际样本首次通过 NX 接入时，也登记同一对象。这两条样本登记路径相互补充。

创建侧只取得身份。本线程接入 runtime 时建立线程日志，借用静态 NX 输入，首次 NX 时再建立 HOST 栈和内部 Uc。重复接入时，后端按实际对象合并登记并复用既有资源。子线程可以先于创建调用返回；后到的登记仍按同一对象合并，不另加 CREATE_SUSPENDED。依据：[CreateThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createthread)。

```mermaid
flowchart LR
    public[Python 公开执行] --> resource[取得唯一线程资源记录]
    created[创建 handler 成功] --> resource
    nx[实际样本首次 NX] --> resource
    created --> sample[runtime 私有样本线程索引：同一记录]
    nx --> sample
    sample --> pause[分析停止复制句柄并真实 SuspendThread]
    resource --> ended[真实线程句柄 signaled]
    ended --> remove[撤销两个索引中的记录]
    remove --> free[锁外释放实际拥有资源]
```

```c
/* 创建 handler 成功取得真实线程句柄后调用；借用 handle，本函数复制并持有身份句柄。 */
void runtime_thread_created(uint64_t handle); /* 借用成功创建返回的真实 HANDLE。 */
/* 首次接入只建立当前线程的执行资源；已登记身份时复用同一节点。 */
runtime_thread_t *runtime_thread_attach(void);
```

分析暂停时，后端先在私有堆分配句柄数组，再用 `HeapLock` 锁住私有堆。随后取得 `threads_lock`，从样本线程索引中排除当前调用线程，逐一复制目标句柄。数组容量不足时，在持有 `threads_lock` 期间从已锁定的私有堆分配更大的数组，复制已有句柄并释放旧数组。

后端释放 `threads_lock` 后取得 `region_lock`，逐一调用 `SuspendThread`。挂起结束后先释放 `region_lock`，再调用 `HeapUnlock`。实例只保存本次成功挂起的句柄，继续或关闭时逐项调用一次 `ResumeThread` 并关闭句柄，不重新枚举。样本关闭创建 API 返回的原句柄不影响身份记录与本轮配对。

若实际 SuspendThread 失败且线程对象已进入 signaled 状态，后端只关闭本轮句柄；若线程尚未结束但无法挂起，则沿内部失败边界处理。依据：[线程句柄](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-handles-and-identifiers)。后端不扫描进程内未登记的线程，也不增加 Python 线程识别或暂停回调。

线程对象查询保留完整的原始句柄值，交实际 NtCompareObjects 决定身份。成功创建返回的有效句柄可按本机 HANDLE 宽度复制并独立持有；跨位数句柄的 32 位有效位与符号扩展规则见 [Microsoft 互操作说明](https://learn.microsoft.com/en-us/windows/win32/winprog64/interprocess-communication)。

真实线程句柄进入 signaled 状态后，后端才回收线程记录、已建立的执行资源及日志。首次 native64 NX 建立的 HOST64 用户栈由 context 转移其 allocation 地址给 runtime_thread.host_native_allocation，回收方与 HOST32 栈一起在真实线程结束后通过对应的 RtlFreeUserStack 释放。回收方先从两个索引中移除同一记录，再于锁外释放一次。对于只有身份、尚未接入 runtime 的记录，回收方只释放身份资源。公开 Uc 由调用方通过 uc_close 关闭，分析暂停不关闭线程日志。

`threads_lock` 保护两个索引、身份节点与执行绑定。锁内可查询线程状态、比较身份、复制快照句柄及扩容上述数组。完整句柄身份比较使用 `common_same_object64` 的 HOST 内 NT 调用，不切换 GUEST 环境。线程资源的取得与回收、线程挂起与恢复均在 `threads_lock` 外进行。`threads_lock` 和 `region_lock` 不嵌套。

### 现场存储

HOST ABI 续行保存在实际 C 帧中，GUEST 安装现场保存在交接调用帧中，NX 存储由 Windows 模块静态 TLS 提供，不由后端在 VEH 内分配。GPR、flags、x87/SSE、AVX 转换与 CONTEXT/XSTATE 布局见 [common](common.md#context-访问)。

AMD64基础字段映射由同一runtime内部实现分别编译进两种承载方式；PE32原生handler通过既有原生适配接口借用该映射及系统布局。NX捕获、安装和线程Get/Set各自决定有效组与请求组的消费方式，不合并HOST续行与GUEST状态。系统现场之间的请求组复制交Windows，映射本身不建立长期状态或新的跨位数调用。

```c
typedef struct runtime_nx_input {
    runtime_cpu_state_t cpu;         /* VEH / 公开原生返回写；landing 消费本次交接现场 */
    runtime_fields_t sample;         /* 仅首次 NX 的引导 TEB 与错误值 */
    native_fields64_t sample64;      /* 仅首次 NX 的引导 TEB64 字段 */
    uint64_t sample64_target;        /* 当前 resume 实例的 sample64 借用地址；无实例时为零 */
    uint64_t native_frame;           /* 当前实际原生帧，嵌套返回恢复外层 */
    native_first_input_t first;      /* 首次AMD64 NX的静态TLS交接资源 */
} runtime_nx_input_t;
```

### 转移入口

```c
bool context_capture_host(CONTEXT *context) __attribute__((returns_twice));
void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest,
                         const EXCEPTION_RECORD *record, bool second_chance);
void context_cpu_export(uc_engine *uc, CONTEXT *context);
void context_cpu_import(uc_engine *uc, const CONTEXT *context);
```

后端只在真实原生边界导出或导入 CPU。runtime 从 Uc 导出本次输入，dispatch 修改同一输入，context 直接消费它，不先写回 Uc 再导出。NX packet 在一次交接中由输入变为实际输出；landing 后只向 Uc 导入一次。辅助访存仅消费自己的结果，不把辅助 CONTEXT 导入 Uc；辅助入口清除 TF，原 guest flags 仍归 Uc，不能由辅助指令触发 guest 单步。公开分析操作直接修改同一 Uc，不发布快照、不建立延迟 Set。接口、Windows 安装窗口及 LastError/LastStatus 保护遵守 common 契约。

## 环境切换

HOST 与 GUEST 使用独立的栈，共用 TLS/FLS、PEB、激活上下文栈及 CRT errno。实例 sample 保存样本 TEB 字段；切入目标域时安装这些字段，切出时采集其即时值。WoW64 的 TEB32 与 TEB64 是 Windows 的两个不同对象，各自保留即时字段视图；暂停时由同一实例保存，嵌套只选择当前实际执行帧所属实例，不复制和恢复外层 sample。x86 ExceptionList 跨分析暂停保留。寄存器和段基址的初态只在 CPU 首次初始化时建立。

### 栈视图

当 GUEST SP 不在已保存的栈视图内时，后端按 NtQueryVirtualMemory 返回的实际区段，适配本次安装的栈界限。非 MEM_FREE 区段的 DeallocationStack 取本次真实 reservation 的 AllocationBase；查询从该 AllocationBase 前进至包含 SP 的区段，取得 StackLimit 的实际区段起点，不把从 SP 所在页开始的查询结果当作完整区段，也不以提交区起点覆盖 reservation 基址。MEM_FREE 没有所属 reservation，沿原查询的 BaseAddress 设置该次 DeallocationStack 和下界。AllocationBase 与区段字段的含义见 [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information)。32 位和原生 AMD64 安装使用相同规则。Windows 仍负责 guard、栈增长和 StackLimit；返回时保留 Windows 对它们作出的实际改变。

## NX 交接

VEH 只认领我方 NX 和精确 probe 指令的异常。处理 NX 时，VEH 先将原始 CONTEXT 转换到固定 CPU 输入，并把实际环境写回所属实例；首次 NX 尚无实例时使用引导输入。随后，VEH 改写 landing PC 和参数，保持 SP、清除 TF，不装入虚拟调试寄存器。landing 在 VEH 外完成 HOST 栈的建立及线程登记，再恢复实际续行。

后端以零初始化的 C 静态线程数据存放 NX 输入及当前 runtime 线程记录的借用指针，不执行动态构造。Windows loader 为模块和真实线程提供存储；线程记录在本线程执行资源取得后发布，真实线程结束后由线程资源索引回收，不另取动态 TLS 索引。VEH 不分配、不取得项目锁，landing 才取得线程执行资源。依据：[Microsoft 静态 TLS](https://learn.microsoft.com/en-us/cpp/parallel/thread-local-storage-tls)、[VEH 约束](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)；Wine 11.0 的 ntdll loader `alloc_tls_slot` 为已有线程建立模块数据，`alloc_thread_tls` 先于线程通知建立新线程数据，见 [Wine 11 loader](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/loader.c)。

线程执行资源取得的实际失败由 runtime 在发现处写最小故障通道，再终止；资源取得后直接发布本线程静态 TLS 指针。VEH 注册和链首重建同样在系统调用实际失败时终止；Add / Remove 接口只定义 NULL / 0 失败，不借用未定义的 LastError。依据：[AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)、[RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

模块外不包含 runtime_int.h。runtime.h 仅暴露不透明线程定位、绑定 Uc、日志目的地及当前 call_scope；CPU/CONTEXT 转换采用前置结构声明，不引入 Windows 头。thread handler 在锁外使用取得的 Uc；真实线程和调用方同步维持其寿命。

```c
/* runtime.h：仅定位本线程记录，不登记、不分配、不阻塞；返回借用指针，有效期至真实线程结束。 */
struct runtime_thread *runtime_current_thread(void);
/* 按 Windows 线程对象定位绑定 Uc；锁外使用，样本负责同步及寿命。 */
uc_engine *runtime_thread_cpu(uint64_t handle);
/* dispatch 借用当前实际帧范围；没有执行帧时为 NULL。 */
struct call_scope *runtime_current_calls(void);
typedef struct runtime_log_target { uint32_t tid; void *file; } runtime_log_target_t;
runtime_log_target_t runtime_log_target(void); /* trace 只读取本线程 tid 与日志句柄 */
void runtime_veh_rehead(void) UC_ABI(runtime_veh_rehead); /* 当前实际ABI、无项目锁/VEH，保留错误值 */
```


## TLS 处理器收尾

初始化只登记真实静态 TLS 数据，不执行初始样本 callback。C 接口通过 `uc_win_info.tls_callbacks` 返回回调数组地址。[Python 绑定](#python-绑定)在构造时读取一次数组，脚本遍历 `win_info.tls_callbacks` 中的函数地址，自行调用 `emu_start`。后续线程创建和退出由 Windows loader 触发通知，[TLS 桥](loader.md#静态-tls-与真实线程通知)读取样本当时的回调数组，按原调用约定执行回调并正常返回。

## 真实 callback 与主动停止

callback 的普通返回、异常展开及资源清理由实际 Windows 帧完成。分析停止保留帧和当前 CPU；不设置 callback 取消目标，不为停止发起 RtlUnwind。参数和返回值日志继续记录实际发生的调用。嵌套 emu_start 返回不丢弃仍在途的调用日志；真实返回消费对应记录，到达异常或关闭完成落点时丢弃本范围余项。

### 实例关闭

最外层原生交接取得承载线程身份，记录入场栈的 reservation 和下列入场数据。实例持有这份数据，回调和嵌套原生执行不覆盖它。实际返回到同一 ABI 和 reservation 时，普通调用以 SP 越过入场水位、异常投递以 SP 达到或越过入场水位为完成条件，随即释放线程身份，入场数据失效。暂停和继续不改变归属。

```c
typedef struct runtime_native_entry {
    uint64_t sp;
    union {
        struct {
            uint64_t fault_pc; /* 只在异常投递时使用 */
            uint64_t rbx, rbp, rsi, rdi, r12, r13, r14, r15;
        } amd64;
        uint32_t seh; /* x86 入场前 sample.exception_list */
    };
    bool code64, call;
} runtime_native_entry_t;
```

入场只从交接 CPU 和实例的 TEB 视图取得数据。普通执行、异常投递、暂停和继续均不为关闭读取返回槽、查询函数表或虚拟展开。`native_owner` 是这份入场数据的有效期边界，不另存展开目标。x86 保留入场 SEH 链头，因为回调会有自己的登记。AMD64 保留可作为帧指针的非易失整数寄存器，关闭时当前回调的寄存器不能代替它们。无须为关闭保存浮点、XSTATE 或整份 CONTEXT。依据见 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170#caller-callee-saved-registers)和 [x64 动态栈帧](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170#stack-allocation)。

仅在关闭仍有在途原生调用的实例时，原线程在 GUEST 域计算展开目标。两种 AMD64 承载方式使用相同规则。普通调用从入场 SP 指向的真实返回槽取得调用方 PC，以入场 SP 加 8 为调用方 RSP。异常投递直接使用故障 PC 和入场 SP。关闭入口以此和入场非易失整数寄存器构造临时现场，调用 [RtlLookupFunctionEntry](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry)。有函数表项时取 [RtlVirtualUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlvirtualunwind) 的 EstablisherFrame，无表项时沿用[叶函数](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64?view=msvc-170#unwind-procedure)的 RSP。目标只用于本次真实展开。x86 直接使用入场链头。

`uc_close` 先调用 `runtime_close`。没有在途原生调用或其承载线程已经真实结束时，可以释放实例；否则只在原线程上用现有现场安装和 `uc_emu_start` 驱动 [RtlUnwindEx](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlunwindex)／RtlUnwind，完成真实 finally 与自有资源收尾后再释放。错误线程、当前 ABI 与保存的原生调用 ABI 不同，或正常停止但尚未到达关闭完成落点时，返回 `UC_ERR_RESOURCE`；UC 的实际错误原样返回。不释放仍被引用的实例、栈、映像或日志。被中断时当前 CPU 保留实际执行现场，脚本可沿普通执行接口继续。实际完成落点只把完成 PC 交给宿主，由实际执行帧的完成边界释放原生调用所有者；即使这次结束是从中断处公开继续，随后关闭也可直接释放实例。完成和释放之间不启动分析暂停。后端不保存待执行的 close 请求。guest 栈本身不满足 Windows 展开前提时，仍由 Windows 处理实际异常，不承诺修补其元数据或栈。

Python `Uc.close()` 只在 C 关闭成功后撤销 finalizer 和 handle。GC 同样调用 C 关闭；其失败可见，不把失败当成功，也不创建异线程清理任务。脚本必须在原线程显式关闭仍有原生调用的实例，再丢弃最后引用。Windows 对象和其它样本线程的同步仍由脚本负责。

```c
/* 当前调用线程；无项目锁/VEH。成功后 uc_close 才能释放实例。 */
uc_err runtime_close(uc_engine *uc);
/* 原线程 HOST，CPU 已停，无项目锁/VEH。只构造清理入口，入场数据由实例持有。
 * prepare 只布置入口；GUEST 关闭函数借用 entry，局部整数 CONTEXT 仅求展开目标。
 * boundary 给出实际 ABI 的关闭完成 PC。 */
void context_close_prepare(runtime_cpu_state_t *cpu, const runtime_native_entry_t *entry);
gaddr_t context_close_boundary(bool code64);
```

## 公开执行与返回

### 终结帧与返回边界

初始化提供初始 SP 和正常返回边界 `context_return_boundary`。脚本可将该边界作为 until，也可自行布置调用栈与停止地址。原生代码直接返回该边界时，汇编入口采集实际返回时的 CPU 现场，并回到本次公开执行帧。

初始调用帧与终结边界采用承载程序的 ABI：PE32 WoW64 为 x86 SEH，PE64 为 AMD64 展开帧。PE32 实例之后切入 AMD64，仍由 guest 的真实 AMD64 调用帧、函数表及系统分派决定异常搜索与展开。初始 x86 SEH 记录不成为 AMD64 终结帧；远返回栈中的 `[返回地址, CS]` 也不被改写为 AMD64 展开链。只有 Windows 实际到达对应 ABI 的公开终结帧才返回 `UC_ERR_EXCEPTION`；未到达时沿实际 Windows 未处理异常路径终止。后端不在 VEH 中替代该过程。

公开终结处理器只发起 Windows 真实展开；展开目标与进度由 Windows 的实际调用帧和工作现场持有。x64 以 `context_exception_boundary` 为 `RtlUnwindEx` 的目标 PC，该落点位于现有真实终结帧内；WoW64 保留 `RtlUnwind` 的调用续行与 SP 恢复，随后跳到同名异常完成落点。两条路径的系统依据见 [Windows 真实展开](windows-exceptions.md#真实展开与清理)。

```c
/* 承载线程的实际 GUEST 栈入口；采集现场后恢复本次 HOST 续行，不返回 GUEST。 */
__declspec(noreturn) void context_return_boundary(void);
__declspec(noreturn) void context_exception_boundary(void);
/* context 借用汇编采集帧；写入线程 NX 输入后恢复 HOST。 */
__declspec(noreturn) void context_public_return(CONTEXT *context);
```

两个完成落点共用现场采集，采集结果保留实际入口 PC。HOST 执行边界在循环入口和内层执行返回后消费该 PC：正常落点完成普通返回；异常落点使本次调用返回 `UC_ERR_EXCEPTION`，将公开 CPU 的 PC 归一到 `context_return_boundary`，并丢弃本执行范围尚未返回的参数日志记录。到达异常落点前不写终结错误、不丢弃该范围记录；普通分析停止保留 Windows 展开现场与当前 CPU，再次执行继续原展开。finally 中实际完成的 API 沿普通返回日志消费。

```mermaid
sequenceDiagram
    participant H as 公开终结处理器
    participant W as Windows 展开
    participant U as guest finally / 同一 Uc
    participant P as Python 脚本
    participant E as HOST 执行边界
    H->>W: 真实目标帧与异常完成落点
    W->>U: 调用展开处理器 / finally
    opt 分析停止
        U-->>P: 当前现场，UC_ERR_OK
        P->>U: 从保存现场继续
    end
    U-->>W: 返回实际展开帧
    W->>E: 完成展开，异常落点采集现场并恢复 HOST
    E->>E: 提交 UC_ERR_EXCEPTION，归一公开 PC，丢弃本范围未返回记录
    E-->>P: UC_ERR_EXCEPTION
```

### 实例状态

实例保存 guest 栈与当前 guest TEB 环境、必要仿真异常事实、syscall 续行和 region 版本；TB 的精确源字节由 TCG 拥有。每个字段按实际读取者和资源归属保留；初始化信息不作为执行完成状态。

## emu

| 项目 | 内部执行契约 |
|---|---|
| 地址 | guest 地址即本进程真实地址，不建立引擎私有 RAM；接管实例的内存接口直接作用于真实内存并按 X 权限登记 region（见 [region 接管内存接口](region.md#接管内存接口)），原生 API 消费的 guest 指针因此天然有效 |
| 归属与权限 | [region](region.md) 拥有 guest 归属及 X；Windows 提供提交、R/W、guard 与普通模块行为。取指只按 region 判定（[取指归属判定](region.md#取指归属判定)）：命中且 `current_x` 为真时仿真；命中但 `current_x` 为假时不执行该页，按 guest 取指 AV 投递（`ExceptionInformation[0] = 8`）；未命中即普通模块，交 dispatch 进入原生域，不查询模块、不新增登记 |
| 访存 | 仿真读写与取指字节按[真实地址访存模型](#真实地址访存模型)访问真实页：普通页直通，KUSER_SHARED_DATA 与本线程 TEB 环境字段改道，其余页经 GUEST 探测由 Windows 决定结果；原生代码直接访问真实页 |
| 共享页 | guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [time_shared_read](handlers/time.md#接口)，按时间视图及画像字段返回，其余字节为真实页内容，见 [时间与共享页](handlers/time.md#时间与共享页)；该页只读，仿真写入经探测得到 Windows 的 AV |
| TSC | 接管实例上 `RDTSC` / `RDTSCP` 的计数取 [time_tsc](handlers/time.md#接口)（`RDTSCP` 的 ECX 沿 Unicorn 原值）；Unicorn 2.1.4 允许对这两条指令注册 `UC_HOOK_INSN`（`qemu/target/i386/unicorn.c` 的指令 hook 白名单含 IN、OUT、SYSCALL、SYSENTER、CPUID、RDTSC、RDTSCP），注册时 hook 优先，与 CPUID 相同 |
| 现场 | Uc CPU 为公开接口及仿真的当前状态；同位数 CONTEXT 用于 Windows 交接和线程 handler 的调用栈转换，本次调用帧 `guest_context` 仅为安装输入；真实 TEB 不更换，GPR/段/x87/SSE 经 `NtContinue` 安装，段合法性与 CPL 交内核判定；x64 与 WoW64 x86 的 AVX/XSTATE 经 `CONTEXT_XSTATE` 与 `NtContinue` 提交；转移入口进入 GUEST 时安装样本 EFlags.TF，NX VEH 在保存原始副本后清除返回 ContextRecord 的 TF 并去掉调试组位，两者按[断点与单步](exception.md#断点与单步)配对；Dr0-Dr7 只是虚拟 CPU 寄存器值，不装入硬件 |
| 缓存 | 每实例翻译缓存与 TLB 归其 Uc；多实例共享同一地址空间与 region，各自按 region 发布版本同步。范围、权限、实际代码内容变化及 Flush 引发对应更新；原生代码与其它实例的写入按[代码一致性](#代码一致性)核对，不能继续执行旧译码 |
| hooks | CODE / MEM 类用户 hook 只消费仿真执行的指令与访存；原生 API、原生回调及其写入不产生 hook 回调，执行缓存由后端内部同步。`until` / `count` / `timeout` 按 Unicorn 原语义：`until` 在仿真到达该地址时停止，`count` 计 Unicorn 执行的指令（原生代码不由 Unicorn 执行，不计入），`timeout` 为本次公开调用起算的计时，原生调用期间照常计时，到期的停止请求按[执行入口](#执行入口与宿主续行)在控制返回后端后消费；故障、中断与特殊指令事件按[事件处理](#事件处理) |
| 线程控制 | Suspend/Resume 直接调用 Windows；Get/Set handler 在本次调用内读写目标虚拟 CPU，调用顺序和同步由样本负责；runtime 不维护控制状态 |

region 发布的全局版本 `region_version` 用于 region 与本实例映射/翻译的同步，只表达当前执行修订，不代表代码内容身份。后端必须在复用翻译前使其对应实际代码内容：本实例的仿真写入经代码页写慢路径失效，原生写入与其它实例的写入按 TB 的实际译码字节核对，两者均见下文[代码一致性](#代码一致性)。CODE hook 已缓存的旧指令长度不能用于证明新字节仍是同一指令；需要更新时先退出内层并失效、重译，再执行实际指令。

### 真实地址访存模型

接管实例没有引擎私有 RAM。访存补丁改写 TLB 填充，使 Unicorn 的软件 MMU 以 guest 地址直接访问本进程真实页。页状态取自 [common_query_guest](common.md#完整-guest-地址与原生-nt-辅助调用) 的查询结果与 region 的 X。TLB 项只缓存下表中的三类状态。

| 页 | TLB 项 | 访问 |
|---|---|---|
| 已提交、无 `PAGE_GUARD`、非 `PAGE_NOACCESS` 的普通页 | 直接项，读写权限取 Windows 当前保护（`PAGE_WRITECOPY` 系列视为可写，写时复制由 Windows 完成），取指另按 [region 取指归属](region.md#取指归属判定) | 生成代码直接读写真实地址 |
| KUSER_SHARED_DATA 页；本线程真实 TEB 中含环境字段的页（x64 TEB；WoW64 的 TEB32 与 TEB64） | 改道项，每次访问进入回调 | KUSER 读交 `time_shared_read`，写按下行探测；TEB 访问中与环境字段重叠的字节读写 `runtime_instance.sample`（TEB32／本机 TEB）或 `sample64`（PE32 的 TEB64）中的对应字段，其余字节读写真实页 |
| 其余页：`PAGE_GUARD`、`PAGE_NOACCESS`、未提交、保留或页状态查询失败 | 不缓存 | 每次访问经 GUEST 探测，由 Windows 决定结果 |

TEB 环境字段偏移按公开符号布局：x64 StackBase `0x8`、StackLimit `0x10`、LastErrorValue `0x68`、LastStatusValue `0x1250`、DeallocationStack `0x1478`、GuaranteedStackBytes `0x1748`。TEB32 另含 ExceptionList `0x0`，其余字段按相同顺序依次为 `0x4`、`0x8`、`0x34`、`0xBF4`、`0xE0C`、`0xF78`。布局依据为 Windows 11 26300 与 Wine 11.0 x64 / 新 WoW64 x86 的 ntdll、kernelbase 对应模块；Wine 的 `RtlGetLastNtStatus`、`RtlSetLastWin32Error`、`GetCurrentThreadStackLimits` 和 `SetThreadStackGuarantee` 分别使用上述错误值、栈基址 / 分配基址和栈保证大小偏移。GuaranteedStackBytes 的交接见[环境切换](#环境切换)。

后端不保存、安装或改道 x64 TEB.ExceptionList，仿真与原生代码直接读写其真实字节。[x64 异常分派](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)使用函数表与展开数据，该字段没有后端交接消费者。上述环境字段只对当前承载线程自身改道；仿真读取其它线程的 TEB 时，访问真实页。

**GUEST 探测**：本承载线程使用当前实际执行帧，只从同一 Uc CPU 读取本次 SP、EFLAGS 和 CS 段缓存表示的执行模式。PE32 WoW64 的页权限与原子探测按该实际模式选择入口：64 位 guest 走原生 AMD64 探测，32 位 guest 走 x86 探测；目标地址、访问宽度和 TEB 位置不决定入口 ABI。x86 探测及 PE64 的同 ABI 探测经 `context_enter_guest`，PE32 的 AMD64 探测经 `context_native_enter_probe`，均不携带异常记录。安装使用本次帧中的基础 CONTEXT，仅请求 CONTROL、INTEGER、SEGMENTS；PC 为后端 `.text` 探测例程，整数寄存器取本次操作数，SP 保持 guest SP。helper 所需选择子取实际平台 ABI，线性访问地址不重新应用一般 guest 数据段；样本 TEB 值仍由转移入口安装，不改变真实 API 交接的 guest 段语义。

探测不导出、安装或导入 guest FP/XSTATE，不建立系统扩展布局，也不写 NX CPU 输入。HOST ABI 续行仍由实际 HOST 帧的基础捕获及 NtContinue 恢复。精确访问异常只取得 EXCEPTION_RECORD 事实；未被 invalid hook 消费时，后端随后从 Uc 重新取得完整 guest CPU，在原故障指令现场正式投递 Windows。因此辅助现场不成为样本异常处理器的现场来源。完整原生 API、真实 callback、公开返回及正式异常投递继续使用完整 guest 状态。

探测访问指令前不压栈、不建帧；读为单字节读取，写为对该字节 `lock or` 0，取指按读处理。访问完成后，同 ABI 汇编或 AMD64 完成入口写入 `exception.code = 0`。完成入口保存即时 sample，再恢复本次 HOST 现场并返回调用方，不将探测辅助 PC 或寄存器导入 Uc，也不通过执行数据页制造返回异常。

```c
/* runtime.h；仅在当前实际 helper 边界读取，同一 Uc 保有其余全部权威状态。 */
typedef struct runtime_probe_cpu {
    uint64_t sp;
    uint32_t eflags;
    bool code64;
} runtime_probe_cpu_t;
void uc_win_x86_probe_cpu(uc_engine *uc, runtime_probe_cpu_t *out);
```

PE32 的高地址数据访问另以原生 AMD64 例程执行本次 1、2、4 或 8 字节的真实读写；页权限探测在选定的执行模式中仍使用单字节读／`lock or`。原子探测支持 1、2、4、8 与 16 字节，16 字节只执行一次 `lock cmpxchg16b`。PE32 x86 与 PE64 AMD64 的同 ABI 探测使用本次 HOST 栈上的 `runtime_probe_t`；PE32 AMD64 探测使用 `native_probe_t`。异常、结果、必要 CPU 输入、操作数和精确访问指令身份只在该次调用有效。`context_native_enter_probe(runtime_frame_t *, native_probe_t *)` 在真实 C64 帧内构造基础 CONTEXT，通过现有 native frame 的 probe 借用选择辅助输入，复用 HOST/TEB 安装及恢复。probe 不拥有正常 CPU 交接的输入、日志范围或 CPU 输出用途。PE64 没有值读写 probe 入口，普通直接访存沿原有路径执行。

若该访问在 Windows 中产生异常（AV、`STATUS_GUARD_PAGE_VIOLATION`、`STATUS_STACK_OVERFLOW` 等），我方 VEH 只在 `ExceptionAddress` 等于本次探测访问指令时认领：同 ABI 路径由本线程 `runtime_thread.probe` 标识本次探测，PE32 AMD64 路径由当前原生执行帧的 `probe` 标识。VEH 将异常码、真实参数数量与全部有效参数写入 `probe.exception`，再将现场改为对应的探测完成入口并继续执行。完成入口恢复本次 HOST 现场。认领发生在样本 VEH 之前，因此样本处理器看不到探测本身的异常。

```c
/* runtime.h：普通与原子探测共用的内部异常事实；探测返回失败时nparams与information[0..nparams)有效。
 * 参数容量与 Windows EXCEPTION_RECORD 一致。 */
typedef struct runtime_memory_exception {
    uint32_t code, flags, nparams;
    uint64_t address; /* 访存故障投递时取 guest 故障指令地址，CPU 故障由 runtime_exception_convert 填写 */
    uint64_t information[15];
} runtime_memory_exception_t;
typedef struct runtime_memory_fault {
    runtime_memory_exception_t exception; /* 普通／原子访问的本次故障；先由 hook 消费 */
    uc_err error; /* 实际异常与页状态确定的无效内存 hook 分类 */
} runtime_memory_fault_t;
typedef enum runtime_access {
    RUNTIME_ACCESS_READ,
    RUNTIME_ACCESS_WRITE,
    RUNTIME_ACCESS_FETCH,
} runtime_access_t;
typedef enum runtime_access_result {
    RUNTIME_ACCESS_RETRY,  /* Windows 完成访问，重新取得页面状态 */
    RUNTIME_ACCESS_NATIVE, /* 普通模块取指，已提交原生交接请求 */
    RUNTIME_ACCESS_FAULT,  /* fault 在本次调用栈，尚未提交实例异常 */
} runtime_access_result_t;
runtime_access_result_t runtime_access_result(uc_engine *uc, uint64_t address,
    runtime_access_t access, runtime_memory_fault_t *fault);
/* 无效内存 hook 未处理后才提交实际异常，写入故障退出；调用方完全退出内层后交 Windows。 */
void runtime_memory_fault(uc_engine *uc, const runtime_memory_exception_t *exception);
/* PE32 HOST 无法直接解引用的高地址访问；在实际 GUEST 环境读取／写入一次。
 * 当前承载线程，无项目锁；false 时 fault 为本次真实结果，read 的 value 不可消费。
 * 调用方沿同一无效内存 hook／重试／故障提交边界处理结果。 */
bool runtime_memory_read(uint64_t address, unsigned size, bool fetch,
    uint64_t *value, runtime_memory_fault_t *fault);
bool runtime_memory_write(uint64_t address, unsigned size, uint64_t value,
    runtime_memory_fault_t *fault);

/* runtime_int.h：一次 GUEST 探测的输入与结果；位于发起层的宿主栈，本承载线程写输入、读结果；VEH 写结果。
 * 有效期为本次 context_enter_guest 调用。runtime_thread.probe 在进入前指向它、返回后置 NULL，只由本线程读写。 */
typedef struct runtime_probe {
    uintptr_t address;       /* 本次访问在该页上的首个地址 */
    uint32_t write;           /* 汇编读取DWORD；写为true，读与取指为false */
    runtime_memory_exception_t exception; /* 普通probe以STATUS_PENDING发起、汇编完成时置0；原子probe初始为0，VEH故障时写真实异常事实 */
    const uint8_t *instruction; /* 本次选定的唯一实际访问指令，VEH精确匹配 */
} runtime_probe_t;
/* 本承载线程、已有活动层、无项目锁、非VEH；true为访问完成，false时*out为本次真实异常事实。
 * 输出由调用方拥有，只在本次访存结果消费期间使用；不保存探测辅助指令地址。 */
bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out);
/* context_native.h / runtime_int.h：PE32借用当前HOST帧；成功定义result，失败定义exception。 */
typedef struct native_probe {
    runtime_memory_exception_t exception;
    uint64_t result[2];
    uint64_t instruction; /* 本次唯一实际访问指令的完整地址 */
    runtime_probe_cpu_t cpu; /* 本次 Uc 的 SP、flags、执行模式 */
    uint64_t entry, address, r8, r9, r10, r11; /* 本次 helper 的 PC 与整数操作数 */
} native_probe_t;
void context_native_enter_probe(runtime_frame_t *frame, native_probe_t *probe);
/* .text中的薄完成入口；原访问已完成或精确VEH已写exception，取即时sample后恢复HOST，不导入辅助CPU。 */
__declspec(noreturn) void context_probe_return(void);
```

两种探测都通过 `exception.code` 表达完成或实际异常，不另存一份 `status`。同 ABI 探测的 x64 / x86 汇编、PE32 AMD64 探测的完成入口按各自结构布局写入该字段。VEH 按 Windows 的真实 `NumberParameters` 复制有效参数，消费者使用同一计数。[EXCEPTION_RECORD 官方定义](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)给出 15 项容量，并说明 `EXCEPTION_IN_PAGE_ERROR` 的第三项为底层 NTSTATUS。

实际访存异常保存在 `runtime_memory_exception_t` 中，不另设公开查询接口。投递时取实际 CPU 的故障 PC，保留 Windows 探测产生的异常码及有效参数。CPU 指令事件使用独立的故障事实，转换归 [exception](exception.md#cpu-故障事实与记录转换)；普通 NX 只保存现场及环境。

| 探测结果 | emu 的动作 |
|---|---|
| 完成（含 Windows 完成栈增长、写时复制） | 重新查询页状态并按上表缓存后重试本次访问；探测完成例程取得的即时 `sample` 已含 Windows 更新后的栈界限 |
| `STATUS_GUARD_PAGE_VIOLATION` | Windows 已消费该页 guard；按[一次性 PAGE_GUARD](exception.md#一次性-page_guard) 以本次 guest 指令现场投递 |
| `STATUS_STACK_OVERFLOW` | 按[栈增长与栈溢出](exception.md#栈增长与栈溢出)以本次 guest 指令现场投递 |
| AV 及其它异常码 | 保留探测取得的异常码、实际参数数量和全部有效参数，以本次 guest 指令现场投递；AV 按[访问违例](exception.md#访问违例)处理，其它异常沿用原异常码 |

访存处理契约：访存实际结果先保存在本次调用栈，故障交对应无效内存 hook 消费；修复后重新取得地址、权限和 TLB 状态重试，只有未处理的故障才写入实例唯一异常并退出。已提交但保护阻止访问分类为 PROT，未提交／未映射分类为 UNMAPPED；保留原 Windows 异常记录，不二次探测已消费的 guard。公开调用和内部线程根均将实际故障投递 Windows。样本处理器可修复或修改现场继续；最终未处理异常按[终结帧与返回边界](#终结帧与返回边界)处理。

PE32 HOST 的高地址页使用既有 TLB 慢访问标记，完整 guest 地址仍是 TLB 与翻译页键，不转换为宿主指针。实际取指、读与写通过上述 GUEST 访问入口取得值或异常；低地址页继续直接访问真实页。高地址代码页同样使用原 `PageDesc` 和 SMC 失效流程，不建立另一份 guest 内存映像。

```mermaid
flowchart TD
    access[样本访存，取得当前页面与逻辑 X] --> event[消费对应普通访存 hook]
    event --> reload[丢弃 callback 前局部地址与 TLB，重新取得本次访问状态]
    reload --> ready{本次访问可完成？}
    ready -->|是| done[完成访问，结果由当前 Uc 消费]
    ready -->|否| probe[GUEST 精确探测，保存本次 Windows 故障]
    probe --> invalid[对应无效内存 hook]
    invalid -->|修复且继续| reload
    invalid -->|未处理| fault[写实例唯一故障，完全退出内层后投递 Windows]
    invalid -->|stop 或改 PC| control[消费 UC 既有停止或重取指状态]
```

页面权限与改道分类分别由实际消费者取得：TB 内容比较只消费 Windows 页面状态和 region 的逻辑 X，不计算 TEB 改道分类；TLB 填充及原子直接路径选择再取得改道分类。TEB 改道在一次访问内借用当前实例和实际 TEB 地址，逐字节匹配不重复定位线程。

**TLB 失效点**：本承载线程在每次 NX 返回 HOST、处理全局 `region_version` 变化，以及本实例内存操作实际完成后同步 TLB。实际访存 hook 返回后，后端丢弃本次 helper 缓存的地址、权限和 TLB 项，重新取得访问状态，不只等待下一轮 vm_start。

若本线程仿真期间，其它线程以原生代码释放正在访问的页，或将该页改为不可访问，直接 TLB 项仍指向该页。由此产生的宿主访存异常不属于我方认领范围，由 Windows 结束进程；这一边界与原生程序中的同类跨线程竞争一致。

### 原子 RMW

接管实例共享同一个 Windows 真实地址空间。managed 翻译使用并行内存语义，LOCK 与隐式 XCHG 通过真实原子操作完成，不得退化为独立的 load/store。普通 `uc_open` 实例保持原翻译分支。RMW 的 cmpxchg、xchg、算术/位操作及 min/max 使用真实 CAS 的结果，不以非原子读取替代。guest cmpxchg 直接以原比较值和替换值执行一次真实 CAS，以 observed 取得实际 old，并据比较结果确定 new；比较不匹配也是本条指令的真实完成，不进入提交重试。其余需从旧值计算 new 的操作使用 CAS 循环，old/new 取自最终提交。实际访问故障沿原 invalid hook 和重试边界处理。

```mermaid
flowchart LR
    read[READ hook，stop 可取消] --> view[实际地址、权限与代码页交接]
    view --> cas{普通对齐 R/W 直接页？}
    cas -->|是| host[使用正确宽度的主机 CAS 循环]
    cas -->|否| guest[GUEST 精确 probe 执行真实 CAS]
    guest --> fault{Windows 实际结果}
    fault -->|异常| event[现有访存故障 / 用户无效访存 hook / Windows 投递]
    fault -->|完成| result[一次原子提交的 old/new]
    host --> result
    result --> after[READ_AFTER 报告实际 old]
    after --> write[WRITE 报告实际 new]
    write --> use[本条结果寄存器与标志写回]
    use --> retire{实际退出请求？}
    retire -->|否| next[下一条指令]
    retire -->|是| exit[保留显式 PC 改写，否则 PC 指向下一条；退出当前执行]
```

**WinUc 专属的原子 RMW hook 时点**：READ 仍发生在实际提交前，stop 可取消本次提交。真实原子操作提交后、guest 使用结果前，后端按 READ_AFTER、WRITE 的顺序，各报告一次实际 old 和 new。WRITE 继续使用既有回调原型，令 value=new，不增加 old 参数。

size=16 时仍沿用 int64_t value，只携带 old/new 的低 64 位；CPU 的 CAS 比较与结果始终保留完整 lo/hi，不新增长期快照。CAS 内部重试不重复触发 hook。READ_AFTER/WRITE 中的同地址修改、stop 或嵌套执行都发生在原子操作提交之后，不回滚或重复提交该操作。回调重新读取内存时，可以看到其它真实线程的新写入，因此不保证读值等于事件中的 new。普通 Uc 与 managed 非 RMW 操作保持原 hook 时序。

post 回调请求停止时，本条指令必须先写回实际结果寄存器与惰性 flags，再在下一条指令执行前退出。停止 PC 指向下一条指令，从该 PC 恢复时不重复提交 RMW。若回调通过原寄存器接口显式改写 PC，并设置了 `quit_request`，退出时优先保留该 PC，不用顺序执行的下一 PC 覆盖它。

该指令退休边界读取既有 `cpu_loop_exit_requested`，同时响应当前实际的 stop、timeout 及退出请求，不只检查 hook 的 stop 标记。无论是否安装 CODE hook，执行都沿同一边界退出，不通过 GETPC 恢复到已提交的原子指令。

```c
/* DisasContext设计摘录：仅翻译本条指令期间有效，无共享运行时状态。 */
bool win_atomic_rmw; /* 原子操作生成点置位；insn_start清除；正常指令末尾消费 */
/* helper.h / mem_helper.c：只由managed原子指令在结果与flags写回后生成调用。
 * 有实际退出请求时保留quit_request的PC，否则设置next_eip；清除旧PC同步标记后直接退出。
 * 无项目锁，不重放指令，不恢复当前helper的GETPC。 */
void helper_win_atomic_retire(CPUX86State *env, target_ulong next_eip);
```

对于普通、已提交、可读写且对齐的真实页，后端按主机实际可直接执行的宽度使用主机原子 CAS：PE32 HOST 的直接路径处理低地址的 1/2/4/8 字节操作；64 位 HOST 还直接处理 16 字节操作。其余访问在当前 guest 执行模式的探测入口完成一次真实 CAS；PE32 的 64 位 guest 即使访问低地址也使用 AMD64 入口，32 位 guest 使用 x86 入口。未对齐、跨页、TEB 环境字段改道，以及 guard、只读或未提交页的访问，由同一承载线程执行 GUEST 探测，交真实处理器和 Windows 决定访问结果与故障。

探测先安装 sample TEB，再在原真实地址执行；它不拼接两次访问，也不以“不支持”为由拒绝有效的 x86 访问。内部 probe 暂时清除 TF，原 Unicorn CPU 的 TF 与指令退休语义保持不变。后端只认领本线程本次选定访问指令的异常身份。

```c
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* 16字节操作使用两项，小宽度只用lo */
} runtime_atomic_value_t;
/* runtime.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value, runtime_atomic_value_t *observed);
/* 同承载线程进入GUEST执行一次真实CAS；true仅表示访问完成，CAS是否匹配由observed与compare判断。 */
bool runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault);
```

`runtime_atomic_cmpxchg_probe` 在本次 HOST 调用帧提供 `observed` 结果槽，以专用参数寄存器传其地址（x64 RSI、x86 ESI；CAS 使用 RAX/RDX/RBX/RCX 或 EAX/EDX/EBX/ECX 操作数）。`.text` 完成入口在首个 C 调用或寄存器重用前写出真实结果：x64 写 RAX/RDX 的 128 位，x86 将 EAX/EDX 合成低 64 位；helper 按实际宽度消费并归一化未使用位。精确探测异常只写 exception，失败不消费 observed，输入 Uc CPU 不被辅助现场覆盖。

```c
/* .text薄入口：先写真实CAS observed，再取得即时sample并NtContinue恢复本次HOST续行；不制造NX。 */
__declspec(noreturn) void context_atomic_probe_return(void);
```

输入与结果仅在本次 helper 调用栈有效；probe 进入前发布于本线程 `runtime_thread.probe`，返回后摘除。普通与原子故障共用 `runtime_memory_exception_t`，`uc_err` 分类只供无效内存 hook 选择事件类型；原地址供用户 hook 使用。hook 未处理后，普通路径与补丁的 `win_atomic_cas` / `win_atomic_failed` 经 `runtime_memory_fault` 将全部有效异常参数写入实例唯一 `exception`，完全退出内层后投递 Windows。失败 CAS 不算提交；代码页原子写复用 Unicorn 的精确 SMC 失效，其他 TB 在各自入口消费实际源字节。

### 代码一致性

**本实例的仿真写入**：Unicorn 原有的 SMC 检测依赖引擎私有 RAM。建立 TLB 项时，它按 RAM 块脏页位图（`cpu_physical_memory_is_clean`）给写入口加上 `TLB_NOTDIRTY`。随后，慢路径 `notdirty_write` 经 `uc->memory_mapping` 查到所在 `MemoryRegion`，只有该区域带 `UC_PROT_EXEC` 才失效翻译块（2.1.4 `qemu/accel/tcg/cputlb.c`）。接管实例没有 RAM 块与 `MemoryRegion`，因此不能使用这条路径。

接管实例复用 Unicorn 的 `PageDesc.first_tb` 判定页面是否仍有翻译块。翻译块的页键直接取完整 guest 地址。Windows 构建的 RAM 偏移与翻译块页键使用 64 位整数，宿主指针仍使用 `uintptr_t`；页描述表覆盖 `TARGET_PHYS_ADDR_SPACE_BITS`，x86-64 目标为 52 位，不因 PE32 HOST 收窄。普通 Uc 的 RAM 偏移仍定位引擎分配的 RAM，接管实例的页键则定位真实 guest 地址，两者共用原有稀疏页树与失效流程。

| 时点 | 动作 |
|---|---|
| 生成翻译块 | 沿原 `PageDesc` 链登记块覆盖的页，并清除本实例该页 TLB 写入口 |
| 填 TLB | `PageDesc.first_tb` 非空时写入口带 `TLB_NOTDIRTY` |
| `notdirty_write` | 接管实例不查 `memory_mapping`，以实际写入地址和长度调用原精确 SMC 失效流程；该页已无翻译块时写入口恢复直通 |

翻译器保存本次实际解码所读的字节，TB 只保留 `[pc, pc + size)` 的副本；副本与该 TB 的 JIT 存储共同分配和回收。不存在 runtime 代码页数组、整页副本、内容代次或写入通知。普通 `uc_open` 实例仍走原路径。

| 实现项 | 位置与行为 |
|---|---|
| 核对 | 脚本显式请求缓存及实际 TB 入口（含直链）消费覆盖页的 Windows 页面状态、region 逻辑 X 和精确字节。执行用的缓存查找交由实际 TB 入口处理。变化时失效相交 TB 并解除旧直链；实际 AV / 分页读失败交重译后的正常取指路径处理，不扩大读取到未执行页 |
| 按页结束翻译块 | 接管实例的下一条指令起于另一页时结束本块；跨页的单条指令仍属本块，其两页均保留实际取指语义 |

**原生写入与其它实例的写入**在下一次实际 TB 入口消费，包括同页直链循环；不要求写者通知后端。执行方同步仍由样本负责，不暂停线程或替样本建立同步。

**停止与取指顺序**：`until` 与已用尽的 `count` 在查找或翻译下一块前消费；翻译块的指令上限受本次剩余 count 限制。直链入口同样先消费停止与剩余预算，再读取代码事实。停止前不探测下一条指令所在页，不触发其 guard 或访存异常；内部失效重试仍沿既有计数器处理未完成指令。

**执行资格变更**：现有缓存命中核对同时消费 Windows 页面状态与 region 逻辑 X；字节不变也不能复用已经失去执行资格的 TB。WinUc 的 CODE／BLOCK 回调统一经现有 helper，覆盖单 hook 内联原先绕过 helper 的路径；CODE／BLOCK 及提交前 MEM 回调返回后消费实际运行 TB 的内容及执行资格变化，失效受影响 TB 并解除旧直链，复用内部 quit 与重取指。相同保护且代码未变不触发反复重译。实际停止、原生转移及故障先于内部重试消费；内部重试不返回脚本，不重建公开执行层、不重置 count／timeout，也不暂停和恢复样本线程。普通 Uc 保留既有 inline 优化。

**当前指令退出边界**：在 callback 调用栈中，通过 UC 既有的 TB 定位信息与 `tb_flush_count` 判断当前 TB 是否仍然有效；整体 flush 后不再从已撤销的索引查询当前 TB，直接退出旧执行并重取指。内部重试不重复消耗尚未完成指令的 count，BLOCK 前尚未计数与 CODE／提交前 MEM 已计数的时点分别处理；已退休指令和已提交原子操作不回退。显式 PC 写入的 `skip_sync_pc_on_exit` 仅覆盖这一次退出，内部继续前结束其有效期，后续故障恢复实际现场。复用既有计数器、退出标记和 timer，不新增全局计数、控制模型或 hook 收尾协议。TB 缓冲区耗尽仍消费 REQUEST 路径。

```c
/* 架构无关 hook helper 读取已有代次；不另存实例状态，均为内部非导出接口。 */
unsigned uc_win_tb_flush_count(uc_engine *uc);
/* flush_count 为 callback 前代次；counted 为本条未完成指令已经过 count hook。 */
void uc_win_hook_return(uc_engine *uc, uintptr_t jit_return,
                        unsigned flush_count, bool counted);
```

执行准备保留真实访存与停机语义：[Unicorn 集成补丁](../patches/unicorn-win-integration.patch) 保证写 hook 请求停止后不继续 store、实际访问失败立即退出；执行入口与访存使用同一份后端接口。

Unicorn 2.1.4 内置 QEMU 5.0.1，其 TCG 特性表将 AVX、AVX2、FMA、F16C 列为缺失（`qemu/target/i386/cpu.c`）。x86 翻译器虽然解码 VEX 前缀，但只有 BMI1 / BMI2 指令读取 VEX.vvvv。VEX.L=1（256 位）编码在 `gen_sse` 中转至 `illegal_op`；VEX.L=0（128 位）编码则进入旧式两操作数 SSE 路径，忽略 vvvv 指定的第二源。例如，`vpxor xmm0, xmm1, xmm2` 会被计算为 `xmm0 ^= xmm2`，静默产生错误结果；依据为 2.1.4 源码 `translate.c` 的 VEX 前缀解码与 `gen_sse`。

补丁将 BMI1 / BMI2 以外的全部 VEX 编码指令按非法指令处理，与 AVX 未启用时真实处理器对 VEX 指令产生 #UD 的行为一致。因此，仿真执行中的 AVX / AVX2 / FMA 等指令均按非法指令处理。hook 未处理时，后端按[事件处理](#事件处理)投递 `STATUS_ILLEGAL_INSTRUCTION`。CPUID 按 [hardware](handlers/hardware.md#cpuid) 取宿主与型号可解码特性的交集，不报告这些特性。

原生 API 内部的 AVX 由真实 CPU 执行。x64 与 WoW64 x86 的现场交接按 [common](common.md) 保存、安装 YMM 上半部；执行故障按下文事件处理契约交给 Windows。

### x64 跳转缓冲区

QEMU 以 `sigsetjmp` / `siglongjmp` 从 helper 与译码器跳回执行循环或译码入口；全部调用点都在同一线程内跳回仍存活的帧：

| 调用 | 位置 | 缓冲区 |
|---|---|---|
| `sigsetjmp` | `cpu_exec`（`qemu/accel/tcg/cpu-exec.c`）、`uc_invalidate_tb`（`qemu/accel/tcg/translate-all.c`）、`disas_insn`（`qemu/target/i386/translate.c`） | `uc->jmp_bufs[nested_level - 1]`（`include/uc_priv.h`）、`DisasContext.jmpbuf`；`CPUState.jmp_env`（`qemu/include/hw/core/cpu.h`）在 2.1.4 中不被使用 |
| `siglongjmp` | `cpu_loop_exit`（`qemu/accel/tcg/cpu-exec-common.c`）、`advance_pc` 指令超长（`qemu/target/i386/translate.c`） | 同上 |

x64 CFG 进程中的 CRT `longjmp` 要求跳转缓冲区通过栈界限及 Frame 检查；Frame 为 0 的不展开路径触发 `FAST_FAIL_INVALID_SET_OF_CONTEXT`，非零 Frame 则进入系统展开。Unicorn 的 JIT 帧没有可供该路径使用的展开信息，因此执行循环使用下述不展开的专用跳转。

机制依据为 MSVC 14.44 的 `crt/src/vcruntime/jbcxrval.c` 及 Windows 11 26300 x64 `vcruntime140.dll` 14.44.35211.0 的模块实现：`longjmp` 调用 `__except_validate_jump_buffer`；CFG 启用且 RSP 不在 TEB 栈界内或 `JB_FRAME == 0` 时执行 fast-fail。

x64 clang-cl 构建改用 `qemu/util/setjmp-wrapper-win32.asm` 中自有的 `uc_setjmp` / `uc_longjmp`，完全不经过 CRT。`qemu/include/sysemu/os-win32.h` 的 MSVC x64 分支将 `sigsetjmp(env, 0)` 定义为 `uc_setjmp(env)`，将 `siglongjmp(env, val)` 定义为 `uc_longjmp(env, val)`。该分支不重定义全局 `setjmp` / `longjmp`；`tests/unit/acutest.h` 等仍使用 CRT 版本。

clang-cl 下，`uc_setjmp` 声明带有 `__attribute__((returns_twice))`，使编译器按 setjmp 处理调用点的寄存器分配。MSVC cl 没有等效属性，只对名为 `setjmp` / `_setjmp` 的函数作此处理。因此，本项目构建入口限定使用 clang-cl，不支持 cl 构建，见根目录 `CMakeLists.txt`。x86 与 MinGW 分支保持原实现。

`sigjmp_buf` 仍为 `jmp_buf`，沿用 `_JUMP_BUFFER` 的 256 字节布局，保存项与 vcruntime 快路径（`__longjmp_internal` 的不展开分支）逐项等价：

| 偏移 | 内容 | `uc_setjmp` | `uc_longjmp` |
|---|---|---|---|
| 0x00（原 Frame） | 影子栈指针 SSP | `rdsspq`；影子栈未启用时 `rdsspq` 为 NOP，存 0 | 当前 SSP 非 0 时以 `incsspq`（每次至多 255 项）弹出到保存值；为 0 时跳过 |
| 0x08–0x48 | rbx、rsp（调用方 rsp + 8）、rbp、rsi、rdi、r12–r15 | 保存 | 恢复 |
| 0x50 | rip（返回地址） | 保存 | 最后跳转 |
| 0x58 / 0x5C | MXCSR / x87 控制字 | `stmxcsr` / `fnstcw` | `ldmxcsr`；`fnclex` 后 `fldcw` |
| 0x60–0xF0 | xmm6–xmm15 | 保存 | 恢复 |
| 返回值 | — | 0 | `val`，为 0 时改为 1 |

跳转不执行中间帧的终结处理，也不经展开；调用点之间只有 QEMU C 帧与 JIT 帧，不依赖展开。影子栈处理只在进程启用 CET 用户态影子栈时生效；接管实例在影子栈进程中按[平台约束](exception.md#平台约束)致命终止。


## 定制接口

初始化和完整运行复用 `uc_ctl`，不导出单独的初始化或执行函数。`uc_open` 仍只创建普通实例；Windows Python 的 x86 `Uc` 构造随后接管同一实例。非 Windows Python 保留原 UC 路径，接受但不消费 `path` / `base`，不装载 PE，也不尝试启动 Wine。

```c
typedef struct uc_win_info {
    uint64_t image_base, entry, tls_callbacks;
    uint64_t sp, return_address;
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 本线程、无锁/非 VEH；entry 为实际 VA，tls 为 int，completed 为 int 输出。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 3), entry, tls, &completed);
```

INIT 的三个参数分别为 `const wchar_t *`、`uint64_t`、`uc_win_info *`。path 为 NULL 时只建立接管实例；否则装载样本，不执行初始 TLS、DllMain 或入口。base 为 0 时由 Windows 选址，非 0 时为首选请求，实际地址通过 image_base 返回。无 PE 入口时 entry=0。mode 与 Windows Python 位数匹配；CPU 保持 lazy 初始化，可在首次 CPU 操作前设置型号。

INIT 成功才写 info；实际栈创建失败返回 UC_ERR_NOMEM，装载失败返回 UC_ERR_MAP，调用者仍拥有原 uc_open 句柄并通过 uc_close 释放已取得的实例资源。后端全局初始化的致命失败按 common 契约处理。Python 构造失败立即关闭本次实例，不交付对象。

RUN 为完整运行，不接受 until、count 或 timeout；本次暂不使用原分析 exits 配置，返回后恢复其启用状态。仅使用当前实例取得的映像，未装载映像的实例可从显式 entry 运行脚本写入的代码，不借用其它实例的 PE/TLS。默认依次调用当前 PE 数组中的全部初始 TLS callbacks，再调用指定入口；tls=0 跳过初始 TLS。TLS 以 `(image_base, DLL_PROCESS_ATTACH, NULL)` 调用；DLL 入口以 `(image_base, DLL_PROCESS_ATTACH, startup_context)` 调用。x86 自动建立 stdcall 栈，x64 自动建立寄存器参数、对齐栈和 shadow space。DLL 入口为 PE 入口（可含 CRT），不是另行查找导出 DllMain。EXE 执行 PE 启动入口，首参数为本进程 PEB，由 CRT 取得 main/WinMain 参数；初始栈返回地址为本实例返回边界。

RUN 在同一个公开执行帧中推进各阶段，阶段正常返回及内部缓存退出不返回 Python，不触发阶段间分析暂停。DLL BOOL=FALSE 时结束并返回 UC_ERR_MAP，不补造系统 loader 的 detach/卸载流程；其它实际执行错误返回原 uc_err。正常 DLL 入口返回后恢复启动 CONTEXT；其默认续行是本实例返回边界，入口修改 PC/SP 等字段后执行修改后的续行。EXE 的启动 CONTEXT 指向指定 PE 入口；TLS 完成后恢复它并继续运行。原生 ExitProcess 等仍直接结束承载进程，不能变成库返回。

启动 CONTEXT 的存储由实例在首次 RUN 取得，后续 RUN 重新建立本轮内容，uc_close 释放；通过 common 的系统布局和 CPU 转换建立，不借用 HOST 续行或 Unicorn CPU-only context。它是样本可读写的启动续行输入，不是另一份当前 CPU；恢复之后当前 CPU 仍由 Uc 唯一拥有。分析映像不是系统启动装载，DLL 的默认续行是分析返回边界，不冒充承载 Python 进程的初始线程现场。普通 DLL 返回以完成本轮启动为结束；不额外等待或终止样本线程。

RUN 正常完成置 completed=1；显式 emu_stop 在阶段未完成时取消本轮并置 completed=0，保留当前 CPU、Windows 在途帧和启动 CONTEXT，后续可用 emu_start 手动继续。取消不会自动继续剩余启动阶段，不建立恢复计划。异常或 hook 错误立即退出，不推进下个阶段。再次 RUN 是重新启动调用序列，不是继续取消的调用；同步及在途帧生命周期由调用方遵守实例关闭契约。

平台依据：[DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)、[TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)、[x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170)。启动 DLL 的第三参数指向 CONTEXT 的系统观察及适用边界见 [loader](loader.md#装载)；Wine 11.0 的 ntdll loader 的 LdrInitializeThunk/process_attach 传递启动 context，而 call_tls_callbacks 独立传 NULL，见 [Wine 11 loader](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/loader.c)。

### 接管实例上的接口

Python 脚本通过 Uc 的执行、停止、寄存器、context、内存、hooks 及控制方法使用 UC 能力；需要适配的方法由 Uc 接管，并由底层完成真实内存、缓存、事件和 Windows 续行的衔接。底层复用 Unicorn C 接口，不保留额外定制执行/装载/内存/异常查询函数。各能力的行为按所属模块定义，不由与普通 Uc 的差异推导补齐、裁剪或另设接口的要求。

### WoW64 CPU 与混合执行

接管实例的创建模式只决定初始调用 ABI，不作为后续指令译码或 CPU 传输的位宽。WoW64 的 x86 初态属于 IA-32e compatibility mode；当前执行方式由同一 Uc CPU 的 CS 描述符及架构标志决定。远跳转、远调用、远返回与 IRET 使用 Unicorn 原有架构语义，模式改变不创建第二个 Uc，也不重置执行限制。普通 `uc_open` 实例保留上游行为。

CPU 是全部寄存器与段缓存的权威所有者。原生交接的固定传输格式包含完整 16 项 GPR、64 位 PC、EFLAGS、ES/CS/SS/DS/FS/GS 段缓存及完整 x87/SSE/AVX 状态；compatibility mode 期间也保留其不可直接寻址的扩展寄存器。该格式只服务当前交接，不成为另一份长期 CPU。Windows 现场未包含的寄存器不能因创建模式为 32 位而清零；现场转换先取得当前 Uc 输入，再合入 Windows 实际提供的组。

```c
/* runtime.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;
typedef struct runtime_cpu_state {
    uint64_t gpr[16], pc;
    uint32_t eflags;
    uint8_t fx[512], ymmh[256];
    runtime_cpu_segment_t segment[6];
} runtime_cpu_state_t;
```

`fx` 为 FXSAVE 表示，包含完整 ST0–7、XMM0–15、控制状态、FIP/FDP/FOP；FIP/FDP 的字段形状按本次 CS 的实际执行方式选择。`ymmh` 保留 YMM0–15 的上半部。`uc_win_x86_state_get` 定义整个传输值，`uc_win_x86_state_set` 安装给同一 CPU 并同步段缓存与译码标志；两者仅由持有该 Uc 的线程调用，不在持锁或 VEH 内运行。

```c
/* 当前线程、无项目锁、非 VEH；由 Windows 适配填写本次初态，存储归调用方。 */
typedef struct runtime_x86_platform {
    uint64_t teb32, teb64;
    runtime_cpu_segment_t segment[6];
    runtime_cpu_segment_t code64;
} runtime_x86_platform_t;
void runtime_x86_platform(runtime_x86_platform_t *out);
```

完整平台初态及其段描述符用于后端平台初始化和 CPU attach。后续现场捕获按本次 Windows CONTEXT 的有效组读取实际选择子及描述符；TEB 字段访问只取得当前线程所需的真实 TEB 地址，不重新采集平台段初态，也不新增线程期地址副本。Unicorn 为本实例取得用户段描述符存储，CPU 释放时归还；真实 Windows GDT 与 TEB 仍由系统持有。公开段寄存器写入按当前 GDTR/LDT 的实际描述符更新段缓存，描述符观察读取不需要活动执行帧。失效的描述符、权限或实际读取失败按 UC 寄存器接口返回异常错误，不改变 CPU。

接管实例及其 `uc_context` 的寄存器接口支持完整 x86-64 寄存器集合，同时保留 UC 同名 32/16/8 位别名、batch 与 context 读写。context 保存、恢复直接使用 Unicorn CPU 映像，包含段缓存与当前模式；context 的内部访问能力随 context 自身存活，不借用源 Uc 的生命周期。`emu_start(begin, ...)` 将完整 begin 写入当前 CPU，停止后在 64 位代码中继续执行时不截断 PC。`uc_query` / `ctl_get_mode` 仍报告创建模式，当前译码方式由 CPU 架构状态表达。

### 事件处理

WinUc 中 CPU 事件先交原 Unicorn 用户 hook；`UC_HOOK_INSN_INVALID` 返回已处理、或 `UC_HOOK_INTR` 回调已被调用时，保留原消费语义。普通与原子访存故障先交对应无效内存 hook，修复后重试。未被 hook 消费的 CPU 与访存异常均完全退出内层，由 runtime 在样本环境中投递 Windows；CPU 异常由[故障事实转换](exception.md#cpu-故障事实与记录转换)取得记录，访存保留实际探测记录。样本处理器可继续执行或展开，原生 API 自己产生的异常及真实 callback 继续沿 Windows 分派。

只有异常仍未处理、Windows 已向公开实例的真实终结帧完成展开并到达异常完成落点，才返回 `UC_ERR_EXCEPTION`；非法指令和访存异常也遵循该终结结果，不再提前返回 `UC_ERR_INSN_INVALID` 或 PROT / UNMAPPED。内部线程根的最终未处理异常沿 Windows 终止。普通 Uc 的原 Unicorn 错误返回不变；停止、count、until、timeout 与嵌套调用仍由既有执行控制处理。

### Python 绑定

Python 绑定复用原始 `Uc` 类及其架构子类，不提供 `WinUc` 类或兼容别名。构造不执行绑定/DLL 版本匹配预检。

```python
class Uc:
    def __init__(self, arch, mode, cpu=None, *, path=None, base=0): ...
    def run(self, entry=None, *, tls=True) -> bool: ...
    def close(self): ...
```

Windows Python（sys.platform == 'win32'，包括 Wine 启动的 Windows Python）的 x86 Uc 经 uc_open / UC_CTL_WIN_INIT 接管；其它宿主及架构使用原 uc_open 路径。检测依据是运行解释器的实际平台，不检测 Wine 环境变量、发行版或 DLL 符号。path 支持字符串及 PathLike，base 为首选请求。Windows 后端按对应位数 Windows wheel 分发，原始 UC 库和平台分发方式继续用于非 Windows 宿主。

同一对象复用执行、停止、寄存器、context、内存、hooks 及控制方法。Python 不另存 CPU 或页面状态。close 只有在 uc_close 成功后才撤销 finalizer、清空句柄和 callback 引用；失败抛 UcError 并保留对象。

Windows 接管成功后，win_info 按属性提供 image_base、entry、tls_callbacks、sp、return_address；前两个无样本时为 0，tls_callbacks 为构造时按指针宽度读取零结尾 PE 数组所得的实际函数地址元组，无回调时为 ()。sp/return_address 为初始调用帧。它们是初始化输出，不随运行刷新。C 输出只借用构造栈，不长期保存回调数组地址。RUN 则按本次实际 PE 数组调用初始回调，不将该分析用元组作为另一份运行计划。

run 的 entry=None 取 win_info.entry，显式 entry 为实际 VA；tls 默认为 True。正常完成返回 True，主动取消返回 False；执行错误抛 UcError，Python hook 异常按原绑定返回。run 适用于 Windows 接管实例；普通 UC 的原始执行控制由 emu_start 提供。run 没有自动 TLS-once 状态，每次调用均执行参数指定的完整启动序列。

初始化与运行分开；脚本也可直接使用 emu_start 自行安排 TLS、DLL 和任意函数，不被 run 强制接管。Python 不实现系统 handler。真实地址、CONTEXT、异常分派及线程同步按所属模块契约执行。

接管CPU自有的用户段描述符表由Uc取得并释放。保存的CPU context同时拥有这张自有表的字节副本，其自有GDTR以context模式元数据中的归属位表示，内容不保存context缓冲区的裸指针；context_reg_*按当前context地址计算副本位置，恢复到Uc时指向目标Uc自有表。Python既有bytes/pickle搬移context后仍可直接读写和恢复。因此离开原Uc生命周期后，context_reg_*仍可独立消费该context。样本设置的外部GDTR/LDT地址仍是guest内存地址，CPU context不复制其内存或生命周期。

### WoW64 双架构环境与原生帧

Uc CPU是完整寄存器、段缓存和当前执行模式的唯一权威。sample/sample64保存同一实例真实TEB32/TEB64的不同字段视图；runtime_execute在不同实例、嵌套及暂停边界把两份视图一起绑定、保存和恢复。公开attach从真实线程建立初态；NX已经采集的视图不被线程资源登记覆盖。

原生AMD64帧还借用本次 HOST 帧的 scope 地址及所属线程的 tid/file，供本地干预日志在实际报告点读取唯一 pending 根并更新结果标记；不缓存数组元素，不取得日志资源所有权。

原生AMD64的runtime_native_frame_t由本次真实调用持有，nx_input.native_frame只在该调用有效期间指向它，结束时恢复外层值。64位Windows调用进入32位guest callback时，32 landing保留实际CPU32输入，沿同一原生帧恢复HOST64续行，再返回原HOST32调用；不建立第二个回调层。系统布局与固定ABI见[原生AMD64适配](common.md#wow64-原生-amd64-适配契约)。

首次AMD64 NX的first借用同一静态TLS输入，真实Windows栈资源在VEH外取得。HOST32与HOST64栈独立，C32根接手host_stack和host_native_allocation；线程句柄signaled后分别用对应RtlFreeUserStack释放。CPU 故障事实仅由当前实例本次退出持有，不取得线程期可执行槽。

内部线程根在仿真停止后需要交回原生执行时，以同一 Uc 的完整 CPU 映像调用 `context_enter_guest_cpu`，按实际 CS 选择系统现场；不经承载程序位数的 `CONTEXT` 缩窄。

普通Uc显式恢复含WinUc自有GDT的context时，x86架构导入仅复制固定CPU区，把GDT副本取得为目标Uc资源并重定位GDTR；后续架构restore负责该资源的导入，关闭Uc释放。该动作不设置uc->win、不启用Windows访存或hooks，也不把表映射到普通Uc的虚拟内存。普通Uc的context_size/save仍保持原CPU-only路径，已分配的普通context容量不因导入改变；其GDTR仍按普通内存模型只保存地址。纯普通Uc之间恢复保持原generic路径。WinUc从CPU-only context恢复时保留attach确定的私有表存储与容量，只安装来源GDTR；已有context的保存容量保持稳定。
