# CPU 现场、CONTEXT 与 WoW64 适配

现场转换、安装、探测、WoW64 适配及对应汇编集中在 `src/backend/runtime/context/`，模块内部跨目录声明按实际使用的 runtime 头引用；源码仍按既有 ABI 集合共源编译。

本文定义 Uc CPU 与 Windows CONTEXT 的转换、系统布局和安装原语，以及共源 ABI 与 PE32 内 AMD64 适配。Uc CPU 始终是寄存器和当前执行模式的权威来源；执行帧、TEB 视图与 NX 时序归[执行与线程](runtime.md)。

## WoW64 CPU 与混合执行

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

接管实例及其 `uc_context` 的寄存器接口支持完整 x86-64 寄存器集合，同时保留 UC 同名 32/16/8 位别名、batch 与 context 读写。context 保存、恢复直接使用 Unicorn CPU 映像，包含段缓存与当前模式；context 的内部访问能力随 context 自身存活，不借用源 Uc 的生命周期。

`emu_start(begin, ...)` 将完整 begin 写入当前 CPU，停止后在 64 位代码中继续执行时不截断 PC。`uc_query` / `ctl_get_mode` 仍报告创建模式，当前译码方式由 CPU 架构状态表达。

### 自有段描述符表与 context

接管 CPU 自有的用户段描述符表由 Uc 取得并释放。保存的 CPU context 同时拥有这张自有表的字节副本，其自有 GDTR 以 context 模式元数据中的归属位表示，内容不保存 context 缓冲区的裸指针。`context_reg_*` 按当前 context 地址计算副本位置，恢复到 Uc 时指向目标 Uc 自有表。

Python 既有 bytes/pickle 搬移 context 后仍可直接读写和恢复。因此离开原 Uc 生命周期后，`context_reg_*` 仍可独立消费该 context。样本设置的外部 GDTR/LDT 地址仍是 guest 内存地址，CPU context 不复制其内存或生命周期。

普通 Uc 显式恢复含 WinUc 自有 GDT 的 context 时，x86 架构导入仅复制固定 CPU 区，把 GDT 副本取得为目标 Uc 资源并重定位 GDTR；后续架构 restore 负责该资源的导入，关闭 Uc 释放。该动作不设置 `uc->win`、不启用 Windows 访存或 hooks，也不把表映射到普通 Uc 的虚拟内存。

普通 Uc 的 `context_size/save` 仍保持原 CPU-only 路径，已分配的普通 context 容量不因导入改变；其 GDTR 仍按普通内存模型只保存地址。纯普通 Uc 之间恢复保持原 generic 路径。

WinUc 从 CPU-only context 恢复时保留 attach 确定的私有表存储与容量，只安装来源 GDTR；已有 context 的保存容量保持稳定。

## CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc CPU 是公开寄存器、hook 修改、线程 Get/Set 及实际执行的唯一权威来源。Windows CONTEXT 只用于交接格式、每层 HOST 续行，以及线程 handler 调用栈上的临时转换。NX 输入由 Windows 本次真实现场转换为固定 CPU 传输格式，保存在模块静态 TLS 的 `runtime_nx_input_t.cpu` 中。它不是由私有堆分配的 `runtime_thread_t` 线程资源记录。线程 Set 在本次 handler 内将请求组写入目标虚拟 CPU，不保留已发布副本或待应用状态；具体时序见[线程控制](../handlers.md#控制流操作时序)。

```mermaid
flowchart LR
    cpu[当前 Uc CPU / 公开寄存器 / hook] --> export[导出到本次调用帧 guest_context]
    nx[Windows 本次 NX 原始 CONTEXT] --> replace[完整替换支持组，清除缺席旧状态]
    replace --> cpu
    cpu --> local[Get/Set 调用栈临时 CONTEXT]
    set[线程 Set 的所选组] --> local
    local --> cpu
    export --> native[NtContinue / NtRaiseException 安装]
    capture[本层 HOST 调用帧 host_context] --> restore[NX landing 恢复 host_env 后 NtContinue]
    restore --> continuation[恢复本次 context_enter_guest 的 C 续行]
```

### 系统布局与复制

两种位数使用同一套系统布局流程，均令 `g_context_xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)`。`g_context_flags` 选择 CONTROL、INTEGER、SEGMENTS、XSTATE；x64 还包含 FLOATING_POINT，WoW64 x86 则包含 EXTENDED_REGISTERS、不包含 FLOATING_POINT，避免同时安装未同步的 FNSAVE 初值与实际 FXSAVE。两种位数都不安装调试组。后端只承担 legacy x87/SSE 与 AVX；AVX-512、AMX 不进入分配或交接范围。

初始化所用的最大组为 `g_context_flags | CONTEXT_FLOATING_POINT | CONTEXT_DEBUG_REGISTERS`，`g_context_size` 按同一全集及所选 XSTATE 计算，使临时 Get/Set 缓冲能够复制调试组。后端先调用 `InitializeContext2` 取得所需大小，再在各所有者提供的存储中调用它，取得实际 CONTEXT 指针及对齐布局。

最终安装 guest 现场前，后端将请求组收窄为实际 `ContextFlags`，保留初始化所得的布局容量，不自行推算 CONTEXT_EX 偏移或压缩 XSTATE 大小。

[InitializeContext2](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-initializecontext2) 建立系统布局与 flags，基本 CONTEXT 的其余内容未定义。

`LocateXStateFeature` 定位各组件，`GetXStateFeaturesMask` 读取有效组，`SetXStateFeaturesMask` 选择请求或安装组。硬件 XSAVE 缓冲与 Windows CONTEXT 的连续布局不同，不能把前者直接覆盖到后者。

依据为 [LocateXStateFeature](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)：组件须由该接口定位，不保证相邻组件的间距。[GetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getxstatefeaturesmask) 则明确，缺席位表示处理器初态，相应组件字节未定义。

`common_context_init` 只建立安装及 Get/Set 所需的系统布局，不设置寄存器值。NX 捕获把 Windows 有效组转换为 `runtime_cpu_state_t`，可见缺席组取处理器初态，AVX 缺席时可见上半部取零。WoW64 x86 的 CONTEXT 不表示 R8–R15、XMM8–15 与 YMM8–15，这些槽沿本次切入前的 Uc 输入保留，不因 32 位格式缺席而清零；不为保存 NX 输入建立扩展 CONTEXT 副本。转换结果只服务本次交接，不取代 Uc CPU。

```c
/* 调用方提供 common_context_storage_size() 字节；返回本次 ABI 的系统 CONTEXT 指针，存储寿命归调用方。 */
size_t common_context_storage_size(void) UC_ABI(common_context_storage_size);
CONTEXT *common_context_init(void *storage) UC_ABI(common_context_init);
```

CPU 导出将完整受支持状态写入本次安装 CONTEXT；线程 Set 的部分复制仍由实际 handler 使用系统 CopyContext，保留未请求组。XSTATE 组件继续经系统接口定位，不能自行推算偏移。

AMD64 的 CPU 与基础 CONTEXT 字段映射由 runtime 的同一份内部实现提供，分别编译进 x64 后端和 PE32 内嵌的 AMD64 代码。映射只承担 UC 寄存器表示与 Windows 字段之间的转换；NX 捕获仍按实际有效组初始化缺席状态，GUEST 安装使用安装组，线程 Get/Set 使用本次请求组。

Windows CONTEXT 之间的组复制交系统 CopyContext / RtlCopyContext；后端不重复实现基础组选择规则。[CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext) 定义了按请求组和源有效组复制、保留未请求目标内容的语义。

FXSAVE 与 FNSAVE 的表示转换继续由后端完成：x87 完整 tag 与压缩 tag、80 位寄存器、控制/状态及 FIP/FDP 的形状不同，系统布局复制不能替代这些 CPU 语义转换。x86 同时出现 FLOATING_POINT 与 EXTENDED_REGISTERS 时，真实 x87/SSE 状态以 FXSAVE 表示为权威；单独 Set 浮点组时，后端按[线程控制](../handlers.md#控制流操作时序)转换，保留未请求的 SSE/AVX 状态。两种位数的 XSTATE 交接均不改变 Unicorn 的指令支持范围。

x64 顶层 `CONTEXT.MxCsr` 同样属于 FLOATING_POINT 组的实际内容，不能只复制 `FltSave.MxCsr`。在现场转换和线程 Get/Set 的 guest 实际访存边界，若系统 `CopyContext` 成功，且请求和源均包含该组，后端还须从同一权威源复制顶层 `MxCsr`。未选择浮点组时保留目标值，不增加状态或平台分支。

### 现场安装与续行原语

原生 `NtContinue(context, FALSE)` 在本线程安装指定现场；原生 `NtRaiseException(record, context, TRUE)` 以指定现场进行首次机会分派。PE32 承载的 x86 和 AMD64 输入均由同一次实际 C64 调用帧使用原生 AMD64 CONTEXT 安装；目标 CS 决定恢复后的执行模式。真实 API、callback 和正式异常投递的 GUEST 输入使用交接调用帧上的系统扩展布局，HOST 续行使用基础 CONTEXT。现场所有权与接口见 [runtime](runtime.md#现场存储)，异常记录有效期见[异常投递](exception.md#仿真指令故障向-windows-投递)。

后端交接不调用 WoW64 的 x86 `NtContinue`，避免把 HOST/GUEST 的现场安装当作样本的 WoW64 APC 或异常返回。项目固定 Wine 12.0-rc2（`ebef8a7e271b403529f7f757c1e3e9e699165ff9`）的 `dlls/wow64/syscall.c` 中，`wow64_NtContinueEx` 按传入 CONTEXT 指针查找真实 APC 帧并更新 `WOW64_TLS_APCLIST`；后端的临时现场不是该帧的原 CONTEXT。样本自身的继续请求仍执行 Windows 原流程。Windows/WoW64 继续机制见[WoW64 异常往返](../windows.md#wow64-异常的跨架构往返)。

页面访问权限探测、整数值读写及原子比较交换（CAS）的辅助指令只借用本次 Uc 的 SP、EFLAGS 和实际执行 ABI，以基础 CONTEXT 安装 CONTROL、INTEGER、SEGMENTS 所需字段及本次操作数，不建立扩展布局或导出、安装 guest FP/XSTATE。辅助异常只返回真实异常事实与整数结果，完成边界采集即时 TEB 后恢复 HOST；不把辅助 CPU 导回 Uc。

未被用户 hook 消费的故障，由正式投递路径重新读取完整 guest CPU。辅助安装、真实 guest 安装和 HOST ABI 续行的范围各由其实际消费者决定；探测的 TF、线性地址和系统段要求归 [runtime 的真实地址访存模型](memory.md#真实地址访存模型)。

HOST 续行使用本层调用帧中的基础 AMD64 `CONTEXT`，按 C ABI 的续行需求捕获寄存器、栈和浮点环境，不建立扩展布局，也不采集 AVX。基础捕获接口可能同时写入其它基础字段，这不扩大 HOST 的保存义务。系统 `RtlCaptureContext` 保存基础现场，薄入口修正 PC/SP 及恢复时的返回值。PE32 的 HOST32 继续由原生 C64 调用返回及原跨模式桥完成，不另捕获或安装一份 CONTEXT32。

x64 的易失组、YMM 上半部及 MXCSR 状态位不属于 HOST 跨调用保存义务，依据为 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention#callercallee-saved-registers)；x86 非易失通用寄存器的要求见[参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。guest CPU 的完整 FP/XSTATE 安装与导入保持原契约，不能将 HOST 保存范围的收窄应用于 guest。

公开原生返回的完整现场采集归 [runtime](runtime.md#终结帧与返回边界)，不采用 HOST 续行的保存范围。

安装前，后端先写入目标 TEB 字段，随后立即在来源 SP 上调用安装现场的 NT stub，直接使用本次目标 CONTEXT。这构成一段明确的“目标 TEB / 来源 SP”短窗口：窗口内只执行完成该 NT 调用所需的 ABI 指令及系统 stub，不运行 Unicorn、guest 或其它辅助 API。

安装 GUEST 现场和 NX 恢复 HOST 时均遵守此限制；NT 调用若实际返回，则沿现有最小致命路径处理。窗口之外，真实 TEB 与活动栈对应。样本栈的覆盖规则和 CFG 前提见 [runtime 栈视图](runtime.md#栈视图)及[平台约束](exception.md#平台约束)。

项目修补版 Wine 的 FP 现场处理见 [Wine 现场安装与异常桥](exception.md#wine-现场安装与异常桥)。

WoW64 异常桥的 `BTCpuResetToConsistentState` 仅转换来源 AMD64 CONTEXT 的有效基础组，未选择的调试组不读取、不安装。AMD64 浮点组映射为 x86 的 FLOATING_POINT 与 EXTENDED_REGISTERS 两种表示；本次栈上基础 WOW64_CONTEXT 不表示扩展布局，因此不直接传入 XSTATE 标志。该转换在 Wine 的实际异常桥中完成，后端的正式投递仍只提供既定有效组，不为系统转换扩大调试现场的保存或安装范围。

固定 Wine 的 `dlls/ntdll/unix/signal_x86_64.c` 中，原生 `NtContinueEx` 经 `signal_set_full_context` 恢复现场。上游 `NtSetContextThread` 的 CONTROL 分支不复制 CS/SS，syscall frame 仍保存原生入口的 CS64；因此只设置目标 RIP/RSP 会让 x86 代码在 AMD64 模式运行。项目的 `wine-amd64-continue-segments.patch` 在完整恢复成功且 CONTROL 有效时，将请求的 SegCs/SegSs 写入该 frame 的既有 cs/ss 槽，由原有 `iretq` 恢复目标模式。INTEGER 组的恢复标志沿原流程处理；通用 SetContext 和异常分派准备不改变。观察依据为上述固定提交的 `NtContinueEx`、`signal_set_full_context`、`NtSetContextThread` 与 `__wine_syscall_dispatcher` 实现。

原生 NX landing 恢复 HOST 和首次原生 landing 安装新 HOST 栈时，来源 TEB32/TEB64 字段由本次真实 C64 帧的局部存储持有。切换目标字段前先读取当前来源视图；NtContinue 若实际返回，先以直接字段写回恢复两种来源视图，再运行原生故障行构造与终止。来源副本仅用于该次失败返回，不发布、不修改目标续行字段；正常安装仍由 Windows 直接恢复目标现场。

### 后端执行栈

后端新建的执行栈使用当前系统模块导出的 `RtlCreateUserStack` / `RtlFreeUserStack` 配对分配和释放。这两个调用直接放在取得与释放资源的位置，不增加资源转发层；所有者与真实入口的生命周期见 [runtime](runtime.md#现场存储)。初始化取系统返回的 `INITIAL_TEB.StackBase`、`StackLimit`、`StackAllocationBase`，其中最后一项安装到 TEB.DeallocationStack。

Windows 维护实际栈增长与 StackLimit。runtime 切出时保存其即时值，切入时恢复，不用创建时的快照覆盖已增长的现场。普通代码页及 guest 自行请求的 VirtualAlloc 不属于此替换范围。

栈入口按实际 ABI 取得，不固定系统模块 RVA。执行期间的样本 guard、栈增长及 TEB 交接按[异常交接](exception.md#栈增长与栈溢出)执行。

后端不采用 Fiber：[Microsoft Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers) 定义 FLS 随 Fiber 切换，不能代替本项目的环境交接。系统 TLS 数据块、动态 TLS/FLS 与激活上下文仍由真实线程持有；受管主 EXE 的静态 TLS 寻址视图由 [runtime](runtime.md#静态-tls-寻址视图)定义，仿真读取经 TEB 改道，真实 TEB 不安装该视图。

## 共源编译与共享对象

common、日志、时间、内存及各 handler 的业务实现按所属模块共用源码，分别编译所需 ABI；仅保留系统原型、布局访问及实际域切换差异。跨 ABI 的自有共享对象使用同一明确布局，地址字段固定为 64 位，计数与同步字段由实际消费者需要确定固定宽度，只有所属模块定义权威存储。x86 地址扩展后取回依赖无损往返契约，不增加来源判断、窄化校验、重复状态或备用实现。

纯格式化和策略算法就地使用本次 ABI 的真实调用帧与系统入口；同一算法不因 native64 文件或入口名重复维护。C32 Unicorn 状态及 C32 自有资源仍由取得它们的实现访问；必要桥接仅用于这些实际消费者。CONTEXT、TEB 字段、NT 参数结构和 ABI 寄存器由实际执行架构的适配处理，不共享不兼容的原始 Windows 布局。

错误保护、实际拷贝、观察读取及对象身份比较由 common_access.c 共源生成两种 ABI。common_errors_t 固定保存当前 TEB 的 LastError / LastStatusValue，并在 PE32 内 AMD64 路径保存对应 TEB32 的两项错误；四字段均为 32 位，记录只在本次调用帧使用。

声明的 UC_ABI(name) 只在共源 AMD64 编译时选择内部链接符号 name_abi64，调用处和模块接口使用同一基本名称；不在每个函数中查询 CS。common_failure_t 的文本地址固定为 64 位指针槽，定位标量仍使用同一固定布局，格式化与写入终止由 common_fault.c 共源实现。

common_alloc / common_free 仍由取得私有堆的 HOST 实现调用；共源编译不把 PE32 HeapAlloc / CRT 导入入口当作 AMD64 函数执行。原生编译需要的局部字节拷贝、置零和比较由 common_abi_int.h 提供本地机器码，不改变普通 guest 参数异常边界。g_page_size / g_allocation_granularity 的唯一存储使用 SYSTEM_INFO 对应的 DWORD，以供两个编译版本直接读取。

## WoW64 原生 AMD64 适配契约

本节定义原生 AMD64 接入的 ABI、状态和执行边界。原生 AMD64 代码由后端自身的 PE32 映像承载，其非叶函数的展开表交原生 `RtlAddFunctionTable` 登记；不另装载样本或后端 PE64 DLL。函数表描述真实调用帧，Windows 执行搜索、展开和现场恢复。[RtlAddFunctionTable](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

Windows 系统暂停32保存区与 Uc 逻辑 CPU 分别消费。`native_wow64_state_t` 以 179 个 `uint32_t` 保存系统 `WOW64_CONTEXT` 的 716 字节布局，4 字节对齐；只请求 CONTROL、INTEGER、SEGMENTS、EXTENDED_REGISTERS，以 EXTENDED 作为唯一 legacy 表示。GUEST 保存值由所属实例唯一持有，首次 NX 尚无实例时由 TLS 引导值暂存并转交；HOST 保存值由本次实际 C64 进入帧持有。首次建立 HOST32 根、写入 HOST 初态前先保存原系统暂停32值。每次切入 GUEST 保存当前 HOST 值并安装 GUEST 保存值；每次切出保存 GUEST 即时值并安装同次 HOST 值。最后安装完整 GUEST64 CPU，不能把系统暂停32 legacy 当作 GUEST64 硬件 FP 快照。暂停保留保存区，嵌套各自读取所属实例和进入帧，不用线程单槽覆盖外层。原生 RtlWow64Get/Set 的实际失败在发现处沿 common 唯一故障通道记录并终止。

```c
typedef struct native_wow64_state {
    uint32_t data[179];
} native_wow64_state_t;
```

每次原生交接仍由当前真实 C 执行帧持有续行。AMD64 薄入口先捕获本帧 HOST AMD64 现场，再安装 GUEST。原生 NX VEH 认领后，把实际 CPU 和 TEB32/TEB64 字段写入本次输入，只重定向至原生 landing，保持 SP 并清 TF。Windows 恢复至 landing 后，由 VEH 外的 landing 安装 HOST 环境并立即调用原生 NtContinue 恢复本次 HOST AMD64 现场，薄入口再沿原调用帧返回 PE32。恢复范围包括 WoW64 转换所需的原生寄存器，不只改变 CS。

`native_probe_t` 的完整定义和访问边界见 [runtime 访存](memory.md#真实地址访存模型)；`native_fields32_t` / `runtime_fields_t` 的完整定义见 [runtime 线程状态](runtime.md#线程状态与交接接口)。以下定义原生 TEB 视图、首次 NX 输入、交接帧与进程期配置。

```c
typedef struct native_fields64 {
    uint64_t stack_base, stack_limit, deallocation;
    uint32_t guaranteed_stack_bytes, last_error;
    int32_t last_status;
} native_fields64_t;
typedef struct runtime_first_input {
    _Alignas(8) uint64_t input;
    uint64_t host_stack_base;
    uint64_t host_allocation;
    uint64_t host_native_allocation;
} runtime_first_input_t;
typedef struct runtime_native_frame {
    uint64_t host_context; /* AMD64 CONTEXT; its RSP is the call32 HOST stack. */
    uint64_t host_wow64[4]; /* R12..R15 at native entry, before the C prolog. */
    uint64_t guest_storage;
    uint64_t exception;    /* runtime_memory_exception_t input, or zero. */
    uint64_t probe;        /* native_probe_t during one private actual access. */
    uint64_t cpu_output;   /* runtime_cpu_state_t, written by native NX. */
    uint64_t host_env32, sample_env32, sample_env64;
    native_fields64_t host_env64;
    uint64_t call_scope, log_file; /* 本次真实 HOST 帧/线程借出的日志范围与句柄。 */
    uint32_t log_tid;
    uint64_t guest32; /* 本次x86整数辅助操作借出的CONTEXT32；返回后失效。 */
    uint64_t common_frame; /* 借用同一次 common_native_call64 的唯一桥保存区。 */
    uint64_t guest_wow64; /* 真实GUEST CPU交接借用实例内Windows保存值；整数helper为0。 */
    uint64_t host_wow64_context; /* 借用本次C64帧的HOST Windows保存值。 */
    uint64_t guest_conversion; /* 借用GUEST离开时保存的物理R12–R15。 */
} runtime_native_frame_t;
typedef struct runtime_native_config {
    uint64_t tls_index_address; /* Windows-owned PE32 module static TLS index. */
    uint32_t frame_pointer_offset; /* uint64_t frame address within the TLS block. */
    uint32_t compatibility_cs;
    uint64_t capture_context;
    uint64_t locate_xstate, get_xstate_mask;
    uint64_t initialize_context, locate_legacy, set_xstate_mask, xstate_mask;
    uint32_t context_flags;
    uint64_t add_veh, remove_veh, acquire_srw, release_srw;
    uint64_t chkstk;
    uint64_t c_specific_handler;
    uint32_t input_offset, cpu_offset, sample32_offset, sample64_offset, first_offset;
    uint32_t sample64_target_offset; /* TLS内uint64_t字段：借用当前实例sample64地址。 */
    uint32_t compatibility_ss, compatibility_fs;
    uint64_t create_user_stack, set_wow64_context, get_dll_handle, get_procedure;
    uint64_t first_entry32, fault_file;
    uint64_t copy_context; /* 原生 RtlCopyContext，NTSTATUS 返回值由实际调用方消费。 */
    uint32_t context_size; /* 最大安装/Get/Set组的系统布局容量；本次调用方提供存储。 */
    uint64_t unicode_to_multibyte, multibyte_to_unicode; /* 固定画像 ACP 转换的原生 Rtl 入口。 */
    uint64_t query_performance_counter; /* 原生 RtlQueryPerformanceCounter，时间视图的真实读数来源。 */
    uint64_t lookup_function, virtual_unwind, unwind_ex; /* 真实RtlLookupFunctionEntry/RtlVirtualUnwind/RtlUnwindEx。 */
    uint64_t get_wow64_context; /* 原生RtlWow64GetThreadContext入口。 */
    uint32_t first_wow64_offset; /* 静态TLS首次GUEST Windows保存值。 */
    uint32_t first_conversion_offset; /* 静态TLS首次GUEST物理转换字段。 */
} runtime_native_config_t;
```

关闭入口的跨位数入场结构及生命周期见 [runtime 实例关闭](runtime.md#实例关闭)。

`runtime_native_frame_t` 的地址槽借用本次交接所需的存储。`host_context` 指向真实 C64 帧持有的 HOST CONTEXT；普通交接的 `guest_storage` 指向调用方按系统所需大小提供的原始存储，`exception` 为零或指向本次 `runtime_memory_exception_t`，`cpu_output` 指向本次 `runtime_cpu_state_t`。三项环境地址分别指向本帧的 HOST32 环境和所属实例的 sample/sample64。进程期配置中的系统入口地址则在初始化后持续有效，不属于这些临时指针。

probe 非零时，只借用本次 `native_probe_t`，在真实 C64 帧内建立基础 CONTEXT，不取得 guest_storage、cpu_output 或日志范围；helper 入口与精确异常指令身份分开持有，CAS 的寄存器准备不改变故障归属。帧由真实交接调用持有，Windows 返回该 HOST 续行后失效。

guest32 非零时，只借用本次 x86 辅助操作的 CONTEXT32，在 C64 帧内将 CONTROL、INTEGER、SEGMENTS 映射为基础 AMD64 CONTEXT，不取得扩展布局、不安装 FP/XSTATE、不改写 Uc。x86 NX、公开返回和探测完成均先采集实际 TEB64，再通过本次 native_frame 恢复 C64 HOST 续行。首次 x86 NX 沿相同的首次原生 landing 建立 HOST32/HOST64 执行栈和系统 CPU 根。

Windows 在 HOST 或 GUEST 内部完成 WoW64 转换。后端只在两端切换时保存退出现场、恢复对应进入现场，不重演内部转换。GUEST32 离开时的物理 R12–R15 保存在实例 `guest_conversion[4]`，与同次 `sample64` 栈字段配对；进入 GUEST32 时，NT 安装 CONTEXT 使用这组 GUEST 保存值，再合入 GUEST R0–R11、控制、段及既定向量组，不能混入 HOST 帧。Uc 逻辑 R12–R15 仍由其 CPU 保存，不从内部转换字段回写；CS64 安装完整导出 GUEST CPU。首次 CS32 NX 在建立后端 HOST 根前保存退出字段并转交实例，公开 Uc 初态从当前实际 Windows 承载现场取得。之后只在实际 CS32 离开边界更新物理字段，CS64 逻辑 GPR 不覆盖它。目标 ESP 只覆盖 TEB32 栈视图，TEB64 读取对应 GUEST 保存区；AMD64 目标仍按 RSP 准备 TEB64 栈视图。HOST 续行和 call32 只读取同次 HOST 进入帧；不建立新的转换根、线程上下文或返回协议。

两端借用同一原生栈 reservation 时，Windows 栈增长的实际结果属于同一个资源。compatibility 退出后只按即时 `sample64.deallocation` 与 HOST 桥保存区的 reservation 身份决定是否同步这份实际四字段；资源不同则各自保存。该分流不比较字段是否发生修改，不查询、预检或回滚。首次真实子线程的原 Windows 栈生命周期仍交 Windows，后端只回收自己取得的 HOST 栈，不互换 `DeallocationStack`。[Microsoft 线程栈契约](https://learn.microsoft.com/en-us/windows/win32/procthread/thread-stack-size)明确正常线程退出释放系统栈；Wine 12.0-rc2 固定提交的 [virtual_free_thread_data](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/virtual.c)分别消费 TEB64/TEB32 的 DeallocationStack。后端的自有栈释放仍由 runtime 在线程终止后执行。

sample_env32/64 直接读写实例保存区，不经 TLS 搬运；TLS sample32_offset/sample64_offset 仅服务尚无实例的首次 NX。sample64_target_offset 定位当前 resume 实例保存区的借用地址，兼容模式 NX 的原生 VEH 用它采集实际 TEB64；嵌套只恢复外层地址，不复制字段。原生现场安装、异常投递及 NX 页面查询直接使用 common 持有的私有 AMD64 NT 入口，不在配置中保存另一份入口。系统布局、栈查询及安装调用的实际失败在原生发现处记录并终止；安装调用若实际返回，先恢复 HOST32/64 环境，再写唯一故障通道，不向 C32 交付失败状态。

初始化先建立 common 私有 NT 入口和唯一故障文件，再登记原生展开表并调用 `context_native_configure`。配置函数先复制包含故障句柄的配置、接通原生栈探测与异常处理入口，再取得 WoW64 模块和导出；实际 Ldr 调用失败时在 C64 发现处记录操作名、模块或导出名及 NTSTATUS，并终止，不向 C32 回传失败。

`call_scope`、`log_file` 和 `log_tid` 由 PE32 交接调用从本次真实 HOST 帧及其所属线程记录写入，原生干预日志只借用至该帧结束，不取得句柄所有权或另建日志记录。`call_scope` 指向同一 dispatch 范围；报告时读取该范围当前 pending 根，不能跨回调缓存其中字段地址。转换及性能计数器入口由原生初始化定位一次写入配置，之后只读；时间与画像消费者不另存第二份地址。

```c
/* Win64 ABI；初始化写入进程期配置，之后只读；无guest执行。实际失败在本ABI记录并终止。 */
void context_native_configure(const runtime_native_config_t *config);
/* HOST32公开实例初态；调用方拥有两项GUEST保存区。
 * 原生窄叶在C序言前采物理R12–R15，再读取Windows保存值；实际失败在发现处终止。 */
void context_native_wow64_initialize(native_wow64_state_t *state,
    uint64_t conversion[4]);
/* Win64 ABI；实际承载线程、无锁/分配；只定位本模块静态TLS中的本次帧。 */
runtime_native_frame_t *context_native_current_frame(void);
/* Win64 ABI；借用唯一初始化配置，只读，生命周期与后端模块相同。 */
const runtime_native_config_t *context_native_configuration(void);
/* Win64 ABI；调用方提供配置中context_size字节；成功定义context，失败返回原NTSTATUS。
 * 返回现场包含安装/Get/Set所需组；实际安装前由安装方收窄ContextFlags。 */
uint32_t context_native_context_init(void *storage, struct _CONTEXT **context);
/* Win64 ABI；仅转换调用方借用的CPU/系统布局，不访问Uc、不安装硬件调试寄存器。
 * export填写受支持组；import按源有效组合入，未包含的组保留调用方原值。 */
void context_state_export(const runtime_cpu_state_t *cpu, struct _CONTEXT *context) UC_ABI(context_state_export);
/* 同一FP/XSTATE及字段映射，compatibility NT转接只合入R0–R11；
 * context的R12–R15已由本次HOST ABI进入帧定义，不读取CPU隐藏槽。 */
void context_state_export_compatibility(const runtime_cpu_state_t *cpu,
    struct _CONTEXT *context) UC_ABI(context_state_export_compatibility);
void context_state_import(runtime_cpu_state_t *cpu, const struct _CONTEXT *context) UC_ABI(context_state_import);
/* Win64 ABI；在真实原生handler帧中同步调用C32，使用本次HOST栈和环境，
 * 完成后返回原生调用方；参数按cdecl32排列，不保存跨调用记录。 */
uint64_t context_native_call32(uint32_t function, const void *arguments, uint32_t stack_bytes);
/* Win64 ABI；只有Windows恢复本HOST帧后才沿原调用返回。
 * 实际内部失败在本ABI发现处经common固定通道记录并终止，不交付跨ABI错误状态。 */
void context_native_execute(runtime_native_frame_t *frame);
/* Win64 ABI；本次GUEST公开完成栈、无锁/非VEH。context为入口早采的基础AMD64现场，
 * state借用本次64字节对齐的832字节标准硬件保存区：legacy[0,512)、header[512,576)、
 * AVX[576,832)。启用AVX时先XSAVE64，再FXSAVE64；header预先清零。
 * 直接合入本次cpu_output并采集即时TEB，随后沿既有landing恢复同次HOST，不返回GUEST。 */
__declspec(noreturn) void context_native_public_return(struct _CONTEXT *context,
    const BYTE *state);
/* Win64 ABI，原线程 GUEST 栈。只在实例关闭或新 RUN 放弃旧调用的真实收尾期间借用实例的入场数据，
 * 在局部基础 CONTEXT 中求取目标并发起 RtlUnwindEx，不请求扩展/浮点布局。
 * 返回槽读取及虚拟展开的实际异常交 GUEST 系统分派；continuation 为同位数完成落点。 */
__declspec(noreturn) void context_native_close_unwind(const runtime_native_entry_t *entry, void *continuation);
/* Win64 ABI；Windows 完成展开后向 HOST 交付完成 PC，沿现有 native landing 恢复 HOST。
 * 不回到guest代码，不建立回调取消或待清理请求。 */
__declspec(noreturn) void context_native_close_complete(void);
```

TLS 定位使用 Windows loader 为 PE32 模块持有的静态索引与模块内字段偏移。runtime 在本次交接期间把实际帧地址写入相应 TLS 字段，结束后恢复外层帧地址。原生 VEH 通过 region 拥有的 `region_lookup` 按值取得归属，读者登记、唯一发布根及表布局只由 region 实现；runtime 不持有根地址或读者计数地址。VEH 中无分配、无项目锁；只消费实际 NX 归属及页面状态。

原生 CONTEXT 的存储容量按安装组与 FLOATING_POINT/DEBUG_REGISTERS 的并集，通过系统扩展布局接口取得。初始化者将容量写入进程期配置，后续线程 Get/Set 与安装调用只读该配置；临时 CONTEXT 由本次真实调用帧持有。

RtlCopyContext 只处理系统现场之间的请求组复制，Uc CPU 与 CONTEXT 的转换仍由上述字段映射承担。Get 保留调用方的 XSTATE 布局和请求范围，并补充复制顶层 MxCsr；Set 先从目标 Uc CPU 建立临时现场，再合入请求组并同步写回同一 Uc。为线程调试组保留存储容量，不表示 GUEST 安装会请求该组。

原生适配按当前 CONTEXT 的 CS 区分 x86 与 AMD64，并以 TEB64 中偏移 `0x180c` 的有符号 `WowTebOffset` 定位 TEB32；不使用 TEB64 首字段或固定 `+8192` 关系。这里的偏移是当前后端使用的平台布局，不能推导其它平台的布局。WoW64 的异常传输职责见 [Microsoft 文档](https://learn.microsoft.com/en-us/windows/win32/winprog64/exception-handling-under-wow64)。

### PE32 内的原生代码承载

PE32 构建将自有原生 C 与汇编单独编译为 AMD64 COFF，再交给原 PE32 链接目标。构建转换只改变 COFF 容器的机器标记、外部 C 符号装饰、节名与对应重定位类型；机器指令和真实展开数据保持 AMD64 语义。原生代码通过 RIP 相对引用访问自身数据与入口，64 位系统入口地址由初始化交付，不在源文件中建立需要绝对 64 位重定位的静态指针。

`REL32` 与其带尾部字节数的变体映射为 I386 的 PC 相对重定位，尾部字节数合入原有加数；`ADDR32NB` 保持相对当前映像的 RVA，`ADDR32` 保持本 PE32 映像内的完整地址。构建转换不将 `ADDR64` 截断为 32 位。实际编译产物出现当前承载格式不能表达的重定位时，构建操作按未实现的重定位类型失败，不生成可被误用的对象。

AMD64 `.text` / `.xdata` / `.pdata` 分别并入 `.hgtext` / `.hgxda$M` / `.hgpda$M`。PE32 runtime 以 `.hgpda$A` 与 `.hgpda$Z` 的 DWORD 标记取得中间真实函数表，在执行任何原生入口前将其交给原生 `RtlAddFunctionTable`；基址为承载 PE32 模块的实际基址。

函数表与代码均随同一后端映像存活，不能只嵌入代码而丢掉展开数据。[Windows 函数表职责](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)。

原生 C 编译显式启用完整展开表，并关闭函数分节；每个对象中的代码与函数表保持编译器的地址顺序。MASM 的 `.text$mn` 同样归入 `.hgtext`，与按同一对象顺序连接的 `.hgpda$M` 对应。

`context_native_call32` 在当前真实原生 handler 帧内同步调用后端 C32 策略。参数由调用方按 cdecl32 排列；桥从当前 `runtime_native_frame_t.host_context` 取得实际 HOST32 栈顶、BP 与返回 CS，从该帧真实 ABI 入口保存的 `host_wow64` 取得 Windows 转换所需的原生非易失寄存器。

在 HOST32 栈顶下方放置本次控制槽与参数，使用本次 HOST32 环境及 `common_frame.native_stack` 对应的真实 HOST64 转换工作栈视图调用 C32，随后回到原64位帧。`host_env64` 的四个栈字段只用于恢复低地址 HOST32 栈上的 C64 helper，不能作为 call32 的 HOST64 工作栈视图。call32 的 TEB64 四字段安装、返回采集和 GUEST 栈视图恢复紧邻汇编中的 SP/模式转换完成；返回时无条件更新同一个 common 桥保存区。C wrapper 保存/恢复本次 GUEST 字段，采集 HOST32 和 HOST 错误值，不用 call32 的栈字段覆盖 helper 保存区。目标和参数只借用本次调用，返回值为 EDX:EAX 合成的64位整数。桥保留 Win64 ABI 所要求的非易失寄存器及浮点控制，不保存跨调用记录。

两种真实 ABI 的 VEH 登记与链首维护由 context_veh.c 共用算法，各自持有对应 Windows 链的句柄和叶锁。guest 调用 RtlAddVectoredExceptionHandler 成功且 First 非零时，在本次 ABI 内调用 void runtime_veh_rehead(void)，以真实 Add / Remove 更新所属系统链，不建立 guest 链。

该调用在当前帧、非 VEH、无项目锁的调用点进入，内部只取得对应叶锁；实际 Add / Remove 失败先释放叶锁，再经 common_failure_fatal 记录一次并终止，不读取接口未定义的 LastError。原 guest 注册失败或 First 为零时直接返回原结果。

顺序与失败判据依据 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler) 和 [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler)。

完整句柄身份由 common 的唯一原生私有 `NtCompareObjects` 存根判定，不先截为承载进程的 HANDLE。HOST 的 `bool common_same_object64(uint64_t first, uint64_t second)` 保留原 HOST 内调用及叶锁使用契约；AMD64 handler 使用同一个 `common_same_object64` 基本接口的本 ABI 编译版本，在原帧访问 `g_native_nt.compare_objects`，不经过 C32 或另存入口。

依赖 C32 所有者的固定布局临时数据只借用实际调用帧；`common_copy_to_guest_required(gaddr_t, const void *, size_t)` 写回必要临时输出，实际失败经 memory_copy 终止，不用于替代普通 API 参数访问。

`native_probe_t` 由本次 GUEST 辅助访问的调用栈持有。Windows 的实际异常写入 exception，精确访问完成入口写入 result，instruction 标识 VEH 可以认领的访问指令。CPU 故障记录仍由原生产处的事实转换，不借用可执行槽。host_wow64 保存 C 序言前的 HOST R12–R15，只供同步 call32 的 HOST 进入使用；实际 HOST 续行由 host_context 持有。GUEST 字段由其退出边界保存到 guest_conversion，与 sample64 一起由下一次进入读取。

PE32 首次 x86 或 AMD64 NX 将 CPU、两个 TEB 视图和 runtime_first_input_t 写入同一模块静态 TLS。在 VEH 外分别取得 HOST32/HOST64 栈，再通过真实 RtlWow64SetThreadContext 和 BTCpuSimulate 建立 HOST32 根。异常过滤 scope 调用系统 Wow64PassExceptionToGuest，随后由 Windows 执行真实展开。C32 线程根接手两份栈资源，待真实线程终止后释放。首次交接两端直接使用同一 `runtime_first_input_t`，不按另一种结构布局解释。`input` 借用本次静态 NX 输入；`host_stack_base` 供首次 HOST32 入口设置 SP；两个 allocation 在根入口转交线程记录，只用于真实线程结束后的释放。HOST64 的安装视图留在首次 landing 的局部帧中。PE64 首次 NX 使用同一交接类型，只取得本ABI的HOST栈。系统返回的 INITIAL_TEB 仅在 landing 本次取得栈和安装 TEB 时消费，根入口不保存已消费的栈界限。资源取得实际失败时，借用 trace 唯一预开故障句柄写入一次诊断，再由系统终止，不创建第二通道。

PE32 的 common_native_call64 是 HOST 内部调用。在目标 AMD64 C 序言执行前，薄入口使用当前 TEB32 的 StackBase、StackLimit、DeallocationStack、GuaranteedStackBytes，临时设置 TEB64 对应字段，使本次低地址 HOST 栈能够供 Windows 进行真实 64 位搜索和探栈。

目标返回后，薄入口将临时视图的实际更新写回 TEB32，再从调用方提供的 `common_native_call_frame_t.native_stack` 读取最新 HOST64 四字段。其唯一存储、公开布局及所有权见 [common 桥保存区](common.md#完整-guest-地址与原生-nt-辅助调用)。该入口不另存错误字段或 guest 环境；Windows 转换寄存器只服务 HOST ABI 返回。GUEST64 安装仍由 runtime 的实际原生帧完成。

PE32 公开返回边界直接进入自有模块，不经过 NX。唯一地址先保存 A 寄存器和 flags，再按实际模式进入对应采集桩。C64 路径在任何 C helper/API 前保存实际 GPR 和受支持 FP/XSTATE，直接交 `context_native_public_return` 消费。共享入口及 C64 采集桩的真实栈变化纳入已登记原生函数表；该正常返回入口不扩大原有 x86 SEH 终结边界。

C32 的可见现场由 `CONTEXT32` 和入口 FPU 捕获持有；隐藏组必须在任何 C helper/API 前由 `context_native_hidden` 原生叶入口读取，写入本次采集栈上的 320 字节 `runtime_hidden_state_t`。`context_public_return` 先导入可见现场，再将前4项 GPR 和隐藏 XMM/YMM 合入唯一 CPU 输入，后4项 GPR 只写所属实例的 GUEST 物理转换字段。Uc 逻辑 R12–R15 保留已有输入，首次接入没有旧 Uc 时由真实进入现场初始化。叶入口不调用系统函数、不改变 TEB 或原生扩展寄存器；其参数结构只在该次汇编调用期间借用目标缓冲：

```c
typedef struct native_hidden_output {
    uint32_t gpr, xmm, ymmh; /* HOST32 输出指针：8个uint64、8个16字节、8个16字节。 */
    uint32_t avx;           /* 系统启用的 XSTATE mask，消费 AVX 位。 */
    uint16_t cs64, cs32;    /* 真实用户代码 selector。 */
} native_hidden_output_t;
void context_native_hidden(const native_hidden_output_t *output); /* cdecl32 */
```
