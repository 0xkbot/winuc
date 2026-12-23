# 线程上下文与现场交接

context 维护同一真实线程的 HOST/GUEST 两套现场与必要环境。普通函数、helper、handler 及同一端内部 x86↔x64 使用实际 ABI 调用帧，不捕获、安装或恢复另一套线程现场。GUEST 逻辑 CPU 始终由同一 Uc 持有。

实现集中在 `context.c`、`context_state.c`、`context_veh.c` 及原 x86/x64 汇编。WoW64 的 AMD64 单元直接编译这些原实现并适配实际共享字段和入口，不增加平行 context 实现。公开执行与停止继续归 [execute](execute.md)，配对身份、唯一 Uc 与线程资源归 [thread](thread.md)，异常转换与通知归 [exception](exception.md)。

## 配对环境建立与回收

原 `context_init` 在首次公开构造期间取得系统布局与原生入口，按 HOST/GUEST 交接需要调用 `context_env_prepare` 准备本线程环境及两个 SDK 槽，建立 HOST 来源配对并登记 NX 回调；后续线程的公开构造由原 `runtime_init` 在实际需要交接前取得同一资源。未接入线程不在 DLL 装载通知中预分配资源；首次认领我方 NX 后，在原系统 SDK 来源仍有效时调用同一 prepare，随即保存实际来源，不把系统指针借到落点。prepare 已有环境时直接复用，缺少时取得环境及两槽，不建立身份记录或 Uc。

`context_env_open(origin)` 在真实线程接入时保存来源端环境，取得身份记录并发布原后端 TLS 定位；origin 只为本次 HOST/GUEST 来源输入。首次 NX 在 VEH 外建立配对和 HOST 执行帧，原 GUEST 输入已在其系统借用期内保存。Uc 关闭保留线程环境，原线程消费者结束后 `context_env_close` 解除配对、关闭身份句柄，并归还两个 allocation 与环境对象。未接入线程退出没有后端线程资源需要回收，清理仅处理实际配对的本线程资源。

```c
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,
    CONTEXT_ENV_ORIGIN_GUEST,
} context_env_origin_t;
/* 公开构造按交接需要、或首次认领我方NX的来源借用期；已有存储复用，缺少时取得两槽。 */
void context_env_prepare(void);
void context_env_open(context_env_origin_t origin);
/* 本线程已配对，全部自有消费者结束后解除配对并释放环境；无项目锁。 */
void context_env_close(void);
```

## 线程环境保存值声明

以下为 WoW64 的完整环境声明，只在 AMD64 context 编译单元定义；`CONTEXT` 使用该编译单元的真实 SDK 类型。段描述符类型继续服务平台事实和同一 Uc 的段缓存，不组织整份寄存器传输值：

```c
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;

/* context 保存的必要字段值，不是 SDK TEB 镜像，也不持有系统栈。 */
typedef struct context_teb32_values {
    uint32_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
    uint32_t exception_list;
} context_teb32_values_t;

typedef struct context_teb64_values {
    gaddr_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
} context_teb64_values_t;

/* WoW64：由 PE32 TLS.context 唯一引用，实际对象按 AMD64 布局定义。
 * HOST/GUEST 各有一份必要环境及一个系统现场槽；不是按模式另建上下文。
 * allocation 持有原生系统要求的完整容量，context 借用其中的 SDK 定位地址。 */
typedef struct context_thread_env {
    context_teb32_values_t host_teb32, guest_teb32;
    context_teb64_values_t host_teb64, guest_teb64;
    void *host_allocation;
    CONTEXT *host_context;
    void *guest_allocation;
    CONTEXT *guest_context;
    DWORD guest_source_flags;
    uint64_t guest_source_xstate;
} context_thread_env_t;
```

PE32 头文件只前置声明环境类型，保持外层后端 TLS 的 PE32 承载布局。以下交付其完整组合声明；`runtime_thread_record_t`、`runtime_tls_view_t` 和 `call_state_t` 分别沿原 thread 与 call 的完整定义使用：

```c
typedef struct context_thread_env context_thread_env_t;

/* PE32 thread 唯一定义；AMD64 定位时读取 PE32 指针字段及其实际偏移。
 * context 是低地址不透明引用，不在 PE32 编译单元重定义其内部布局。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;
    runtime_thread_record_t *record;
    runtime_tls_view_t runtime_tls_view;
    gaddr_t runtime_thread_host_stack_allocation;
    context_thread_env_t *context;
    call_state_t call;
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

环境对象及两个 SDK 槽属于线程 TLS 的自有资源。公开 Uc 构造沿原 `context_init` / `runtime_init` 在首次实际交接前按需取得存储；未接入线程在首次 NX 完成归属认领后、原 SDK 来源借用期内取得同一资源，随即保存实际来源。prepare 只分配存储、初始化系统布局和发布 TLS 引用，不捕获 GUEST 寄存器、不建立身份记录或 Uc。首次 NX 的身份配对、HOST 栈及 Uc 建立留在原 VEH 外的接入流程。

存储通过 common_shared_alloc/common_shared_free 取得归还，环境和系统槽保持 PE32 可传递的地址；SDK 内部指针仍使用 AMD64 宽度。线程退出时，原 thread 消费者结束后由 context 先归还两槽的 allocation，再释放唯一环境对象并清除 TLS 引用。Uc 关闭不释放这些线程资源。原生 x64 后端仍使用自身完整环境布局，保持相同 HOST/GUEST 职责。

```mermaid
flowchart LR
    INIT["公开构造：context_init / runtime_init 按需准备<br/>首次认领 NX：来源借用期内 prepare 后立即保存"] -->|取得并初始化存储| ENV["TLS.context 唯一引用<br/>64 位 context_thread_env"]
    ENV --> HOST["host_allocation / host_context"]
    ENV --> GUEST["guest_allocation / guest_context"]
    NX["系统 NX 来源；借用期内"] -->|保存实际有效组| GUEST
    GUEST -->|恢复 HOST 后直接导入| UC["同一 Uc"]
    EXIT["已配对线程退出；消费者结束"] -->|context 归还两槽及环境对象| RELEASE["清除 TLS 引用"]
```

两组 TEB 值服务两组不同的真实字段，归并在原环境对象中；不按 x86/AMD64 执行模式各存一套 HOST/GUEST。`context_env_open` 在真实线程接入时保存实际来源端的环境，另一端新栈的边界由实际取得栈的原所有者交付。后续在进入和交接时保存当前端、恢复目标端，不为 AMD64 另造一组初态。系统原生工作栈仍归系统，不能把 TEB32 栈值直接扩宽后当作 TEB64 值，也不能因普通 ABI 调用临时改变 SP 就重写这些保存值。首次接入的来源保存及执行顺序见[首次线程接入](thread.md#首次线程接入与资源回收)。

真实 `environment_save/install` 以及 `runtime_redirect_read/write` 一起迁移以上字段。仿真改道按实际线性地址落在哪个 TEB 字段选择对象，不按当前 CS 选择整套 TEB；因此 AMD64 代码显式访问 TEB32 时仍读写其 4 字节字段。TLS/FLS 根及未纳入环境隔离的字节沿原系统存储消费。

GUEST 槽中的 NX 来源从保存至 HOST 导入 Uc 期间有效；`guest_source_flags` 保留实际来源体系及有效组，`guest_source_xstate` 保留其有效扩展特性。两字段只表达本次输入，消费结束后不作为持久模式或执行状态使用。AMD64 来源按 SDK 有效组复制；x86 来源在其真实 SDK 边界直接转换到 GUEST 槽，槽内 `ContextFlags` 按 AMD64 SDK 表示填写，原 x86 flags 只作为来源事实保存，不能直接写入该字段。导入时仍只更新来源实际表示的寄存器和浮点字段。FXSAVE/x87 的语义转换继续归 context，不经通用 CPU 值结构往返，也不将 CONTEXT32 强转为 AMD64 CONTEXT。

GUEST 低地址栈由原 Uc 取得并释放，x86↔AMD64 远转移不自动迁移样本 SP。样本低栈与 Wine 的原生系统工作栈分别由各自实际调用链消费，不能因样本沿低栈进入 AMD64 就用该栈边界覆盖系统 TEB64 工作栈。首次 native NX 的线程接入仍由原 `runtime_thread_open` 建立 HOST 执行环境；其系统续行入口须遵守下述原生接口边界。

## 线程上下文切换

`context_transfer` 先保存来源端必要 TEB 字段，再安装目标端环境，最后由系统安装目标 CPU。当前线程成功到目标续行即完成交接；安装实际返回时恢复来源环境并沿 common 致命边界处理。已暂停目标成功安装后仍保持挂起；实际调度和挂起计数由 Windows 决定。

目标环境安装至系统安装调用之间仅允许必要字段操作和固定 ABI 边界，不再定位模块、分配、初始化、写日志或运行 Uc。入口、容量、目标续行由原所有者在此之前准备，不新增 ready 状态。

### HOST 现场的唯一存储

普通 HOST 捕获和 Suspend 共用唯一 HOST SDK 槽。普通捕获保存真实调用点 PC/SP、ABI 非易失现场及浮点控制。Wine 的系统工作寄存器由其当前存活的原生调用帧维护，不能用 GUEST 逻辑高寄存器或旧 HOST 工作位置覆盖。Suspend 采集被中断指令所需现场及硬件调试组，不以普通 ABI 保存范围缩减。

HOST 槽 ContextFlags 表示仍存活的续行，恢复后在原消费点清零，不另设 active 字段。Resume 恢复同一 HOST 槽及环境，不反向覆盖 Uc 的修改。

### 现场安装与续行原语

现场存储布局不决定系统安装接口。x86 续行复用 Wine 的本位数 `NtContinue`、CPUarea 与系统返回链；AMD64 系统入口消费其实际 AMD64 SDK 格式。高寄存器继续由同一 Uc 完整持有，x86 SDK 未表示的部分不因普通 x86 原生调用被清除。原生 x64 后端使用自身原主线；暂停线程使用真实系统 Get/Set 接口。

当前 WoW64 后端仍统一通过 AMD64 `NtContinue` 安装目标 CS23，并在环境安装时以样本低栈覆盖 TEB64 界限。这两处尚待在后端修正。Wine 上下文补丁已经取消，不再为该安装路线改写 CS/SS、系统工作寄存器或异常桥；删除补丁不表示后端原生往返已经修复。

### 转移入口声明

HOST 槽与转移接口归 context，接收系统存储的参数使用 PE32 可传递的不透明地址：

```c
typedef struct runtime_thread_record runtime_thread_record_t;

/* 当前实际 HOST 调用点，写入 context 唯一 HOST 系统槽；可从同一捕获点再次续行。
 * WoW64 槽当前使用 AMD64 SDK 格式；安装接口须遵守本页实际系统 ABI 边界。
 * WoW64 的 PC/SP 指向原 x86 调用者捕获点之后，不能保留 AMD64 helper 内部续行；
 * 原生 x64 后端仍捕获自己的 AMD64 调用点。
 * 捕获范围见本页 HOST 现场的唯一存储；不是每次 ABI 适配的快照。 */
void context_host_capture(void *out) __attribute__((returns_twice));

/* 来源现场已保存在 TLS 环境的所属槽；保存来源环境并安装目标环境。
 * next 借用该线程环境内目标端的 AMD64 SDK 槽，切换安装消费。
 * 当前线程安装成功到目标续行；实际返回先恢复来源环境，再沿原致命边界处理。
 * 已暂停目标安装成功返回并保持挂起；同步与生命周期归调用方。 */
void context_transfer(runtime_thread_record_t *thread,
    bool to_guest, const void *next);

/* HOST 切出前的实际现场转换；out 通常为 TLS 环境的 GUEST 系统槽。
 * 原异常投递需要的 fault SDK 参数缓冲也可直接接收同一 Uc 的值。
 * 只写本次系统输入要求的有效组，不运行 Uc 或 hook。
 * 这是上下文/系统参数准备，普通函数 ABI 交接不隐式调用。 */
void context_guest_export(uc_engine *uc, void *out);

/* 原 NX 的上下文切换输入保存，系统 source 仅在实际生产者借用期有效。
 * 来源布局由生产接口及其编译 ABI 确定，直接复制/转换至 TLS GUEST 槽，
 * 同时保存 guest_source_flags/xstate；x86 输入不补造缺席高位。
 * 不访问 Uc、不持项目锁，不能保留原系统指针；取得槽由此前原 prepare 完成。 */
void context_guest_save(const void *source, DWORD flags, uint64_t xstate);

/* 恢复 HOST 后或首次 HOST 接入时，直接将 TLS GUEST 槽导入同一 Uc。
 * 仅合入保存的来源有效组；x86 输入未表示的高位保持 Uc 原值。
 * 完成后结束本次来源借用，不修改真实线程寄存器、不运行 Uc 或 hook。
 * 普通交接不改写 Uc 的虚拟调试组。 */
void context_guest_import(uc_engine *uc);
```

上述接口修改连同原调用方迁移，原通用 CPU read/write 及全量 state get/set 接口删除。`context_guest_save` 取代 NX 生产者对 CPU 中间结构的写入，直接写环境的 GUEST 槽；`context_guest_import` 只消费该槽，不接受另一份 CPU 值。来源布局由实际生产接口确定，来源有效组单独保留；统一的 AMD64 保存格式不使 CONTEXT32 可被强转为 CONTEXT64。

Unicorn 集成直接转换自身实际字段与真实 SDK 输入输出，接口分别按实际 SDK ABI 编译，构建连接对应符号。这里的 SDK 参数对象可以是环境系统槽或原 Get/Set 的调用参数；布局由该接口编译使用的 SDK 类型确定，不按目标 CS 或 flags 猜测 C 对象布局：

```c
/* 本编译 ABI 的 SDK CONTEXT 输入输出；只访问同一 Uc 的逻辑 CPU。
 * get 写 out 所请求的组；set 按来源 flags/xstate 合入有效组，保留其余。
 * 若来源为 x86，有效整数/向量组只覆盖实际表示的低 8 项，
 * 即使保存对象已规范化为 AMD64 布局，也不把缺席高位写入 Uc。
 * 无分配、项目锁、样本或 hook 执行；跨线程使用由样本维持同步和寿命。 */
void uc_win_x86_context_get(uc_engine *uc, CONTEXT *out);
void uc_win_x86_context_set(uc_engine *uc, const CONTEXT *source,
    DWORD flags, uint64_t xstate);
```

HOST/GUEST 切换的 export/import 调用对应的 SDK 转换实现；thread Get/Set 在自身实际 SDK 边界使用相同转换算法，直接读写目标唯一 Uc，不借用或改写目标在途 GUEST 保存槽。Get/Set 原调用及来源请求组仍按原线程控制契约处理。loader 参数准备、调用日志、返回观察及普通状态读写只读写所需 Uc 寄存器，不为此构造整份现场，也不安装真实线程上下文。

由 PE32 传递的环境及系统槽地址指向实际所有者取得的低地址存储。系统交付的高地址 SDK 指针在其 AMD64 生产者借用期内直接消费，将必要有效组写入已有 GUEST 槽，不能先缩成 PE32 `void *`。SDK 布局初始化和组复制复用原生 ntdll 的实际 Rtl 入口；不能把 PE32 的 `void **`、对象字段或 Windows 错误值位置直接当作 AMD64 输出参数使用。适配在真实参数读写处完成，不定义系统字段镜像。

原 context 的实际转换按 SDK 格式及 PE32 Uc 的真实字段访问，AMD64 编译单元使用 Unicorn 集成交付的实际偏移和宽度，不能按自身编译出的 `uc_engine` / CPU 结构强转。这里只适配原转换实现及其真实调用点，不为 WoW64 再设导入导出层。x86 系统输入由其真实生产者解析后按有效组合入；原生安装表示统一不等于所有输入格式统一。

PE32 消费不透明环境时，context 的 AMD64 编译单元交付实际 SDK/环境 `offsetof` 常量和 TEB字段偏移数组；字段宽度按其真实声明使用。它们只交付布局事实，不增加系统字段读写服务、镜像或执行状态。配对记录整类采用共享低地址分配，native 访问仍按原 PE32 字段宽度，双方在同一4字节原子叶锁内维护唯一身份链。

## CPU 现场与平台类型

`runtime_cpu_segment_t` 保存 selector、完整 base、limit 和 flags，仍服务实际平台初态及 Uc 段缓存；`runtime_x86_platform_t` 由 runtime_x86_platform 读取实际线程的 TEB 与段初态。它们不组织整份 CPU 中间传输。`runtime_cpu_state_t`、全量 state_get/set 与 context_cpu_read/write 删除，全部消费者直接读取所需 Uc 字段或转换 SDK 输入。

### 系统布局与复制

`g_context_size/flags/xstate` 由 context 初始化唯一写入。WoW64 原生布局通过 RtlGetExtendedContextLength2 取得容量，由 RtlInitializeExtendedContext2 定位实际 SDK 对象；缓冲起点不假定等于 CONTEXT。支持 legacy x87/SSE 与 AVX；不扩大为 AVX-512 或 AMX。SDK 有效组复制使用实际系统 RtlCopyContext，XSTATE 组件由系统定位，不按硬件 XSAVE 固定偏移解释系统对象。

### x87 系统格式转换接口

context_fx_to_fnsave/context_fnsave_to_fx 保留原语义算法，供实际 x86 SDK 转换共用。压缩 tag、逻辑 ST、80 位寄存器、控制/状态及 FIP/FDP 直接在真实 SDK 边界转换；只合入 x87 的请求保留 SSE/AVX。x86 输入只表示低 8 项整数和向量组，不补造或清零缺席高位。

## NX 交接

Windows 在实际执行访问违例进入所属 ABI 的后端 VEH。只认领执行访问、故障地址等于实际 PC、region 原请求可执行且后端已撤 X、真实页已提交且无 guard/实际 X 的我方 NX；其余继续系统搜索。guest 自改字节和权限沿 Windows 与 guest 原行为。

```mermaid
flowchart TD
    N[系统 NX 来源；已确认我方 NX] --> P[context_env_prepare：复用环境或补齐两槽]
    P --> S[原来源借用期内 context_guest_save 写同一 GUEST SDK 槽]
    S --> L[改写实际系统 PC 至原 landing，清本次安装 TF]
    L --> H{HOST 槽有活跃续行？}
    H -->|有| T[context_transfer 恢复 HOST]
    H -->|无| F[VEH 外建立配对、Uc 与实际 HOST 执行帧]
    F --> T
    T --> I[context_guest_import 直接合入同一 Uc]
```

VEH 不运行 Uc、不建立身份配对、不持项目锁；首次我方 NX 可由原 prepare 补齐环境及两槽，取得后在本次借用期内保存来源。系统 EXCEPTION_POINTERS、CONTEXT 及扩展区指针不跨 landing 借用。保存原 TF 在改写前完成。GUEST SDK 槽在 HOST 切出时接收安装输入，在 NX 交回时接收真实来源，两者不并行持有。

原生 VEH 按来源 CS 描述符的 L 位识别真实 AMD64 输入；compatibility 来源继续原 x86 系统分派链。固定 Wine 在 `Wow64PrepareForException` / `BTCpuResetToConsistentState` 对 x86 来源完成原系统转换，把 native 工作现场改为 `syscall_32to64` 的 PC、原生 CS 与系统工作栈；该工作现场的 PC 已不等于原 NX 故障取指地址，沿既有 PC/故障地址归属判断继续搜索。随后原 x86 VEH 消费系统交付的真实 x86 SDK 输入。真实 AMD64 来源由系统直接保留其 PC/CS，再按同一 NX 归属保存；两种来源不按 AMD64 SDK 对象布局混为同一 GUEST 寄存器组。

### NX 落点

context_landing 沿原槽恢复 HOST；无 HOST 续行时 context_first_landing 在 VEH 外保存原 GUEST 环境，建立真实 HOST 执行帧，再由原线程入口导入输入。首次 Uc 创建仍使用原 x86 初态，后续实际来源有效组决定其逻辑 CPU；没有 AMD64 初态或额外模式副本。

### VEH 链维护

x86 与 AMD64 回调分别按实际系统 ABI 登记，各有自身链句柄与叶锁。runtime_veh_rehead 只维护对应链；Add/Remove 失败先释放叶锁再沿 common 终止。WoW64 AMD64 仅增加 NX 原生链，不注册未处理过滤器。

## 原子指令入口

原 context_atomic_cas_1/2/4/8 及 AMD64 cas_16 继续由 [atomic](memory/atomic.md) 消费，按实际 ABI 执行真实 CAS。原 context_exception_call/access_call/atomic_call 在实际 GUEST 帧构造对应系统或访存调用，只借用仍存活 HOST 帧的具体实参，不构成通用调用包。

## 状态、所有权与期限

系统 TLS/FLS 根、WoW64 CPU area、真实异常帧与转换工作栈由 Windows/Wine 管理。后端环境只保存实际消费者需要的字段；所有共享元数据仍保留 PE32 布局与原所有者。线程环境和两个槽由 context 取得归还，SDK 指针只借用其 allocation；NX 来源有效组仅在保存至导入期间有效。

## 失败边界

系统布局、存储初始化、线程身份及采集安装的实际失败在发现处沿 [common 致命边界](../L1-common/trace.md#致命终止)记录并终止。安装实际返回先恢复来源环境。非我方 NX 继续搜索。未处理异常通知保留原 x86 及独立 x64 行为，不保证恢复，不代表展开或在途调用完成，也不清 pending。
