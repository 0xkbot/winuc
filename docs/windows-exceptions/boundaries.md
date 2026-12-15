# 不经过普通搜索的分支与语言边界

本文是 [Windows 异常处理流程](README.md)的一部分，适用范围与系统模块简称见[平台与版本依据](README.md#平台与版本依据)。内部函数名、偏移和 RVA 只对应其中注明的架构与版本。

## noncontinuable 与 fast-fail

不可继续（noncontinuable）标志禁止处理器通过普通继续执行结果恢复本次异常现场，但不禁止系统搜索处理块。N23 的帧分派分支收到语言处理器的 `ExceptionContinueExecution` 后，如果记录带有该标志，就抛出 `STATUS_NONCONTINUABLE_EXCEPTION`。因此，noncontinuable 不等于跳过所有处理器并强制终止。公开语义见 [Exception Handling](https://learn.microsoft.com/en-us/windows/win32/debug/exception-handling)。

`__fastfail` 和 `RaiseFailFastException` 则明确绕过普通向量与帧搜索：

```mermaid
flowchart TD
    A[__fastfail / int 29h] --> B[KiRaiseSecurityCheckFailure]
    B --> C{来源模式}
    C -->|用户态| D[KiFastFailDispatch / FirstChance FALSE]
    D --> E[第二次机会 / 系统错误处理 / 进程终止]
    C -->|内核态| F[BugCheck 0x139]
    G[RaiseFailFastException] --> H[准备异常与现场 / WER 服务路径]
    H --> I[NtRaiseException FALSE 或专用非继续恢复入口]
    I --> E
```

`__fastfail` 的用户态异常码为 `0xc0000409`，首参数为 fast-fail 原因；`RaiseFailFastException` 未提供记录时使用 `STATUS_FAIL_FAST_EXCEPTION`，不是同一个默认异常码。

K23 `KiRaiseSecurityCheckFailure` RVA `0x432080`，`0x4323c5` 设置 `0xc0000409`；`KiFastFailDispatch` 在 `0x4346f2` 将 FirstChance 置 FALSE 后进入 `KiDispatchException`，内核态则到 bugcheck。

B26 `RaiseFailFastException` RVA `0x10a480`，请求 WER 服务后走第二次机会投递分支。

公开语义见 [__fastfail](https://learn.microsoft.com/en-us/cpp/intrinsics/fastfail)、[RaiseFailFastException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raisefailfastexception)。

## C++ 语言运行时

Windows 提供记录传输、帧枚举、展开与现场安装；C++ 的类型匹配、catch 选择、异常对象与析构由编译器生成数据和语言运行时处理。它们作为语言处理器参与同一套 Windows 帧机制，不是 Windows 分派器内建的一套 C++ 类型系统。

MSVC `/EHsc` 的 `catch (...)` 不捕获 AV 等异步结构化异常，也不保证为这种异常生成全部自动对象的清理；`/EHa` 的覆盖不同。因此“Windows 能展开此函数”与“本函数必定为任意异常执行所有 C++ 析构”是两个命题。[编译器异常模型](https://learn.microsoft.com/en-us/cpp/build/reference/eh-exception-handling-model)。

## 系统 callback 边界

普通同步回调是实际函数调用，异常先沿实际帧寻找处理器。但 Windows 的某些 callback 分派帧自己具有处理策略，尤其不能把窗口过程未捕获异常的传播写成任意版本通用的规则。

Microsoft 的 `WNDPROC` 文档按系统版本和 WoW64 / 原生位数列出抑制、过滤后抑制和终止等行为；该表不是所有 callback 类型的统一协议。确定某一 callback 异常结果，需要把该类系统分派帧算进实际调用链。`KiUserCallbackDispatcher` / `NtCallbackReturn` 的内核回调返回，也不是 `KiUserExceptionDispatcher` / `NtContinue` 的别名。[WNDPROC](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nc-winuser-wndproc)。

## 内核态异常

K23 `KiDispatchException` 的内核态分支从内核帧取得 `CONTEXT`，首次 KD 机会未处理后，调用内核版本的 `RtlDispatchException` 搜索内核调用帧；仍未处理，再交 KD，最后进入 bugcheck。它不遍历应用的 VEH/UEF，也不把用户态处理器作为驱动异常的补救路径。

本版本普通未处理内核异常分支在 `0x4b8f67–0x4b8fa8`，最终 `KeBugCheckEx(0x1e, ...)`；fast-fail 的内核态路径使用 `0x139`。实际异常发生的 IRQL 和故障种类还决定陷阱入口是否直接 bugcheck，不能承诺所有内核故障都先经过可恢复 SEH。官方内核异常使用范围见 [Handling Exceptions](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/handling-exceptions)。
