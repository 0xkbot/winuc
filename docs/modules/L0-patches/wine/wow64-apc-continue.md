# wow64-apc-continue：WoW64 APC 的原生续行

本主题属 [Wine 补丁](wine.md)。x86 APC 回调执行期间，普通用户续行可能提交另一个 x86 `CONTEXT`，例如在回调内处理异常后恢复现场。补丁让该续行保留 Wine 已登记的 APC 帧，原 x86 APC 分派器随后仍能交付该次 APC 的原生续行。 [WoW64 APC 与嵌套执行](../../../windows/wow64.md#apc系统回调与嵌套执行) · [续行补丁](../../../../patches/wine/wow64-apc-continue/dlls/wow64/syscall.c.patch)

## 类型与接口

```c
/* dlls/wow64/syscall.c 的 Wine APC 帧，借用本次系统分派的两份现场。 */
struct user_apc_frame
{
    struct user_apc_frame *prev_frame;
    CONTEXT               *context;     /* 原生分派的续行现场。 */
    void                  *wow_context; /* x86 分派栈上的 CONTEXT 地址。 */
};

/* args 是 x86 系统调用实参区，依次提供用户 CONTEXT 和续行参数。 */
NTSTATUS WINAPI wow64_NtContinueEx( UINT *args );
```

续行参数槽沿原 Wine 入口解释。数值大于 `0xff` 时，读取 `KCONTINUE_ARGUMENT.ContinueFlags` 中的 `KCONTINUE_FLAG_TEST_ALERT`。其余取传统布尔 alert 标志。普通续行按该标志调用 `NtTestAlert`，最后交付输入现场的返回寄存器值。`wow64_NtContinue` 也进入 `wow64_NtContinueEx`。 [续行实现](../../../../patches/wine/wow64-apc-continue/dlls/wow64/syscall.c.patch)

## 状态与所有权

```mermaid
flowchart LR
    N["Wine 原生 APC 分派帧"] -->|借用原生 CONTEXT| A["Wow64ApcRoutine 的 user_apc_frame"]
    X["x86 KiUserApcDispatcher 的系统栈"] -->|借用 x86 CONTEXT 地址| A
    T["当前线程原生 TEB 的 WOW64_TLS_APCLIST 槽"] -->|链头| A
    A -->|prev_frame| P["先前的在途 APC 帧"]
    A -->|匹配时交付原生现场| C["原生 NtContinueEx"]
```

`Wow64ApcRoutine` 将自己的调用帧登记到当前 Wine 线程的 `WOW64_TLS_APCLIST`，并在 x86 分派栈建立 `CONTEXT`。该地址是查找本次 APC 的依据。两个现场沿系统 APC 帧存活，WinUc 的 Uc 仍持有该线程的 GUEST 逻辑 CPU。 [WinUc 与系统回调的交接](../../L2-runtime/context.md#nx-交接)

## 调用流程

```mermaid
flowchart TD
    ENTRY["wow64_NtContinueEx<br/>读取输入现场的返回值和 APC 链头"] --> CPU["pBTCpuSetContext 安装传入的 x86 CONTEXT"]
    CPU --> FIND{"从链头沿 prev_frame 比较 wow_context 地址"}
    FIND -->|命中| MATCH["链头移到匹配帧的 prev_frame<br/>NtContinueEx 使用匹配帧的原生 CONTEXT"]
    FIND -->|未命中| NORMAL["沿普通 x86 续行，保留现有 APC 链头"]
    NORMAL --> RETURN["按原 alert 参数处理 NtTestAlert<br/>交付输入现场的返回寄存器值"]
    MATCH --> WAIT["原生分派帧沿原调用链恢复"]
```

补丁将 TLS 链头写入放在命中分支内。回调中间的异常恢复可交付自己的 `CONTEXT`，原 APC 分派器随后仍可用系统栈中原来的地址完成匹配。匹配的原生 `NtContinueEx` 若实际返回，则沿原入口后续的 alert 和返回路径继续。普通用户 APC 中断可警报等待时，原系统等待帧可据此完成并返回 `WAIT_IO_COMPLETION`。 [补丁分支](../../../../patches/wine/wow64-apc-continue/dlls/wow64/syscall.c.patch) · [系统 APC 返回关系](../../../windows/wow64.md#apc系统回调与嵌套执行)
