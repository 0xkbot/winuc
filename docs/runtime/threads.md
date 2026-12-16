# 线程登记、分析暂停与资源回收

[runtime 目录](README.md) · [设计入口](../README.md)

样本的线程暂停和恢复请求由 Windows 直接处理。Get/Set handler 在本次调用内读写目标虚拟 CPU，样本负责所需的调用顺序和同步。runtime 管理线程的执行绑定及自有资源，不另建样本挂起计数或待应用的 Get/Set 请求；具体 API 行为见 [thread handler](../handlers/thread.md)。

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

`runtime_frame_t` 是当前 HOST 栈上的真实执行帧。线程的 `resume` 指向应由 Windows 恢复的 HOST 续行帧；`active` 指向当前允许访问 Uc CPU 的 HOST 执行帧。切入 GUEST 时，`resume` 继续保留，而 `active` 暂时撤销。公开实例保存自身当前的 guest 环境，包括 x86 ExceptionList；执行返回和再次进入时均不重建初态。线程表的跨线程读取受 `threads_lock` 保护，真实续行由本线程使用。实例的 `sample` 字段保存 guest 的 TEB 环境，访问时遵循 UC 对同一实例的执行同步前提，不另加共享锁。

公开初始化结果直接返回给调用方，实例保留初始 SP、装载种类与自有栈分配基址；原始二进制另保留实际基址用于默认入口与 RVA 转换，PE 基址仍从 loader_module 取得。sample 常驻所属实例；切入 GUEST 时安装该实例的字段，切出时将实际字段直接写回同一实例，不经 TLS sample 搬运。首次 NX 尚未建立实例时，静态 TLS 暂存该次引导现场；建立内部 Uc 后立即交给实例。NX 输入的存储由 Windows loader 拥有。

实例内的 `runtime_memory_exception_t` 保存跨 QEMU 退出传递的实际访存异常，`runtime_exception_facts_t` 保存 CPU 故障生产处提供的原因。两者分别由对应退出分支消费；投递在实际 HOST 帧上组成 Windows 记录，不保存线程期异常副本。

```c
/* 设计摘录；完整内部布局归 runtime_int.h，CPU 故障事实归 exception 文档。 */
typedef enum runtime_image_kind {
    RUNTIME_IMAGE_NONE,
    RUNTIME_IMAGE_PE,
    RUNTIME_IMAGE_BINARY,
} runtime_image_kind_t;
typedef struct runtime_instance {
    void * __ptr64 guest_allocation; /* Owned GUEST stack reservation, released by uc_close. */
    runtime_fields_t sample; /* 当前实例离开实际执行帧后保存的 guest 环境。 */
    native_fields64_t sample64; /* 同一实例的真实 TEB64 样本字段视图。 */
    gaddr_t initial_sp; /* Installed once by lazy CPU initialization. */
    void * __ptr64 startup_storage; /* 实例拥有的可写启动 CONTEXT 存储，首次 run 取得，关闭释放。 */
    struct runtime_startup * __ptr64 startup; /* 实例拥有的 TLS/DllMain/自动入口阶段，暂停保留，关闭释放。 */
    runtime_image_kind_t image_kind; /* NONE / PE / BINARY，构造成功的格式选择结果。 */
    gaddr_t binary_base; /* 仅 BINARY 有效，来源为 loader 成功输出，执行默认入口/RVA 转换使用。 */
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

`runtime_execute` 的返回值决定 `uc_emu_start` 收尾后是否执行分析暂停。最外层公开执行返回、且未到达实例关闭完成落点时，后端暂停样本线程索引中除当前调用线程外的线程。内部线程根、嵌套执行及已完成关闭的路径不另行取得分析挂起配对。

公开实例的 CPU 是寄存器、context、hook 和仿真的共同权威来源。`sample` 只保存 TEB 栈字段及两个错误值；`host_context` 只用于真实 Windows 交接的宿主续行。下一次执行时，两者都不覆盖分析端修改后的 CPU。

### 执行边界

真实 SuspendThread / ResumeThread 的挂起计数归 Windows。如果本轮启动了超时计时线程，接管实例在收尾时会通过真实 Windows 线程句柄等待该线程结束，不以 QEMU 回调的 `exited` 标记代替线程结束；普通实例保留原来的处理路径。

等待计时线程和 Unicorn 原有收尾都完成后，后端才执行分析暂停。它保存本次成功取得的挂起线程句柄，继续执行时对每个句柄调用一次 ResumeThread，与本次挂起操作配对，不维护另一份软件计数。关闭实例时也归还该实例尚持有的真实挂起配对，不终止线程；样本自身的线程和指针生命周期仍由调用方安排。

挂起线程前，后端以 Windows HeapLock 锁住私有堆，保证其他样本线程不持有堆的临界区；挂起完成后立即 HeapUnlock，分析端不跨暂停持有堆锁。依据：[HeapLock](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaplock)。region 写者排除与暂停读者的资源寿命归 [region](../region.md#分析暂停期间的元数据)。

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

真实线程句柄进入 signaled 状态后，后端才回收线程记录、已建立的执行资源及日志。首次 native64 NX 建立的 HOST64 用户栈由 context 转移其 allocation 地址给 runtime_thread.host_native_allocation，回收方与 HOST32 栈一起在真实线程结束后通过对应的 RtlFreeUserStack 释放。

回收方先从两个索引中移除同一记录，再于锁外释放一次。对于只有身份、尚未接入 runtime 的记录，回收方只释放身份资源。公开 Uc 由调用方通过 uc_close 关闭，分析暂停不关闭线程日志。

`threads_lock` 保护两个索引、身份节点与执行绑定。锁内可查询线程状态、比较身份、复制快照句柄及扩容上述数组。完整句柄身份比较使用 `common_same_object64` 的 HOST 内 NT 调用，不切换 GUEST 环境。线程资源的取得与回收、线程挂起与恢复均在 `threads_lock` 外进行。`threads_lock` 和 `region_lock` 不嵌套。

## 实例状态

实例保存 guest 栈与当前 guest TEB 环境、必要仿真异常事实、syscall 续行和 region 版本；TB 的精确源字节由 TCG 拥有。每个字段按实际读取者和资源归属保留；初始化信息不作为执行完成状态。
