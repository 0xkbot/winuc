# amd64-exception-flags：AMD64 软件异常分派

本主题属 [Wine 补丁](wine.md)。WinUc 将未被仿真 hook 消费的故障沿 GUEST 的实际 ABI 交给 `NtRaiseException`。在固定 Wine 的 AMD64 首次机会软件异常路径上，补丁使 `KiUserExceptionDispatcher` 的入口标志与硬件异常路径一致。异常处理器读取的故障 `CONTEXT` 仍保留原始 `EFlags`。 [WinUc 故障投递](../../L2-runtime/exception.md#仿真指令故障向-windows-投递) · [NTDLL 补丁](../../../../patches/wine/amd64-exception-flags/dlls/ntdll/unix/signal_x86_64.c.patch)

## 类型与接口

```c
/* dlls/ntdll/unix/signal_x86_64.c。data 定位当前线程的系统调用帧。
 * rec 和 context 借用至异常栈准备完成。返回 NtSetContextThread 的状态。 */
NTSTATUS call_user_exception_dispatcher( struct thread_data *data,
                                         EXCEPTION_RECORD *rec, CONTEXT *context );
```

| `EFlags` 位 | 分派入口的处理 |
|---|---|
| TF（`0x100`） | 清单步标志，分派器从普通执行状态入场 |
| DF（`0x400`） | 清方向标志，按用户态调用约定执行分派器 |
| AC（`0x40000`） | 清对齐检查标志，分派器使用硬件异常入口相同的设置 |

## 状态与所有权

| 现场 | 所有者与消费者 |
|---|---|
| 用户异常栈中的 `exc_stack_layout` | 当前线程的用户栈持有异常记录、故障 `CONTEXT` 和机器帧。存在 `CONTEXT_XSTATE` 时，同一栈帧还交付扩展状态。`KiUserExceptionDispatcher` 将记录和故障现场交给系统异常处理链 |
| `syscall_frame` | Wine 当前线程持有。入口准备写入分派器的 `RIP`、异常栈 `RSP` 和 `RBP`，清除该帧 `eflags` 的三个标志，再置 `CONTEXT_CONTROL`，供实际系统调用返回时安装 |

## 调用流程

```mermaid
flowchart TD
    RAISE["AMD64 NtRaiseException<br/>首次机会，调试器未消费"] --> SET["call_user_exception_dispatcher<br/>NtSetContextThread 安装输入现场"]
    SET -->|实际失败| FAIL["返回原 NTSTATUS"]
    SET -->|成功| SAVE["用户异常栈保存 EXCEPTION_RECORD、故障 CONTEXT 与机器帧"]
    SAVE --> FRAME["准备 syscall_frame 的分派入口<br/>清 TF / DF / AC，置 CONTEXT_CONTROL"]
    FRAME --> DISPATCH["KiUserExceptionDispatcher<br/>用栈上的原始 EFlags 分派故障"]
```

补丁落在 `call_user_exception_dispatcher` 已保存异常现场、已设置分派器 `RIP` 的位置。硬件路径 `setup_raise_exception` 对实际信号续行执行相同的标志清除。调试器接受异常时沿 `NtContinue` 使用原现场。系统异常搜索、处理器调用及实际恢复仍由 Wine 完成。 [分派入口源码补丁](../../../../patches/wine/amd64-exception-flags/dlls/ntdll/unix/signal_x86_64.c.patch) · [系统分派边界](../../L2-runtime/exception.md#系统分派与未处理通知)
