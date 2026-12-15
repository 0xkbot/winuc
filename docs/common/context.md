# CONTEXT 布局、现场安装与执行栈

[common 目录](README.md) · [设计入口](../README.md)

## CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc CPU 是公开寄存器、hook 修改、线程 Get/Set 及实际执行的唯一权威来源。Windows CONTEXT 只用于交接格式、每层 HOST 续行，以及线程 handler 调用栈上的临时转换。NX 输入由 Windows 本次真实现场转换为固定 CPU 传输格式，保存在模块静态 TLS 的 `runtime_nx_input_t.cpu` 中。它不是由私有堆分配的 `runtime_thread_t` 线程资源记录。线程 Set 在本次 handler 内将请求组写入目标虚拟 CPU，不保留已发布副本或待应用状态；具体时序见[线程控制](../handlers/thread.md#控制流操作时序)。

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

FXSAVE 与 FNSAVE 的表示转换继续由后端完成：x87 完整 tag 与压缩 tag、80 位寄存器、控制/状态及 FIP/FDP 的形状不同，系统布局复制不能替代这些 CPU 语义转换。x86 同时出现 FLOATING_POINT 与 EXTENDED_REGISTERS 时，真实 x87/SSE 状态以 FXSAVE 表示为权威；单独 Set 浮点组时，后端按[线程控制](../handlers/thread.md#控制流操作时序)转换，保留未请求的 SSE/AVX 状态。两种位数的 XSTATE 交接均不改变 Unicorn 的指令支持范围。

x64 顶层 `CONTEXT.MxCsr` 同样属于 FLOATING_POINT 组的实际内容，不能只复制 `FltSave.MxCsr`。在现场转换和线程 Get/Set 的 guest 实际访存边界，若系统 `CopyContext` 成功，且请求和源均包含该组，后端还须从同一权威源复制顶层 `MxCsr`。未选择浮点组时保留目标值，不增加状态或平台分支。

本机 Wine 11 `/opt/wine-stable/lib/wine/x86_64-windows/kernelbase.dll!CopyContext`（RVA `0x12db0`，转 `ntdll.dll!RtlCopyContext` RVA `0x1cfc0`）的行为如下：源中的两个字段均为 `0x1d84`，复制 FLOATING_POINT 或完整安装组后，调用返回成功，但只有目标 `FltSave.MxCsr` 改为 `0x1d84`，顶层字段仍为旧值 `0x1f80`。

不经复制而直接调用 `NtRaiseException` 时，实际 VEH 取得的两个字段均为输入值 `0x1d84`。这一观察说明，系统布局复制之外仍须复制该公开结构字段，不能把复制时丢失字段误判为投递原语的限制。

### 现场安装与续行原语

`NtContinue(context, FALSE)` 在本线程安装指定现场；`NtRaiseException(record, context, TRUE)` 以指定现场进行首次机会分派。真实 API、callback 和正式异常投递的 GUEST 输入使用实际 HOST 调用帧上的系统扩展布局，HOST 续行使用基础 CONTEXT。现场所有权与接口见 [runtime](../runtime/execution.md#现场存储)，异常记录有效期见[异常投递](../exception.md#仿真指令故障向-windows-投递)。

页面访问权限探测、整数值读写及原子比较交换（CAS）的辅助指令只借用本次 Uc 的 SP、EFLAGS 和实际执行 ABI，以基础 CONTEXT 安装 CONTROL、INTEGER、SEGMENTS 所需字段及本次操作数，不建立扩展布局或导出、安装 guest FP/XSTATE。辅助异常只返回真实异常事实与整数结果，完成边界采集即时 TEB 后恢复 HOST；不把辅助 CPU 导回 Uc。

未被用户 hook 消费的故障，由正式投递路径重新读取完整 guest CPU。辅助安装、真实 guest 安装和 HOST ABI 续行的范围各由其实际消费者决定；探测的 TF、线性地址和系统段要求归 [runtime 的真实地址访存模型](../runtime/memory.md#真实地址访存模型)。

HOST 续行使用本层调用帧中的基础 `CONTEXT`，按 C ABI 的续行需求捕获寄存器、栈和浮点环境，不建立扩展布局，也不采集 AVX。基础捕获接口可能同时写入其它基础字段，这不扩大 HOST 的保存义务。系统 `RtlCaptureContext` 保存基础现场，薄入口修正 PC/SP、x86 BP 及恢复时的返回值。x86 只补充系统 Capture 未保存的 x87 控制字与 MXCSR，将它们写入基础 CONTEXT 的 ExtendedRegisters。其余易失浮点组使用该调用帧经清零构造的空 x87 / 易失寄存器表示，不再采集整份硬件 FXSAVE。

x64 的易失组、YMM 上半部及 MXCSR 状态位不属于 HOST 跨调用保存义务，依据为 [x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention#callercallee-saved-registers)；x86 非易失通用寄存器的要求见[参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。guest CPU 的完整 FP/XSTATE 安装与导入保持原契约，不能将 HOST 保存范围的收窄应用于 guest。

Wine 11.0 PE32 `ntdll.dll!RtlCaptureContext` 的模块实现按 EBP 帧取得 PC/SP，不保存 FP；同版本 x64 实现执行 FXSAVE。因此 x86 薄 ABI 入口补充 x87 控制字与 MXCSR，HOST 不使用完整 XSTATE。公开原生返回的完整现场采集归 [runtime](../runtime/execution.md#终结帧与返回边界)。

安装前，后端先写入目标 TEB 字段，随后立即在来源 SP 上调用安装现场的 NT stub，直接使用本次目标 CONTEXT。这构成一段明确的“目标 TEB / 来源 SP”短窗口：窗口内只执行完成该 NT 调用所需的 ABI 指令及系统 stub，不运行 Unicorn、guest 或其它辅助 API。

安装 GUEST 现场和 NX 恢复 HOST 时均遵守此限制；NT 调用若实际返回，则沿现有最小致命路径处理。窗口之外，真实 TEB 与活动栈对应。样本栈的覆盖规则和 CFG 前提见 [runtime 栈视图](../runtime/execution.md#栈视图)及[平台约束](../exception.md#平台约束)。

Wine 的 FP 现场处理见 [Wine 11 新 WoW64 现场修复](../exception.md#wine-11-新-wow64-现场修复)。

原生 NX landing 恢复 HOST 和首次原生 landing 安装新 HOST 栈时，来源 TEB32/TEB64 字段由本次真实 C64 帧的局部存储持有。切换目标字段前先读取当前来源视图；NtContinue 若实际返回，先以直接字段写回恢复两种来源视图，再运行原生故障行构造与终止。来源副本仅用于该次失败返回，不发布、不修改目标续行字段；正常安装仍由 Windows 直接恢复目标现场。

### 后端执行栈

后端新建的执行栈使用当前系统模块导出的 `RtlCreateUserStack` / `RtlFreeUserStack` 配对分配和释放。这两个调用直接放在取得与释放资源的位置，不增加资源转发层；所有者与真实入口的生命周期见 [runtime](../runtime/execution.md#现场存储)。初始化取系统返回的 `INITIAL_TEB.StackBase`、`StackLimit`、`StackAllocationBase`，其中最后一项安装到 TEB.DeallocationStack。

Windows 维护实际栈增长与 StackLimit。runtime 切出时保存其即时值，切入时恢复，不用创建时的快照覆盖已增长的现场。普通代码页及 guest 自行请求的 VirtualAlloc 不属于此替换范围。

本机实际模块的导出观察如下。Windows 模块版本为 `10.0.22621.6060`，Wine 模块版本为 `11.0`；RVA 均相对各自的映像基址：

| 模块 | RtlCreateUserStack | RtlFreeUserStack |
|---|---|---|
| Windows `SysWOW64/ntdll.dll` | `0x76570` | `0xb55b0` |
| Windows `System32/ntdll.dll` | `0x827c0` | `0x87b40` |
| Wine `/opt/wine-stable/lib/wine/i386-windows/ntdll.dll` | `0x1deb0` | `0x24860` |
| Wine `/opt/wine-stable/lib/wine/x86_64-windows/ntdll.dll` | `0x200a0` | `0x26620` |

本项依据仅涉及实际导出及栈建立、释放的职责，不据此宣称 Wine 11 会减少提交量或自动按需增长。执行期间的样本 guard、栈增长及 TEB 交接仍按[异常交接](../exception.md#栈增长与栈溢出)执行。

后端不采用 Fiber：[Microsoft Fibers](https://learn.microsoft.com/en-us/windows/win32/procthread/fibers) 定义 FLS 随 Fiber 切换；本机 Wine 11 PE32 `kernelbase.dll!SwitchToFiber`（`/opt/wine-stable/lib/wine/i386-windows/kernelbase.dll`，RVA `0x636c0`）还会切换 `ActivationContextStackPointer`。这种切换不能替代本项目共用 TLS/FLS 与激活上下文的边界。
