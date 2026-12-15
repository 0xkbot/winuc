# syscall

本文定义系统调用门、服务号表、门帧适配与返回桩的内部契约。在接管实例上，未由 hook 处理的 SYSCALL / SYSENTER（集成补丁 `seg_helper.c`）与 x86 `int 2eh`（`runtime_cpu_exception`）都会使内层完全退出。公开实例与内部线程根均使用 `RUNTIME_EXIT_SYSCALL`，续行 PC 指向下一条指令。原生 APC 和异常沿 Windows 分派及门帧展开，返回 guest 的原调用帧。

跨模块声明位于 syscall.h，包括 `syscall_init`、`syscall_adapt` 与门返回桩入口。门种类枚举位于 runtime.h，供集成补丁使用；门返回桩实现在 context_x64.asm / context_x86.asm 中。服务号表的类型、表指针与计数均为 syscall.c 的私有定义。

续行字段 `runtime_instance_t.syscall_continuation` 由系统调用退出点写入，供门分派与诊断读取，见 [runtime 实例状态](runtime.md#实例状态)。

门布局由 ABI 定义：x64 门帧使用固定大小的参数区，x86 门帧按门形式排列，具体布局见下文。服务号与 NT 入口的对应关系取自[服务号表](#服务号表)。平台既有的系统调用指令与门（如 x86 `int 2eh`）进入本路径；其余 `int n` 按[断点与单步](exception.md#断点与单步)投递异常。SDK 签名仅用于[参数日志](trace.md)，不驱动执行封送。

若该实例注册了 SYSCALL / SYSENTER 类 `UC_HOOK_INSN`，则按原语义由 hook 处理，不进入本路径，见[事件处理](runtime.md#事件处理)。

本模块门帧与门返回桩承担实际 syscall ABI 适配，HOST 续行统一由 [runtime](runtime.md#转移入口) 的系统 CONTEXT 恢复。

Wine 11.0 的 AMD64 ntdll 存根还包含经 `call [0x7ffe1000]` 进入 `__wine_syscall_dispatcher` 的路径，其输入与返回依赖 Wine 的实际 `syscall_frame`，见 [Wine 11.0 原生分派实现](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/unix/signal_x86_64.c)。当前门适配未覆盖该间接 CALL；普通系统模块页因 guest 改权而登记为 guest、随后由 UC 仿真该存根时，不能将此路径视为已支持的 SYSCALL 门。普通原生 API 交接仍沿 Wine 自身的调用帧执行。

## 门种类

进入点按实际指令写入本次门种类，`runtime_execute` 将它原样交给 `call_prepare_syscall`。参数来源与门帧形式由该门种类决定。

```c
/* runtime.h。emu 退出点（seg_helper 的 helper_syscall / helper_sysenter、runtime_cpu_exception 的 int 2eh）写入
 * runtime_instance_t.syscall_gate，与 exit / syscall_continuation 同时有效；runtime_execute 读后交 call_prepare_syscall。闭集。 */
typedef enum runtime_syscall_gate {
    RUNTIME_GATE_SYSCALL,  /* x64 SYSCALL：服务号 EAX，参数 R10 / RDX / R8 / R9 与原 SP+0x28 起的栈参数 */
    RUNTIME_GATE_SYSENTER, /* x86 SYSENTER：服务号 EAX，参数自 EDX+8（KiFastSystemCall 约定：[EDX] 为存根返回地址、[EDX+4] 为调用方返回地址） */
    RUNTIME_GATE_INT2E,    /* x86 int 2eh：服务号 EAX，参数自 EDX */
} runtime_syscall_gate_t;
/* seg_helper 调用：写 RUNTIME_EXIT_SYSCALL、续行 PC 与门种类。退出发生在 Unicorn 改写 RCX / R11 之前。 */
void runtime_syscall_exit(uc_engine *uc, uint64_t next_pc, runtime_syscall_gate_t gate);
```

门由本次实际 guest ABI 解释：64 位执行使用 SYSCALL，32 位执行使用 SYSENTER 与 `int 2eh`。WoW64 接管实例的服务号表分别来自本进程的两种 ntdll；各表的服务号、目标和门返回入口只用于所属 ABI，后端编译位数不参与选择。

```mermaid
flowchart LR
    decoded[guest 系统调用指令 / x86 门] --> stop[当前层内层执行完全退出]
    stop --> frame[guest 栈建立本次门帧，保存原 SP / PC / flags]
    frame --> lookup{所属 ABI 的服务号表收录本次服务号？}
    lookup -->|是| adapt[按真实 NT 入口与门布局适配本次交接输入和临时帧]
    adapt --> dispatch[统一分派具体 NT 入口，并按适配后输入打印参数]
    dispatch --> hook[context_enter_guest 安装适配后现场<br/>进入 GUEST 的具体 NT HOOK / 原目标]
    hook --> result[按准确原型完成原调用、重定向或模拟]
    result --> continuation[门返回桩恢复原 SP / PC 及 ABI 寄存器]
    lookup -->|否| invalid[context_enter_guest 安装门返回桩现场<br/>返回值为 STATUS_INVALID_SYSTEM_SERVICE]
    invalid --> continuation
    continuation --> nx[guest NX；landing 恢复 host_env 后 NtContinue 本层 host_context]
```

原 SP、续行 PC 和入口 flags 只保存在本次门帧中，普通 [API 绑定](api.md)不保存这些字段。`call_prepare_syscall` 先保存这些原值，再按门布局适配本次交接输入和临时帧；普通 API 则保留原调用帧。

x64 先将 R10 中的首参数适配至 RCX，再按 NT 函数 ABI 选择具体入口并解码参数日志。调用完成时，门返回桩恢复 RCX=续行地址、R11=入口 flags。x86 按实际门形式适配和恢复。签名只读取适配后的调用输入，不参与门帧构造。

**门返回桩**由后端映像中的汇编实现。WoW64 后端同时携带两种位数的返回桩，按实际执行架构选择。guest 栈只保存本次门帧数据及返回地址，不在栈上合成桩代码。

门返回桩读取本次门帧，恢复 syscall 门的原 SP、续行 PC 和 ABI 寄存器；恢复续行后，门帧内容失效。返回桩在 GUEST 域使用样本栈。完成后，受管取指产生实际 NX，触发 env 恢复 `host_env`，再通过 `NtContinue(host_context)` 回到原 HOST 调用帧。门返回桩不保存 HOST 现场，也不承担 HOST/GUEST 切栈。

x64 门返回桩以 `UWOP_ALLOC_SMALL/LARGE(K)` 加 `UWOP_PUSH_MACHFRAME(0)` 描述展开，使 NT HOOK 中的异常沿门帧到达 guest 调用方。依据为 Windows 11 26300 的原生展开行为与 [x64 展开码](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)。将进入门返回桩时的 SP 记为 S，门帧布局如下：

| 位置 | 内容 |
|---|---|
| S−8 | 返回地址，指向门返回桩；HOOK / NT 目标入口 SP 为 S−8 |
| S+0x00 … S+0x1F | 被调函数的 home 区 |
| S+0x20 … S+K−1 | 第 5 个起的栈参数，按固定数量（13 个）从原 SP+0x28 复制 |
| S+K+0x00 / +0x08 / +0x10 / +0x18 / +0x20 | machine frame：RIP=续行 PC（原 RCX，syscall 下一条指令）、CS=guest `SegCs`、RFLAGS=入口 flags（取 Unicorn 当前 EFLAGS，不含 RF）、RSP=原 SP、SS=guest `SegSs` |

K 的计算方式为：0x20 加上 8 乘以栈参数最大个数，再按 16 对齐。所有 x64 门帧使用同一个 K。门返回桩以 MASM `PROC FRAME` / `.ALLOCSTACK K` / `.PUSHFRAME` 声明。PE32 内嵌的 AMD64 展开信息随原生交接函数表一起登记，见 [runtime](runtime.md)。

K 取 `0x90`，依据为本机 `C:\Windows\SysWOW64\ntdll.dll`（Win11 26300）中，以 `mov eax, imm32` 开头的 510 个 `Nt*` 导出存根。这些存根的 `ret imm16`（x86 stdcall 参数字节数）最大为 `0x44`，即 17 个 4 字节参数，对应 `NtAccessCheckByTypeResultListAndAuditAlarmByHandle`、`NtCreateTokenEx`。x86 下，64 位按值参数占两个槽，因此 17 是 x64 参数个数的上界。这里使用 SysWOW64 存根的参数字节数推算 x64 参数个数，因为 x64 ntdll 存根不含参数字节数。

x64 前 4 个参数位于寄存器，栈参数最多 13 个，因此 0x20 + 8 × 13 = 0x88，按 16 对齐后为 0x90。从第 5 个参数起，门帧按固定的 13 个参数从原 SP+0x28 复制。

门返回桩代码为 `mov rcx,[rsp+K]` / `mov r11,[rsp+K+10h]` / `lea rsp,[rsp+K]` / `iretq`。其中，iretq 按 machine frame 的顺序原子恢复 RIP、RFLAGS 与 RSP。返回后，RAX 为 NTSTATUS、RCX 为续行地址、R11 为入口 flags。参数区不能复用 guest 调用方的参数区，否则 machine frame 会与它重叠。异常越过门帧时，只放弃 guest 栈上的门帧数据，没有后端状态需要清理。

x86 门帧以 F = 原 SP − 8 为门返回桩入口 SP：

| 位置 | 内容 |
|---|---|
| F−N−4 | 返回地址，指向门返回桩；HOOK / NT 目标入口 SP |
| F−N … F−1 | 自参数源（SYSENTER 为 EDX+8，`int 2eh` 为 EDX）复制的 N 字节 stdcall 参数，N 为表项 `stack_bytes` |
| F+0 | 入口 flags（取 Unicorn 当前 EFLAGS，不含 RF） |
| F+4 | 续行 PC |

NT 目标与同原型 HOOK 通过 `ret N` 恰好弹出 N 字节参数，返回后 ESP = F。门返回桩执行 `popfd` / `ret`，回到续行 PC 时，ESP 为原 SP，EAX 为 NTSTATUS。

x86 分派只遍历 FS:[0] 登记链，不按返回地址展开，因此门返回桩无需元数据。本机实验中，NT HOOK 内的 RaiseException 与访问违例均被 guest 调用方的 `__except` 捕获，前提是进入 GUEST 时 FS:[0] 已装入样本异常链。

未收录的服务号将安装 PC 设为门返回桩、SP 设为该桩入口布局，返回寄存器设为 `STATUS_INVALID_SYSTEM_SERVICE`（`0xC000001C`），经同一 GUEST 交接入口恢复门续行。

## 门帧与适配

```c
/* syscall.c。本承载线程、无项目锁；context 为本次交接现场（env 已由 Uc CPU 导出），gate / continuation 来自本次退出。
 * 以 EAX 查所属 ABI 的服务号表，按门种类在 guest 栈建立门帧（完整 guest 地址读取及直接写入，写入不改权，实际失败经memory_copy致命路径终止），
 * 并把 context 改为门调用帧：收录时 SP 为门调用帧入口、RCX 取 R10（x64），返回 NT 目标地址，PC 由调用方设置；
 * 未收录时 PC 为门返回桩、SP 为门返回桩入口、返回值寄存器为 STATUS_INVALID_SYSTEM_SERVICE，返回 0。 */
gaddr_t syscall_adapt(runtime_cpu_state_t *context, gaddr_t continuation, runtime_syscall_gate_t gate);
/* runtime 提供所属 ABI 的真实汇编返回桩地址；无锁、不切换执行域。 */
uint64_t context_syscall_return(bool code64);
```

## 服务号表

`call_prepare_syscall` 经 `syscall_adapt` 调用文件内的 `syscall_find`，不直接读取服务号表。

```c
/* syscall.c 私有；后端初始化第 8 步（见 common 的后端生命周期）从 ntdll 导出表建立，
 * 私有堆存储，进程期只读；syscall_adapt 经 syscall_find 二分查找，不加锁。 */
typedef struct syscall_entry {
    uint32_t number;   /* 存根中的服务号：x64 取 4C 8B D1 B8 之后的 imm32，WoW64 x86 取 B8 之后的完整 imm32 */
    gaddr_t target;    /* 该 Nt* 直接导出的地址；dispatch 以它作为原目标，经 api_match 选择 HOOK 并按其名称打印参数 */
    uint32_t stack_bytes; /* 仅 x86：存根 ret imm16 的参数字节数，门帧按它复制参数；x64 为 0（固定复制 13 个栈参数） */
} syscall_entry_t;
typedef struct syscall_table {
    const syscall_entry_t *entries; /* 按 number 升序；私有堆持有 */
    size_t count;
} syscall_table_t;
static syscall_table_t syscall_tables[2]; /* 下标 false 为 x86，true 为 AMD64 */
```

建表时，后端只读取当前进程已映射的对应架构 ntdll，遍历名称以 `Nt` 开头、但不以 `Ntdll` 开头的直接导出。服务号取自入口中的完整 imm32，表项按服务号值排序，并通过二分查找访问，不依赖服务号连续或 Windows 固定编号。当前实现识别下列存根形态：

| 位数 | 入口形态 | 提取 |
|---|---|---|
| x64 | `4C 8B D1 B8 imm32` | 服务号，后续门代码不参与建表 |
| x86 | `B8 imm32 / BA imm32 / FF D2 / ret` | 服务号与返回指令 |
| x86 | `B8 imm32 / 64 FF 15 C0 00 00 00 / ret` | 同上 |
| x86 | `B8 imm32 / E8 00000000 / 5A / 80 7A 14 4B / 75 0E / 64 FF 15 C0000000 / ret` | 同上 |

x86 的 `ret` 为 `C2 imm16` 或 `C3`，分别提取参数字节数或记 0；其余形态不登记。Windows 11 26300 System32 / SysWOW64 ntdll 的直接导出包含上述 x64 前缀、x86 `call edx` 形态及 NtQueryInformationProcess 的条件分支形态。Wine 11.0 x64 ntdll 使用上述 x64 前缀；新 WoW64 的 PE32 ntdll 中，其余 NT 服务存根使用 `call edx`，`NtQueryInformationProcess`（RVA `0xD1D4`）仍直接 `call fs:[0xC0]`，并以 `ret 0x14` 返回。该形态是当前 Wine 11 接口所需的识别分支；对应实现见 [Wine 11.0 signal_i386.c](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/signal_i386.c)。

win32u / win32k 服务不收录，统一按未收录服务号返回上述状态。该边界与原生扩展服务表请求有差异：Windows 11 26300 x64 原生服务号 0x7FFF 导致进程以 0xC000041D 终止，基本表内越界的 0x0FFF 返回 `STATUS_INVALID_SYSTEM_SERVICE`。导出目录读取实际失败沿[致命终止](common.md#致命终止)结束。
