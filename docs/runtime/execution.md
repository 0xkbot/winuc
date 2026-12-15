# 执行、原生交接与宿主续行

[runtime 目录](README.md) · [设计入口](../README.md)

本文中的执行帧（`runtime_frame_t`）是一次公开执行调用或内部线程根在 HOST 栈上的真实 C 调用帧。它持有本层宿主续行和日志消费范围；Windows 的 API 与 callback 调用帧则留在 GUEST 栈上。landing 是 VEH 重定向后的后端入口，负责在 VEH 返回后恢复 HOST 续行。环境切换逻辑在文中也称为 env。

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

## 现场范围

Uc CPU 保存公开接口和仿真使用的当前状态。Windows 交接使用与本次实际执行 ABI 对应的 CONTEXT；线程 handler 则在自己的调用栈上建立临时 CONTEXT。本次交接的 `guest_context` 只是安装输入，不拥有另一份当前 CPU。

后端不更换真实 TEB 对象，只切换其中约定的环境字段。GPR、段、x87/SSE 经 `NtContinue` 安装，系统安装时的段合法性与权限由 Windows 判定；x64 与 WoW64 x86 的 AVX 状态通过 `CONTEXT_XSTATE` 提交。

进入 GUEST 时安装样本 EFlags.TF；NX VEH 先把受支持的原始现场转换到固定 CPU 输入，再清除将要恢复的 `ContextRecord` 中的 TF 和调试组位。这两个动作按[断点与单步](../exception.md#断点与单步)配对。Dr0–Dr7 只作为虚拟 CPU 寄存器保存，不装入硬件。

## 现场存储

HOST ABI 续行保存在实际 C 帧中，GUEST 安装现场保存在交接调用帧中，NX 存储由 Windows 模块静态 TLS 提供，不由后端在 VEH 内分配。GPR、flags、x87/SSE、AVX 转换与 CONTEXT/XSTATE 布局见 [common](../common/context.md#context-访问)。

AMD64 基础字段映射由同一份 runtime 实现分别编译进 PE64 后端和 PE32 内嵌 AMD64 代码。PE32 中的原生 handler 通过现有适配接口使用这份映射和系统布局。NX 捕获、GUEST 安装及线程 Get/Set 分别按自己的有效组和请求组消费现场，不合并 HOST 续行与 GUEST 状态。系统现场之间的组复制交给 Windows；字段映射不持有长期状态，也不另建跨位数调用。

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

## 转移入口

```c
bool context_capture_host(CONTEXT *context) __attribute__((returns_twice));
void context_enter_guest_cpu(runtime_frame_t *frame,
    const runtime_cpu_state_t *guest, const runtime_memory_exception_t *exception);
void context_enter_guest(runtime_frame_t *frame, const CONTEXT *guest,
                         const EXCEPTION_RECORD *record, bool second_chance);
void context_cpu_export(uc_engine *uc, CONTEXT *context);
void context_cpu_import(uc_engine *uc, const CONTEXT *context);
```

这里描述的是执行域交接的 CPU 传输：runtime 从 Uc 导出本次输入，dispatch 修改同一输入，context 直接消费它，不先写回 Uc 再导出。`context_enter_guest_cpu` 按输入 CPU 的实际 CS 选择安装 ABI，并将输入保存在本线程的 `runtime_nx_input_t.cpu` 中。NX 返回时，该字段改为实际返回现场；landing 恢复 HOST 后再向 Uc 导入一次。

辅助访存只消费自己的结果，不把辅助 CONTEXT 导入 Uc。辅助入口清除 TF；原 guest flags 仍由 Uc 持有，不由辅助指令触发 guest 单步。

公开分析操作直接修改同一 Uc，不发布快照、不建立延迟 Set。接口、Windows 安装窗口及 LastError/LastStatus 保护遵守 common 契约。

## 环境切换

HOST 与 GUEST 使用独立的栈，共用 TLS/FLS、PEB、激活上下文栈及 CRT errno。实例 sample 保存样本 TEB 字段；切入目标域时安装这些字段，切出时采集其即时值。WoW64 的 TEB32 与 TEB64 是 Windows 的两个不同对象，各自保留即时字段视图；暂停时由同一实例保存，嵌套只选择当前实际执行帧所属实例，不复制和恢复外层 sample。x86 ExceptionList 跨分析暂停保留。寄存器和段基址的初态只在 CPU 首次初始化时建立。

### 栈视图

安装前，若 GUEST SP 不在已保存的 `StackLimit` 到 `StackBase` 范围内，后端为本次安装准备能覆盖该 SP 的临时栈视图。同 ABI 路径中，SP 若仍在原 `DeallocationStack` 到 `StackBase` 的 reservation 内，临时 `StackLimit` 取该 reservation 的基址。PE32 的 AMD64 路径若使用同一实例的 TEB32 栈 reservation，则先复用 sample32 的栈字段。

其余情况按 `NtQueryVirtualMemory` 返回的实际区段建立视图。非 `MEM_FREE` 区段的 `DeallocationStack` 取真实 reservation 的 `AllocationBase`；查询从该基址前进至包含 SP 的区段，以该区段的起点作为 `StackLimit`，不把从 SP 开始查询得到的后缀当作完整区段，也不以提交区起点覆盖 reservation 基址。

`MEM_FREE` 没有所属 reservation，因此以查询的 `BaseAddress` 设置本次 `DeallocationStack` 和下界。字段的系统含义见 [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-memory_basic_information)。页面查询实际失败沿 common 致命边界处理。

Windows 继续负责 guard、栈增长和实际 `StackLimit` 更新。返回时，如果临时栈字段仍与安装值完全相同，后端恢复原保存视图；Windows 已改变的字段视图则保留其实际结果。

## NX 交接

VEH 只认领我方 NX 和本次精确探测（probe）指令的异常。探测是后端在 GUEST 环境中执行的一次实际辅助访问，见[访存模型](memory.md#真实地址访存模型)。处理 NX 时，VEH 先将原始 CONTEXT 转换到固定 CPU 输入，并把实际环境写回所属实例；首次 NX 尚无实例时使用引导输入。随后，VEH 改写 landing PC 和参数，保持 SP、清除 TF，不装入虚拟调试寄存器。

首次 NX 的 landing 在 VEH 外建立 HOST 栈并登记线程资源；已有执行帧的 landing 则恢复本层 HOST 续行。它们不在每次 NX 时重复创建栈或线程记录。

后端以零初始化的 C 静态线程数据存放 NX 输入及当前 runtime 线程记录的借用指针，不执行动态构造。Windows loader 为模块和真实线程提供存储；线程记录在本线程执行资源取得后发布，真实线程结束后由线程资源索引回收，不另取动态 TLS 索引。VEH 不分配、不取得项目锁，landing 才取得线程执行资源。

依据：[Microsoft 静态 TLS](https://learn.microsoft.com/en-us/cpp/parallel/thread-local-storage-tls)、[VEH 约束](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)；Wine 11.0 的 ntdll loader `alloc_tls_slot` 为已有线程建立模块数据，`alloc_thread_tls` 先于线程通知建立新线程数据，见 [Wine 11 loader](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/loader.c)。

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

## 真实 callback 与主动停止

callback 的普通返回、异常展开及资源清理由实际 Windows 帧完成。分析停止保留帧和当前 CPU；不设置 callback 取消目标，不为停止发起 RtlUnwind。参数和返回值日志继续记录实际发生的调用。嵌套 emu_start 返回不丢弃仍在途的调用日志；真实返回消费对应记录，到达异常或关闭完成落点时丢弃本范围余项。

## 实例关闭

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

入场只从交接 CPU 和实例的 TEB 视图取得数据。普通执行、异常投递、暂停和继续均不为关闭读取返回槽、查询函数表或虚拟展开。`native_owner` 是这份入场数据的有效期边界，不另存展开目标。x86 保留入场 SEH 链头，因为回调会有自己的登记。AMD64 保留可作为帧指针的非易失整数寄存器，关闭时当前回调的寄存器不能代替它们。

无须为关闭保存浮点、XSTATE 或整份 CONTEXT。依据见 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170#caller-callee-saved-registers)和 [x64 动态栈帧](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170#stack-allocation)。

仅在关闭仍有在途原生调用的实例时，原线程在 GUEST 域计算展开目标。两种 AMD64 承载方式使用相同规则。普通调用从入场 SP 指向的真实返回槽取得调用方 PC，以入场 SP 加 8 为调用方 RSP。异常投递直接使用故障 PC 和入场 SP。关闭入口以此和入场非易失整数寄存器构造临时现场，调用 [RtlLookupFunctionEntry](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry)。

有函数表项时取 [RtlVirtualUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlvirtualunwind) 的 EstablisherFrame，无表项时沿用[叶函数](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64?view=msvc-170#unwind-procedure)的 RSP。目标只用于本次真实展开。x86 直接使用入场链头。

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

## 公开执行与返回

### 终结帧与返回边界

初始化提供初始 SP 和正常返回边界 `context_return_boundary`。脚本可将该边界作为 until，也可自行布置调用栈与停止地址。原生代码直接返回该边界时，汇编入口采集实际返回时的 CPU 现场，并回到本次公开执行帧。

初始调用帧与终结边界采用承载程序的 ABI：PE32 WoW64 为 x86 SEH，PE64 为 AMD64 展开帧。PE32 实例之后切入 AMD64，仍由 guest 的真实 AMD64 调用帧、函数表及系统分派决定异常搜索与展开。初始 x86 SEH 记录不成为 AMD64 终结帧；远返回栈中的 `[返回地址, CS]` 也不被改写为 AMD64 展开链。只有 Windows 实际到达对应 ABI 的公开终结帧才返回 `UC_ERR_EXCEPTION`；未到达时沿实际 Windows 未处理异常路径终止。后端不在 VEH 中替代该过程。

公开终结处理器只发起 Windows 真实展开；展开目标与进度由 Windows 的实际调用帧和工作现场持有。x64 以 `context_exception_boundary` 为 `RtlUnwindEx` 的目标 PC，该落点位于现有真实终结帧内；WoW64 保留 `RtlUnwind` 的调用续行与 SP 恢复，随后跳到同名异常完成落点。两条路径的系统依据见 [Windows 真实展开](../windows-exceptions/unwind.md#真实展开与清理)。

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

### 事件处理

WinUc 中 CPU 事件先交原 Unicorn 用户 hook；`UC_HOOK_INSN_INVALID` 返回已处理、或 `UC_HOOK_INTR` 回调已被调用时，保留原消费语义。普通与原子访存故障先交对应无效内存 hook，修复后重试。未被 hook 消费的 CPU 与访存异常均完全退出内层，由 runtime 在样本环境中投递 Windows；CPU 异常由[故障事实转换](../exception.md#cpu-故障事实与记录转换)取得记录，访存保留实际探测记录。样本处理器可继续执行或展开，原生 API 自己产生的异常及真实 callback 继续沿 Windows 分派。

只有异常仍未处理、Windows 已向公开实例的真实终结帧完成展开并到达异常完成落点，才返回 `UC_ERR_EXCEPTION`；非法指令和访存异常也遵循该终结结果，不再提前返回 `UC_ERR_INSN_INVALID` 或 PROT / UNMAPPED。内部线程根的最终未处理异常沿 Windows 终止。普通 Uc 的原 Unicorn 错误返回不变；停止、count、until、timeout 与嵌套调用仍由既有执行控制处理。

## 共源状态与 Windows 布局访问

后端自有的 runtime_fields_t / native_fields32_t 使用同一固定记录：exception_list、stack_base、stack_limit、deallocation 均为 uint64_t，guaranteed_stack_bytes、last_error、last_status 为原32位标量。

该记录是 Windows TEB 字段的本次视图，不是 TEB 的原始二进制结构；读写真实 TEB 时按实际 x86/x64 字宽访问。runtime_instance_t 的宿主地址槽固定为64位指针，两个编译版本使用一致布局，Windows32字段按原宽度读写，不增加来源或窄化检查。

纯 CPU 与 Windows CONTEXT 的导入、导出、实际捕获由 context_state.c 共源生成两种 ABI。context_state_export / context_state_import 只读写调用方给出的 CPU 与系统布局；import 仅合入 ContextFlags 指定的有效组。

context_state_capture 用于实际交接捕获，保留既有默认浮点初态及兼容模式隐藏寄存器语义。CONTEXT 存储由 common_context_storage_size / common_context_init 按本次 ABI 提供。CPU 访问器仍只在所属 HOST 读取、写回 Uc，不另建 CPU 状态。

Windows WoW64 所必需的首次 NX、HOST 续行、TEB 安装、callback 返回和异常桥保留在 context_wow64.c；HOST 取得的配置与入口接线归 context_carrier.c。两者只承担真实 ABI 交接，不再含另写一份的 CPU/CONTEXT 转换算法；实际 AMD64 关闭展开的算法由 context_unwind.c 在正常 x64 与 PE32 内 AMD64 构建间共用。

实际机器模式与环境切换只保留在 common_native_call64、context_native_call32、context_enter_guest_cpu / 原生执行与callback返回这些真实边界：前者是HOST内部调用，第二类访问C32所有者，第三类安装和恢复实际Windows续行。各业务函数直接使用所属ABI的共源编译结果，不各自检测CS、保存通用现场或维护另一套切换状态机。

### WoW64 双架构环境与原生帧

Uc CPU 是寄存器、段缓存和当前执行模式的唯一权威来源。sample/sample64 分别保存同一实例的 TEB32/TEB64 字段视图；runtime_execute 在切换实例、嵌套和分析暂停的边界处理这两份视图。公开实例首次接入时从真实线程建立初态；首次 NX 已取得的视图不会被线程资源登记覆盖。

原生 AMD64 帧借用本次 HOST 帧的日志 scope，以及所属线程的 tid/file。干预日志在实际报告时读取同一 pending 数组的当前根并更新结果标记，不缓存数组元素，也不取得日志资源所有权。

`runtime_native_frame_t` 由本次真实交接调用持有。`nx_input.native_frame` 只在该调用期间指向它，调用结束后恢复外层帧地址。64 位 Windows 调用进入 32 位 guest callback 时，x86 landing 保留本次 CPU32 输入，通过同一原生帧恢复 HOST64 续行，再返回原 HOST32 调用，不建立第二个 callback 执行层。系统布局与固定 ABI 见[原生 AMD64 适配](../common/wow64.md#wow64-原生-amd64-适配契约)。

首次 AMD64 NX 使用同一静态 TLS 输入中的 first 字段交付引导数据，HOST32/HOST64 栈资源均在 VEH 外取得。C32 线程根接手两份独立栈资源，分别保存在 host_stack 和 host_native_allocation；真实线程句柄进入 signaled 状态后，再通过对应的 RtlFreeUserStack 释放。CPU 故障事实仍只由当前实例本次退出持有，不取得线程期可执行槽。

内部线程根在仿真停止后需要交回原生执行时，以同一 Uc 的完整 CPU 映像调用 `context_enter_guest_cpu`，按实际 CS 选择系统现场；不经承载程序位数的 `CONTEXT` 缩窄。
