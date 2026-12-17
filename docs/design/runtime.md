# 执行交接、停止与线程资源

本文定义公开执行调用的 HOST/GUEST 交接、NX、Windows 回调、停止继续、实例关闭和线程资源。Unicorn 持有 CPU、用户 hooks 与翻译缓存；region 持有 guest 归属与逻辑 X，Windows 处理真实调用、页面与调度。脚本用法见 [Python 接口](../python.md)。

实现按执行职责定位：`runtime/execute.c` 管理实例生命周期、启动与执行循环，`runtime/thread.c` 管理线程资源，`runtime/access.c` 消费仿真访存结果，`runtime/atomic.c` 执行真实原子操作，`runtime/context/` 集中 CPU 现场、环境安装及汇编交接。`runtime/memory.c` 提供 Unicorn 内存接口、TLB 页权限和代码一致性适配，状态归所属实例及 memory/region，详细接口与执行时序由下文及对应主题定义。

执行帧 `runtime_frame_t` 是公开执行调用或内部线程根在 HOST 栈上的真实 C 帧，持有本层宿主续行与日志范围。Windows API 和 callback 帧保留在 GUEST 栈上；VEH 重定向后的 landing 在 VEH 外恢复 HOST 续行。环境切换逻辑也称为 env。

## C 控制接口

Windows 接入复用原 `uc_open` / `uc_ctl`，不新增公开 C 导出。`uc_open` 先创建普通实例；Python 绑定在 `sys.platform == 'win32'` 且 arch 为 `UC_ARCH_X86` 时，通过 INIT 接管同一个实例，mode 与解释器位数一致；Wine 中的 Windows Python 使用同一路径。其它宿主及架构保留原 UC 路径，不依赖 Wine 环境变量、发行版或 DLL 符号选择后端。脚本接口完整定义在 [Python 接口](../python.md)。

```c
typedef struct uc_win_info {
    uint64_t image_base, entry, tls_callbacks;
    uint64_t sp, return_address;
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。
 * 参数依次为 const wchar_t *、uint64_t、uc_win_info *。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 本线程、无锁/非 VEH；参数依次为 uint64_t、const uint64_t *、size_t、int、
 * uint64_t、uint64_t、int *；args 借用 count 个 uint64_t 参数槽。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 7),
       entry, args, count, init, until, timeout, &completed);
```

INIT 的 path 为 NULL 时只建立接管实例；否则由 loader 选择 PE 或原始二进制装载，不执行样本。base 为 0 时由 Windows 选址，非零为首选地址请求；实际基址从 info 交付。info.entry 为 PE 入口或 raw 基址的 VA，PE 无入口时为零；无映像时 image_base、entry、tls_callbacks 为零。tls_callbacks 在 C 输出中是实际 PE 回调数组的借用地址，Python 构造读取一次并生成函数地址元组，不长期保存该数组指针。

INIT 成功才写 info。实际栈创建失败返回 UC_ERR_NOMEM，装载失败返回 UC_ERR_MAP；调用方仍拥有 uc_open 句柄，通过 uc_close 释放已取得资源。Python 构造失败立即关闭本次实例，不交付对象。进程期后端初始化的实际致命失败按 [common](common.md#致命终止)处理。CPU 保持 lazy 初始化，可在首次 CPU 操作前配置型号。

RUN 只使用本实例映像。entry 为零时使用默认目标，非零为相对实际 image_base 的 RVA；until 为 VA，timeout 单位为微秒，零表示对应维度不限。args 为 NULL 时使用所属入口的默认参数，非 NULL 时按 count 传机器字，包括 count=0 的明确空参数。init 为零时跳过前置初始化，非零时先执行初始 TLS 与 DLL 初始化；Python 的 `run` 默认传入非零 init，显式 `init=False` 才跳过。阶段顺序、默认参数和停止范围见 [run](../python.md#run)。

没有默认入口且 entry 为零时，只执行所请求的初始化，然后令 completed=1；无初始化动作时直接完成。

目标参数在初始化完成后按当前 CPU 的实际 CS 选择 ABI 安装。x86 按 32 位机器字入栈，x64 按 Windows x64 ABI 使用 RCX/RDX/R8/R9、栈参数与 shadow space；从初始栈为本次实际 ABI 布置返回地址，使 x64 函数入口 RSP 为 8 mod 16，PE32 切入 AMD64 后同样遵守此规则。栈约束依据 [Microsoft x64 栈使用](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170)。Python 将每槽以 uint64_t 保存至本次调用结束。RUN 暂不使用原分析 exits 配置，返回后恢复其启用状态。每次目标调用从初始栈建立新返回帧。

正常完成令 completed=1；按地址、超时或 emu_stop 停止令 completed=0，保留当前 CPU 及真实在途帧。实际执行错误返回原 uc_err；DLL PE 入口返回 FALSE 时返回 UC_ERR_MAP。ExitProcess 仍结束承载进程。Python 把 completed 转为 bool、uc_err 转为 UcError，hook 异常沿原绑定返回。停止后的继续使用当前 PC 与 emu_start。

## RUN 自动阶段与启动现场

runtime 用 NONE / PE / BINARY 区分未装载、PE 与原始二进制，格式结果和实际基址来自同一次 loader 输出。BINARY 不解析 PE 头，allocation 由 memory 唯一 owner 回收；只有 PE 使用 loader 的模块身份与 detach。公开 Uc 与 uc_win_info 不增加格式字段。

RUN 自动准备 DLL 参数时，以 `(image_base, DLL_PROCESS_ATTACH, context)` 调用 PE 入口。context 从同一 Uc 的 guest CPU 导出基础状态，使用 common 的系统布局，不捕获 HOST C 续行。默认启动入口为 `context_return_boundary`，参数为当前 PEB；x86 写 EAX/EBX，x64 写 RCX/RDX。TLS 则使用 `(image_base, DLL_PROCESS_ATTACH, NULL)`。

DLL 默认启动入口固定为 `context_return_boundary`，不另存原入口副本。实际返回后先消费 BOOL；FALSE 返回 MAP，不执行改写目标，也不补造 loader detach。TRUE 且入口已改写时，先写[启动入口改写事件](trace.md#dll-启动入口改写事件)，再把新入口和对应参数转换到同一 Uc 根调用帧。自动入口的普通返回完成本阶段，随后才调用显式目标；不把其返回值再次解释为 DllMain BOOL。该路径不创建线程、不调用 RtlUserThreadStart，也不把整份 HOST CONTEXT 安装到 Uc。

独立 CONTEXT 由实例首次需要时取得，下一次准备 DLL 参数时覆盖，uc_close 释放；入口改写保留，不回滚。脚本可从 hook 的第三参数取得地址并读取。自动续行只消费启动入口与参数，其中入口是实际 VA，不经过 RUN 的 RVA 转换。显式 args 覆盖 DLL 目标参数或纯 emu_start 调用时，不推断第三参数为 CONTEXT；init=True 的前置 DLL 入口仍自动准备。

TLS/DllMain/自动入口阶段由实例唯一持有，实际执行帧仅在执行期间借用。暂停保留阶段，嵌套 emu_start 不消费外层阶段；从当前 PC 继续时不重跑已完成阶段或重复事件。RUN 返回即取消尚未开始的显式目标及其 args/until/timeout 安排，不保存参数槽；emu_start 继续自动阶段后停在返回边界。正常完成或执行错误结束阶段。新的 RUN 放弃旧阶段；仍有在途原生帧时，先复用下文的 Windows 展开与完成落点，完成真实 finally 和 handler 收尾、丢弃旧待返回日志并释放 native_owner，随后才覆盖启动 CONTEXT、重建栈和建立新调用。收尾中停止时 completed=0，新目标及其 args/until/timeout 安排取消；当前 CPU 保留实际展开现场，可经 emu_start 继续。错误线程、ABI 不匹配及实际执行错误沿关闭的同一边界返回，不覆盖仍被引用的数据。uc_close 释放实例自有数据。

## 执行入口与宿主续行

`uc_emu_start` 与 RUN 各阶段共用非公开执行核心 `uc_emu_start_internal`，负责 begin/until/count/timeout、嵌套层、hook 异常及 uc_err 返回。接管实例只在该函数的实际执行段进入 runtime；原生交接沿同一个内部循环进行，不重新初始化执行限制。在 hook 内发起嵌套调用时，后端建立实际 C 帧；嵌套调用返回时不恢复 CPU 的入场快照。

```c
/* Unicorn 私有声明；不增加公开导出。analysis_pause 借用调用方栈上的结果槽，
 * 仅在实际 runtime_execute 返回后更新，执行前失败保持原值。 */
uc_err uc_emu_start_internal(uc_engine *uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count, bool *analysis_pause);
```

公开 `uc_emu_start` 在执行核心完成原 UC 收尾及计时线程 join 后消费暂停结果。RUN 的初始化、目标、自动入口和旧调用清理共用本次 C 调用帧上的一个结果槽，阶段正常衔接时不暂停样本线程；RUN 实际返回前才消费一次。各阶段保留各自的 until/timeout 范围，不合并计时。私有关闭收尾借用所属 RUN 或 close 的结果槽；close 中停止时在返回前暂停，真实关闭完成后不暂停。

结果槽保存最后一次实际执行的判定，不累计各阶段：后续执行前失败保留先前判定；实际到达关闭完成落点则更新为不暂停。槽不进入实例、线程或 TLS，不替代真实嵌套执行帧。无实际执行的调用不新增暂停。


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

## 现场范围

线程现场按 HOST 和 GUEST 归属。系统调用所需的 Windows 保存值是当前端现场的一部分，保存区布局不构成新的上下文种类。切换只保存退出端即时状态、读取对应进入端保存状态，不分析期间执行了哪些操作。

Uc CPU 保存公开接口和仿真使用的当前状态。Windows 交接使用与本次实际执行 ABI 对应的 CONTEXT；线程 handler 则在自己的调用栈上建立临时 CONTEXT。本次交接的 `guest_context` 只是安装输入，不拥有另一份当前 CPU。

后端不更换真实 TEB 对象，只切换其中约定的环境字段。GPR、段、x87/SSE 经 `NtContinue` 安装，系统安装时的段合法性与权限由 Windows 判定；x64 与 WoW64 x86 的 AVX 状态通过 `CONTEXT_XSTATE` 提交。

进入 GUEST 时安装样本 EFlags.TF；NX VEH 先把受支持的原始现场转换到固定 CPU 输入，再清除将要恢复的 `ContextRecord` 中的 TF 和调试组位。这两个动作按[断点与单步](exception.md#断点与单步)配对。Dr0–Dr7 只作为虚拟 CPU 寄存器保存，不装入硬件。

## 现场存储

HOST ABI 续行保存在实际 C 帧中，GUEST 安装现场保存在交接调用帧中，NX 存储由 Windows 模块静态 TLS 提供，不由后端在 VEH 内分配。HOST→GUEST 保存本次 HOST 退出现场并读取对应 GUEST 保存区；GUEST→HOST 保存本次 GUEST 退出即时现场并读取同一次进入前保存的 HOST 续行。嵌套各自借用自己的真实进入帧，返回沿原桥恢复 HOST32，不建立 GUEST32 转换根。保存和读取由切换边界配对，不根据期间执行内容、修改历史或字段是否相等选择恢复值。GPR、flags、x87/SSE、AVX 转换与 CONTEXT/XSTATE 布局见 [CONTEXT 布局与访问](context.md#context-访问)。

AMD64 基础字段映射由同一份 runtime 实现分别编译进 PE64 后端和 PE32 内嵌 AMD64 代码。PE32 中的原生 handler 通过现有适配接口使用这份映射和系统布局。NX 捕获、GUEST 安装及线程 Get/Set 分别按自己的有效组和请求组消费现场，不合并 HOST 续行与 GUEST 状态。系统现场之间的组复制交给 Windows；字段映射不持有长期状态，也不另建跨位数调用。

```c
typedef struct runtime_nx_input {
    runtime_cpu_state_t cpu;         /* VEH / 公开原生返回写；landing 消费本次交接现场 */
    runtime_fields_t sample;         /* 仅首次 NX 的引导 TEB 与错误值 */
    native_fields64_t sample64;      /* 仅首次 NX 的引导 TEB64 字段 */
    uint64_t sample64_target;        /* 当前 resume 实例的 sample64 借用地址；无实例时为零 */
    uint64_t native_frame;           /* 当前实际原生帧，嵌套返回恢复外层 */
    runtime_first_input_t first;     /* PE32首次x86/AMD64 NX共用的静态TLS交接资源 */
    native_wow64_state_t first_wow64; /* 首次PE32 GUEST系统保存值，交实例后不再消费。 */
    uint64_t first_conversion[4];    /* 首次CS32离开的物理转换字段，交实例。 */
} runtime_nx_input_t;
```

## 转移入口

```c
#if defined(_WIN64)
bool context_capture_host(CONTEXT *context) __attribute__((returns_twice));
void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest,
                         const EXCEPTION_RECORD *record, bool second_chance);
#else
void context_native_enter32(runtime_frame_t *frame, const CONTEXT *guest);
#endif
void context_enter_guest_cpu(runtime_frame_t *frame,
    const runtime_cpu_state_t *guest, const runtime_memory_exception_t *exception);
void context_cpu_export(uc_engine *uc, CONTEXT *context);
void context_cpu_import(uc_engine *uc, const CONTEXT *context);
```

这里描述的是执行域交接的 CPU 传输：runtime 从 Uc 导出本次输入，dispatch 修改同一输入，context 直接消费它，不先写回 Uc 再导出。`context_enter_guest_cpu` 将输入保存在本线程的 `runtime_nx_input_t.cpu` 中；PE32 的两种目标模式共用原生 AMD64 安装入口，目标 CS 决定执行模式。NX 返回时，该字段改为实际返回现场；landing 恢复 HOST 后再向 Uc 导入一次。

辅助访存只消费自己的结果，不把辅助 CONTEXT 导入 Uc。辅助入口清除 TF；原 guest flags 仍由 Uc 持有，不由辅助指令触发 guest 单步。

公开分析操作直接修改同一 Uc，不发布快照、不建立延迟 Set。接口、Windows 安装窗口及 LastError/LastStatus 保护遵守 common 契约。

## 环境切换

HOST 与 GUEST 使用独立的栈，共用 Windows 的 TLS 数据块、动态 TLS/FLS、PEB、激活上下文栈及 CRT errno。受管主 EXE 的静态 TLS 寻址表按下节提供 GUEST 视图，真实 TEB 始终保留系统原表。实例 sample 保存样本 TEB 字段；切入目标域时安装这些字段，切出时采集其即时值。WoW64 的 TEB32 与 TEB64 是 Windows 的两个不同对象，各自保留即时字段视图；暂停时由同一实例保存，嵌套只选择当前实际执行帧所属实例，不复制和恢复外层 sample。x86 ExceptionList 跨分析暂停保留。寄存器和段基址的初态只在 CPU 首次初始化时建立。

### 静态 TLS 寻址视图

带静态 TLS 的主 EXE 可以固定读取表的第 0 项，其 CRT 也可以通过 loader 写入的实际模块索引读取同一线程状态。主 EXE 在已有 Python 进程中装载后，系统第 0 项可能属于 Python。因此，runtime 为受管主 EXE 提供本线程的寻址表：第 0 项与主 EXE 的实际模块索引项指向同一个 Windows 数据块，其余项保持本线程系统原表的当前值。DLL、原始二进制和没有 TLS directory 的映像不建立主 EXE 别名。

这份表只服务仿真指令访问。按样本映像的实际 ABI 读取静态 TLS 定位字段时，经现有 TEB 字节改道取得 GUEST 表地址：PE32 使用 TEB32 `+0x2c` 和 4 字节表项，PE64 使用 TEB64 `+0x58` 和 8 字节表项。PE32 经 Heaven’s Gate 切入 AMD64 不会产生另一份样本静态 TLS；其 TEB64 继续保持 Windows 原视图。Python hook、后端、原生 Windows API、loader 和真实异常分派继续使用真实 TEB 与系统原表。后端不改样本指令、`_tls_index`、TLS 模板、数据块内容、初始化 guard 或 epoch，不复制对象，不把自有表安装到真实 TEB，也不把它交给 Windows 释放。普通模块和保留真实 X 的映像路径仍按[取指归属](memory.md#取指归属判定)执行；该视图不承诺原生代码自行读取槽 0 的结果被改道。

视图归真实线程记录拥有，所引用的样本身份和索引位置来自存活的 loader 映像。公开 Uc 和实际执行帧只借用当前线程视图；暂停、嵌套调用、重新 run 和公开 Uc 关闭均不释放它，也不重新初始化 TLS 数据。后续真实 TLS 通知或 CRT 析构回调进入受管代码时，现有 NX/landing 路径建立的内部 Uc 同样借用这份视图，不注册替代析构列表，不提前调用 `_cexit`，不增加通用 callback 收尾协议。CRT 的线程局部析构和普通退出回调顺序仍由 CRT 决定，见 [Microsoft exit 契约](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/exit-exit-exit)。

每次开始或继续受管执行前，runtime 在当前线程的 HOST 边界、VEH 外取得系统原表的当前地址、有效表项范围及样本实际索引，准备完整 GUEST 表。系统换表或在原地址更新表项后，后续仿真消费本次准备的当前结果；不保存一次初始化快照，不以 DLL 装载通知等同于 TLS 初始化完成。有效范围由所属平台 TLS vector 的实际布局取得，不猜固定 64 项，不截断到样本索引，不枚举未登记 TLS 的 PE 目录推导容量。平台布局依据归 [静态 TLS 表布局](../windows.md#静态-tls-表与所有权)。准备期间不持项目数据锁；实际分配失败沿 common 的[致命终止](common.md#致命终止)在发现处记录并终止，不返回残缺视图、不改用 HOST 表继续执行。

内部状态和接口归 `runtime_int.h`，不新增 Python 或公开 UC 接口：

```c
/* thread.c 文件私有；entries 按样本映像 ABI 的指针宽度排列。 */
typedef struct runtime_tls_allocation {
    struct runtime_tls_allocation * __ptr64 previous;
    uintptr_t entries[];
} runtime_tls_allocation_t;
typedef struct runtime_tls_view {
    void * __ptr64 allocation; /* 最新自有分配头；previous 串联仍可被缓存地址引用的旧表。 */
    uint64_t root;             /* 仿真 TEB 字段读取的实际表地址；没有视图时为 0。 */
    uint64_t capacity;         /* 最新自有表 entries 的字节容量，不包括 8 字节分配头。 */
} runtime_tls_view_t;
/* 当前真实线程，HOST、无项目锁、非 VEH；刷新当前有效系统表并建立主 EXE 别名。
 * 分配失败由发现处沿 common 致命边界处理，不返回部分视图。 */
void runtime_tls_prepare(runtime_thread_t *thread);
```

`execute_loop` 对非 BINARY 实例在每次 `uc->vm_start` 之前于项目锁外调用 `runtime_tls_prepare`，覆盖公开执行、原生调用返回、嵌套 callback 和首次 NX 内部 Uc 入场。BINARY 实例不准备或读取主 EXE 的别名视图；其关闭不清除存活主 EXE 的索引描述，后续内部 Uc 仍可借用原线程视图执行已登记的样本析构。`runtime_thread.tls_view` 拥有一份按样本映像 ABI 解释的视图，不为 PE32 的跨模式执行伪造第二份静态 TLS。每份自有分配以 8 字节 `previous` 指针（`__ptr64`）为头，后接本 ABI 的指针表项。`allocation` 保存最新分配头，`root` 默认指向该头之后的 entries 并由 TEB 字节改道实际消费，`capacity` 以字节记录最新表的容量，只决定自有存储扩容，三者不保存 Windows TLS 对象副本。guest 显式改写仿真 TEB 的 TLS 指针时只改变 `root`；它不再指向最新分配头之后的 entries 时，后续准备不覆盖该明确改写。`allocation` 始终只记录后端取得的存储，线程结束沿 `previous` 链释放全部自有分配，不释放 guest 安装的指针。

扩容时，新分配的 `previous` 指向原最新分配；后端保留旧表至真实线程结束，不在 API 返回或公开实例关闭时释放。编译器可以缓存 TLS 数组地址并跨函数调用复用，见 [Microsoft /GT](https://learn.microsoft.com/en-us/cpp/build/reference/gt-support-fiber-safe-thread-local-storage)。因此，仍持有旧 root 的 guest 必须能继续读取旧表中的既有模块项；保留的是寻址表存储，不复制或延长 Windows 数据块的所有权，不承诺旧表包含后来新增的模块项。

线程记录只由本线程准备和使用视图，不因能够跨线程定位它而增加全局同步。真实线程结束、对象进入有信号状态后，现有线程回收路径在锁外遍历分配链，释放所有自有指针表；Windows 仍独占其原表和 TLS 数据块的回收。进程退出沿系统回收，不新增退出回调或另取动态 TLS/FLS 索引。

### 栈视图

安装前，若 GUEST SP 不在已保存的 `StackLimit` 到 `StackBase` 范围内，后端为本次安装准备能覆盖该 SP 的临时栈视图。x64 承载和 PE32 的 x86 目标中，SP 若仍在对应 TEB 的原 `DeallocationStack` 到 `StackBase` reservation 内，临时 `StackLimit` 取该 reservation 的基址。PE32 的 x86 目标只覆盖 sample32，保留 sample64 的原生工作栈视图；AMD64 目标若使用同一实例的 TEB32 栈 reservation，则先复用 sample32 的栈字段。

其余情况按 `NtQueryVirtualMemory` 返回的实际区段建立视图。非 `MEM_FREE` 区段的 `DeallocationStack` 取真实 reservation 的 `AllocationBase`；查询从该基址前进至包含 SP 的区段，以该区段的起点作为 `StackLimit`，不把从 SP 开始查询得到的后缀当作完整区段，也不以提交区起点覆盖 reservation 基址。

`MEM_FREE` 没有所属 reservation，因此以查询的 `BaseAddress` 设置本次 `DeallocationStack` 和下界。字段的系统含义见 [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information)。页面查询实际失败沿 common 致命边界处理。

承载 ABI 与 PE32 内 AMD64 共用下列无状态区段查询算法；两条入口仍按上述各自的 reservation 规则选择是否查询。调用方持有本次三个输出槽，不产生长期栈记录。返回真实 NTSTATUS，失败沿现有现场安装故障边界处理。

```c
NTSTATUS context_stack_query(gaddr_t sp, uint64_t *base,
    uint64_t *limit, uint64_t *deallocation) UC_ABI(context_stack_query);
```

Windows 继续负责 guard、栈增长和实际 `StackLimit` 更新。退出时直接保存实际 TEB 字段，下一次进入读取该保存区；不比较安装值与退出值，也不回填安装前的旧栈字段。

## NX 交接

VEH 先处理本线程本次精确探测（probe）指令的异常，归属只比较 `ExceptionAddress` 与在途探测的实际访问指令。探测是后端在 GUEST 环境中执行的一次实际辅助访问，完整输入与完成边界见[访存模型](memory.md#真实地址访存模型)。

其余异常按下表认领 NX；承载 ABI 的 context.c 与 PE32 内 AMD64 的 context_wow64.c 使用这些共同条件：

| 输入 | 认领条件 |
|---|---|
| 异常记录 | `ExceptionCode == STATUS_ACCESS_VIOLATION`，`NumberParameters >= 2`，`ExceptionInformation[0] == 8` |
| 执行地址 | `ExceptionInformation[1]` 等于本次 Windows CONTEXT 的 PC |
| region | 该地址命中受管范围，且 `current_x == true` |
| Windows 页面 | 实际页面查询成功，`State == MEM_COMMIT`，没有 `PAGE_GUARD`，实际保护不含 X |

任一条件不满足即返回 `EXCEPTION_CONTINUE_SEARCH`，不因 region 命中而修改保护或转为后端致命失败。`host_x` 不单独参与认领，当前判定也没有单独排除 `PAGE_NOACCESS`；仿真取指及读写是否能够完成仍由[实际访存](memory.md#真实地址访存模型)决定。异常参数和页面字段分别采用 [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record) 与 [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information) 的系统含义。

PE32 的原生 AMD64 VEH 在执行地址命中可执行 region、但与原生 CONTEXT.Rip 不同的分支中，若 `ExceptionAddress` 等于该执行地址，会先向静态 TLS 的 CPU 输入采集 R8–R11 和实际隐藏向量组，并向当前 resume 实例或首次输入采集 TEB64 字段，再继续 Windows 搜索；R12–R15 是 Windows 转换寄存器，保留 Uc 输入中的 guest 值。该分支不进入 NX landing。

NX 已认领时，VEH 将原始 CONTEXT 转换到固定 CPU 输入，并把实际环境写回所属实例；首次 NX 尚无实例时使用引导输入。随后改写 landing PC 和参数，保持 SP、清除 TF，不装入虚拟调试寄存器。

首次 NX 的 landing 在 VEH 外建立 HOST 栈并登记线程资源；已有执行帧的 landing 则恢复本层 HOST 续行。它们不在每次 NX 时重复创建栈或线程记录。

后端以零初始化的 C 静态线程数据存放 NX 输入及当前 runtime 线程记录的借用指针，不执行动态构造。Windows loader 为模块和真实线程提供存储；线程记录在本线程执行资源取得后发布，真实线程结束后由线程资源索引回收，不另取动态 TLS 索引。VEH 不分配、不取得项目锁，landing 才取得线程执行资源。

静态存储与 VEH 回调约束见 [Microsoft 静态 TLS](https://learn.microsoft.com/en-us/cpp/parallel/thread-local-storage-tls)及 [VEH 回调](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)。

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
void runtime_veh_rehead(void); /* 当前实际 ABI、无项目锁/VEH，保留错误值 */
```

## 公开执行与返回

### 终结帧与返回边界

初始化提供初始 SP 和唯一正常返回边界 `context_return_boundary`。RUN、手动 emu_start 和 until 使用同一地址。PE32 入口按实际执行模式薄分派到 C32 或 C64 完整现场采集桩，在任何 C helper/API 前保存实际结果，完成后保留实际 CS；PE64 使用本 ABI 的采集桩。采集结果明确写入正常或异常完成 PC，不从内部 call 的长度推导公共地址。原生返回沿同一次进入前保存的 HOST CONTEXT 和原跨模式桥恢复本次公开执行帧，不建立 GUEST32 转换根。

初始调用帧与终结边界采用承载程序的 ABI：PE32 WoW64 为 x86 SEH，PE64 为 AMD64 展开帧。PE32 实例之后切入 AMD64，仍由 guest 的真实 AMD64 调用帧、函数表及系统分派决定异常搜索与展开。初始 x86 SEH 记录不成为 AMD64 终结帧；远返回栈中的 `[返回地址, CS]` 也不被改写为 AMD64 展开链。只有 Windows 实际到达对应 ABI 的公开终结帧才返回 `UC_ERR_EXCEPTION`；未到达时沿实际 Windows 未处理异常路径终止。后端不在 VEH 中替代该过程。

公开终结处理器只发起 Windows 真实展开；展开目标与进度由 Windows 的实际调用帧和工作现场持有。x64 以 `context_exception_boundary` 为 `RtlUnwindEx` 的目标 PC，该落点位于现有真实终结帧内；WoW64 保留 `RtlUnwind` 的调用续行与 SP 恢复，随后跳到同名异常完成落点。两条路径的系统依据见 [Windows 真实展开](../windows.md#真实展开与清理)。

```c
/* 承载线程的实际 GUEST 栈入口；采集现场后恢复本次 HOST 续行，不返回 GUEST。 */
__declspec(noreturn) void context_return_boundary(void);
__declspec(noreturn) void context_exception_boundary(void);
typedef struct runtime_hidden_state {
    uint64_t gpr[8]; /* 前4导逻辑R8–R11，后4只写GUEST物理转换字段。 */
    BYTE xmm[128], ymmh[128]; /* XMM8–15及YMM8–15上半部。 */
} runtime_hidden_state_t;
/* context及hidden借用汇编采集帧；C32早采hidden，PE64传NULL。
 * 写入线程NX输入后恢复同次HOST续行；无锁、非VEH。 */
__declspec(noreturn) void context_public_return(CONTEXT *context,
    const runtime_hidden_state_t *hidden);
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

### 事件处理

WinUc 中 CPU 事件先交原 Unicorn 用户 hook；`UC_HOOK_INSN_INVALID` 返回已处理、或 `UC_HOOK_INTR` 回调已被调用时，保留原消费语义。普通与原子访存故障先交对应无效内存 hook，修复后重试。未被 hook 消费的 CPU 与访存异常均完全退出内层，由 runtime 在样本环境中投递 Windows；CPU 异常由[故障事实转换](exception.md#cpu-故障事实与记录转换)取得记录，访存保留实际探测记录。样本处理器可继续执行或展开，原生 API 自己产生的异常及真实 callback 继续沿 Windows 分派。

只有异常仍未处理、Windows 已向公开实例的真实终结帧完成展开并到达异常完成落点，才返回 `UC_ERR_EXCEPTION`；非法指令和访存异常也遵循该终结结果，不提前返回 `UC_ERR_INSN_INVALID` 或 PROT / UNMAPPED。内部线程根的最终未处理异常沿 Windows 终止。普通 Uc 的原 Unicorn 错误返回不变；停止、count、until、timeout 与嵌套调用仍由既有执行控制处理。

## 真实 callback 与主动停止

callback 的普通返回、异常展开及资源清理由实际 Windows 帧完成。分析停止保留帧和当前 CPU；不设置 callback 取消目标，不为停止发起 RtlUnwind。参数和返回值日志继续记录实际发生的调用。嵌套 emu_start 返回不丢弃仍在途的调用日志；真实返回消费对应记录，到达异常或关闭完成落点时丢弃本范围余项。

## 实例关闭

最外层原生交接取得承载线程身份，记录入场栈的 reservation 和下列入场数据。实例持有这份数据，回调和嵌套原生执行不覆盖它。实际返回到同一 ABI 和 reservation 时，普通调用以 SP 越过入场水位、异常投递与无 handler 系统门以 SP 达到或越过入场水位为完成条件，随即释放线程身份，入场数据失效。x86 无 handler 系统门以原 guest ESP 及其 reservation 作为返回水位，不能以系统门临时 ESP 或参数区的位置代替。暂停和继续不改变归属。

```c
typedef struct runtime_native_entry {
    uint64_t sp;
    union {
        struct {
            uint64_t fault_pc; /* 异常投递PC或AMD64直接系统门的guest续行 */
            uint64_t rbx, rbp, rsi, rdi, r12, r13, r14, r15;
        } amd64;
        uint32_t seh; /* x86 入场前 sample.exception_list */
    };
    bool code64, call;
} runtime_native_entry_t;
```

入场只从交接 CPU 和实例的 TEB 视图取得数据。普通执行、异常投递、暂停和继续均不为关闭读取返回槽、查询函数表或虚拟展开。`native_owner` 是这份入场数据的有效期边界，不另存展开目标。x86 保留入场 SEH 链头，因为回调会有自己的登记。AMD64 保留可作为帧指针的非易失整数寄存器，关闭时当前回调的寄存器不能代替它们。

无须为关闭保存浮点、XSTATE 或整份 CONTEXT。依据见 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170#caller-callee-saved-registers)和 [x64 动态栈帧](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170#stack-allocation)。

关闭实例或新 RUN 放弃仍有在途原生调用的旧调用时，原线程在 GUEST 域计算展开目标。两种 AMD64 承载方式使用相同规则。普通调用从入场 SP 指向的真实返回槽取得调用方 PC，以入场 SP 加 8 为调用方 RSP。异常投递直接使用故障 PC 和入场 SP。关闭入口以此和入场非易失整数寄存器构造临时现场，调用 [RtlLookupFunctionEntry](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry)。

有函数表项时取 [RtlVirtualUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlvirtualunwind) 的 EstablisherFrame，无表项时沿用[叶函数](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64?view=msvc-170#unwind-procedure)的 RSP。目标只用于本次真实展开。x86 直接使用入场链头。

runtime 私有收尾函数由 `runtime_close` 与 `runtime_run` 共用，不新增公开接口。实例的 `native_unwinding` 仅在 native_owner 有效期间表示已布置真实展开入口，由收尾准备处写入、后续收尾调用读取；暂停保留，完成或真实线程终止释放所有者时清除，继续时使用当前 CPU，不能重新布置入口或重跑 finally。

`uc_close` 先调用 `runtime_close`。没有在途原生调用或其承载线程已经真实结束时，可以释放实例；否则只在原线程上用现有现场安装和 `uc_emu_start` 驱动 [RtlUnwindEx](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlunwindex)／RtlUnwind，完成真实 finally 与自有资源收尾后再释放。

错误线程、当前 ABI 与保存的原生调用 ABI 不同，或正常停止但尚未到达关闭完成落点时，返回 `UC_ERR_RESOURCE`；UC 的实际错误原样返回。不释放仍被引用的实例、栈、映像或日志。被中断时当前 CPU 保留实际执行现场，脚本可沿普通执行接口继续。实际完成落点只把完成 PC 交给宿主，由实际执行帧的完成边界释放原生调用所有者；即使这次结束是从中断处公开继续，随后关闭也可直接释放实例。

完成和释放之间不启动分析暂停。后端不保存待执行的 close 请求。guest 栈本身不满足 Windows 展开前提时，仍由 Windows 处理实际异常，不承诺修补其元数据或栈。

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

## 共源状态与 Windows 布局访问

runtime 的 TEB 视图使用下文固定布局，读写真实 TEB 时按所属 ABI 字宽访问。CPU 与 CONTEXT 的转换、缺席组、系统布局、共源编译及实际 ABI 桥完整定义在 [context](context.md#context-访问)。当前 Uc 仍是 CPU 的唯一权威来源，转换只借用本次输入与输出。

### WoW64 双架构环境与原生帧

Uc CPU 是寄存器、段缓存和当前执行模式的唯一权威来源。sample/sample64 分别保存同一实例的 TEB32/TEB64 字段视图；runtime_execute 在切换实例、嵌套和分析暂停的边界处理这两份视图。公开实例首次接入时从真实线程建立初态；首次 NX 已取得的视图不会被线程资源登记覆盖。

原生 AMD64 帧借用本次 HOST 帧的日志 scope，以及所属线程的 tid/file。干预日志在实际报告时读取同一 pending 数组的当前根并更新结果标记，不缓存数组元素，也不取得日志资源所有权。

`runtime_native_frame_t` 由本次真实交接调用持有。`nx_input.native_frame` 只在该调用期间指向它，调用结束后恢复外层帧地址。64 位 Windows 调用进入 32 位 guest callback 时，x86 landing 保留本次 CPU32 输入，通过同一原生帧恢复 HOST64 续行，再返回原 HOST32 调用，不建立第二个 callback 执行层。系统布局与固定 ABI 见[原生 AMD64 适配](context.md#wow64-原生-amd64-适配契约)。

PE32 首次 x86 或 AMD64 NX 使用同一静态 TLS 输入中的 first 字段交付引导数据，HOST32/HOST64 栈资源均在 VEH 外取得。C32 线程根接手两份独立栈资源，分别保存在 host_allocation 和 host_native_allocation；真实线程句柄进入 signaled 状态后，再通过对应的 RtlFreeUserStack 释放。CPU 故障事实仍只由当前实例本次退出持有，不取得线程期可执行槽。

内部线程根在仿真停止后需要交回原生执行时，以同一 Uc 的完整 CPU 映像调用 `context_enter_guest_cpu`，按实际 CS 选择系统现场；不经承载程序位数的 `CONTEXT` 缩窄。

## 线程状态与交接接口

样本的线程暂停和恢复请求由 Windows 直接处理。Get/Set handler 在本次调用内读写目标虚拟 CPU，样本负责所需的调用顺序和同步。runtime 管理线程的执行绑定及自有资源，不另建样本挂起计数或待应用的 Get/Set 请求；具体 API 行为见 [thread handler](../handlers.md#线程控制)。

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
#if defined(_WIN64)
    CONTEXT *host_context;
#endif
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
    native_wow64_state_t guest_wow64; /* PE32 GUEST的Windows保存值。 */
    uint64_t guest_conversion[4]; /* PE32 GUEST离开时的物理R12–R15，匹配sample64。 */
    gaddr_t initial_sp; /* Installed once by lazy CPU initialization. */
    void * __ptr64 startup_storage; /* 实例拥有的可写启动 CONTEXT 存储，首次 run 取得，关闭释放。 */
    struct runtime_startup * __ptr64 startup; /* 实例拥有的 TLS/DllMain/自动入口阶段，暂停保留，关闭释放。 */
    runtime_image_kind_t image_kind; /* NONE / PE / BINARY，构造成功的格式选择结果。 */
    gaddr_t binary_base; /* 仅 BINARY 有效，来源为 loader 成功输出，执行默认入口/RVA 转换使用。 */
    call_state_t * __ptr64 calls; /* Instance-owned pending call records, shared by its nested scopes. */
    void * __ptr64 native_owner; /* Held only while the oldest real native call remains on its stack. */
    bool native_unwinding; /* native_owner 有效期内：真实展开入口已安装，暂停后继续当前 CPU。 */
    gaddr_t native_stack; /* Reservation of the oldest native entry SP. */
    runtime_native_entry_t native_entry; /* Raw entry facts, valid while native_owner is held. */
    HANDLE * __ptr64 paused_threads; /* 本次分析停止实际取得的 SuspendThread 配对。 */
    uint64_t paused_count;
    runtime_memory_exception_t exception;
    runtime_exception_facts_t cpu_fault;
    runtime_exit_t exit;
    struct syscall_code * __ptr64 syscall_code; /* 实例拥有的系统门续行代码；关闭释放。 */
    gaddr_t syscall_continuation;
    runtime_syscall_gate_t syscall_gate;
    uint64_t region_version;
} runtime_instance_t;
struct runtime_thread {
    runtime_frame_t *resume;        /* 本线程当前真实 HOST 续行 */
    runtime_frame_t *active;        /* 当前 HOST CPU 访问，threads_lock 下发布 */
    runtime_frame_t *root;          /* 自有内部 Uc 的线程期根；没有时为 NULL */
    gaddr_t host_allocation;        /* 首次 NX 取得的 HOST 栈 reservation；真实线程结束后释放 */
    gaddr_t host_native_allocation; /* PE32首次NX根的独立HOST64栈，真实线程结束后释放 */
    runtime_nx_input_t *nx_input;   /* 首次 runtime 初始化前为 NULL；此后借用本线程静态交接输入 */
    runtime_identity_t identity;    /* 真实 tid、复制句柄与日志 */
    runtime_tls_view_t tls_view; /* 本线程静态 TLS 寻址表；跨公开 Uc 关闭保留。 */
    struct runtime_thread *next;        /* runtime 私有执行资源索引 */
    struct runtime_thread *sample_next; /* runtime 私有样本线程索引 */
};
```

`runtime_execute` 的返回值决定本次实际执行是否需要在公开返回边界进行分析暂停。最外层公开执行返回、且未到达实例关闭完成落点时，公开 emu_start、RUN 或关闭的返回帧暂停样本线程索引中除当前调用线程外的线程。内部线程根、嵌套执行及已完成关闭的路径不另行取得分析挂起配对。

公开实例的 CPU 是寄存器、context、hook 和仿真的共同权威来源。`sample` 只保存 TEB 栈字段及两个错误值；`host_context` 只用于真实 Windows 交接的宿主续行。下一次执行时，两者都不覆盖分析端修改后的 CPU。

### 执行边界

真实 SuspendThread / ResumeThread 的挂起计数归 Windows。如果本轮启动了超时计时线程，接管实例在收尾时会通过真实 Windows 线程句柄等待该线程结束，不以 QEMU 回调的 `exited` 标记代替线程结束；普通实例保留原来的处理路径。

等待计时线程和 Unicorn 原有收尾都完成、且实际向公开调用方返回时，后端才执行分析暂停。RUN 内部正常衔接的阶段之间不挂起和恢复线程。它保存本次成功取得的挂起线程句柄，继续执行时对每个句柄调用一次 ResumeThread，与本次挂起操作配对，不维护另一份软件计数。关闭实例时也归还该实例尚持有的真实挂起配对，不终止线程；样本自身的线程和指针生命周期仍由调用方安排。

挂起线程前，后端以 Windows HeapLock 锁住私有堆，保证其他样本线程不持有堆的临界区；挂起完成后立即 HeapUnlock，分析端不跨暂停持有堆锁。依据：[HeapLock](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaplock)。region 写者排除与暂停读者的资源寿命归 [region](memory.md#分析暂停期间的元数据)。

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

真实线程句柄进入 signaled 状态后，后端才回收线程记录、已建立的执行资源及日志。PE32 首次 NX 建立的 HOST64 用户栈由 context 转移其 allocation 地址给 runtime_thread.host_native_allocation，回收方与 HOST32 栈一起在真实线程结束后通过对应的 RtlFreeUserStack 释放。

回收方先从两个索引中移除同一记录，再于锁外释放一次。对于只有身份、尚未接入 runtime 的记录，回收方只释放身份资源。公开 Uc 由调用方通过 uc_close 关闭，分析暂停不关闭线程日志。主 EXE 的静态 TLS 寻址视图与日志一样属于真实线程资源，线程回收在锁外遍历并释放全部自有表分配，公开实例关闭不释放当前表、旧表或其借用的 Windows 数据块。

`threads_lock` 保护两个索引、身份节点与执行绑定。锁内可查询线程状态、比较身份、复制快照句柄及扩容上述数组。完整句柄身份比较使用 `common_same_object64` 的 HOST 内 NT 调用，不切换 GUEST 环境。线程资源的取得与回收、线程挂起与恢复均在 `threads_lock` 外进行。`threads_lock` 和 `region_lock` 不嵌套。

## 实例状态

实例保存 guest 栈与当前 guest TEB 环境、必要仿真异常事实、syscall 续行和 region 版本；TB 的精确源字节由 TCG 拥有。每个字段按实际读取者和资源归属保留；初始化信息不作为执行完成状态。
