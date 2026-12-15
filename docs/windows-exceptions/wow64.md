# WoW64 x86 的完整往返

本文是 [Windows 异常处理流程](README.md)的一部分，适用范围与系统模块简称见[平台与版本依据](README.md#平台与版本依据)。内部函数名、偏移和 RVA 只对应其中注明的架构与版本。

WoW64 运行在原生 x64 内核上，使用原生异常承载 x86 异常。Windows 维护 TEB32、x86 CPU 现场和原生转换状态；x86 应用的帧搜索依然由 x86 ntdll 沿 TEB32 注册链执行。[Exception Handling under WOW64](https://learn.microsoft.com/en-us/windows/win32/winprog64/exception-handling-under-wow64)。

## 分派与返回总览

硬件故障和软件提交使用不同入口，随后衔接到 x86 分派。下图概括各层职责；具体准备过程见后文。

```mermaid
sequenceDiagram
    participant X as x86 应用
    participant K as x64 内核
    participant N as x64 ntdll
    participant W as wow64 / wow64cpu
    participant D as x86 ntdll
    participant H as x86 VEH / 语言处理器 / VCH
    alt 硬件故障
        X->>K: x86 故障
        K->>N: 原生异常入口
        N->>W: Wow64PrepareForException / 调整转换状态
    else 软件提交
        X->>W: NtRaiseException / WoW64 系统调用转换
    end
    W->>W: 原生记录与 x86 现场转换、调试通知
    W->>X: 在 x86 栈构造 record32 / CONTEXT32 / 入口参数
    W->>D: 设置 x86 SP 与 Ntdll32KiUserExceptionDispatcher
    D->>H: RtlDispatchException：x86 向量链与 SEH 链
    alt 继续执行
        H-->>D: 修改 CONTEXT32 / 请求继续
        D->>W: NtContinue(CONTEXT32, FALSE)
        W->>W: 消费 x86 现场并恢复相应 CPU 状态
        W->>X: x86 续行
    else 选中处理目标
        H->>H: x86 RtlUnwind / 局部展开
        H->>W: 安装展开目标现场
        W->>X: x86 处理块
    else 未处理
        D->>W: NtRaiseException(record32, CONTEXT32, FALSE)
        W->>K: 第二次机会和系统错误处理
    end
```

## 硬件异常的原生准备与展开

W23 的硬件异常先经过原生分派与原生展开，再进入 x86 分派；软件 `NtRaiseException` 则可直接从 WoW64 系统调用转换进入 x86 分派。下面只展示硬件异常所经过的原生准备与展开：

```mermaid
sequenceDiagram
    participant N as x64 ntdll
    participant C as wow64cpu
    participant W as wow64
    participant X as x86 分派入口
    N->>W: Wow64PrepareForException
    W->>C: CpuResetToConsistentState / BTCpuResetToConsistentState
    C->>C: 从异常 AMD64 CONTEXT 保存 x86 现场到 CPU area
    C->>C: 原生工作现场改指 CpupReturnFromSimulatedCode 与原生栈
    C-->>N: 返回原生分派
    N->>C: 沿原生函数表搜索到 BTCpuSimulate 的 filter
    C->>W: filter 调用 Wow64PassExceptionToGuest
    W->>W: 转换 record32，建立 x86 用户分派帧
    W-->>C: filter 返回 EXECUTE_HANDLER
    C->>N: __C_specific_handler 发起真实原生展开
    N->>C: 到达 BTCpuSimulate 的处理目标
    C->>C: 回到模拟循环，安装准备好的 x86 PC/SP
    C->>X: KiUserExceptionDispatcher32
```

W23 的 `Wow64PrepareForException` RVA `0x1b0f0` 调用 `CpuResetToConsistentState`。C23 的 `BTCpuResetToConsistentState` RVA `0x1d90` 识别 x86 来源，调用 `RtlpWow64CtxFromAmd64` 保存现场，再把原生 `CONTEXT` 指到原生返回桩。`BTCpuSimulate` 的 scope filter 位于 C23 RVA `0x1d40`，`0x1d55` 调用 `Wow64PassExceptionToGuest`；W23 的该函数 RVA `0x175f0`，`0x1776b` 转换异常记录，`0x17777` 建立 x86 分派。filter 返回 1 后，原生 `__C_specific_handler` 展开到 C23 `0x1d77`，再由 `RunSimulatedCode` 安装 x86 分派现场。

## 软件提交与 x86 分派帧

软件 `NtRaiseException` 经 `whNtRaiseException` 进入 `Wow64NtRaiseException`。后者先处理请求的 x86 现场，再转换记录，进入 `Wow64pDispatchException`。这条调用链不要求先制造一次硬件异常来经过前图中的原生展开。

`Wow64pDispatchException` RVA `0xb7ec` 取得 x86 CPU 现场并通知调试器；未处理则调用 `Wow64pSetupExceptionDispatch`。后者 RVA `0xcf54` 以 x86 ESP 为基础建立扩展现场与记录，`0xd166` 调用 `RtlCopyContext`，`0xd1ec` 设置 x86 SP，`0xd1f6–0xd1fc` 设置 `Ntdll32KiUserExceptionDispatcher`。新分派不是把 64 位 `EXCEPTION_RECORD` 指针直接交给 32 位 handler。

转换保留异常类型和架构含义，而非承诺数值完全不变：W23 对原生传输使用 WoW64 断点/单步状态，再交 x86 可见记录；x86 指针和参数按 32 位形状转换。恢复现场也必须走与提交架构匹配的 CONTEXT 路径，不能把 `WOW64_CONTEXT` 当成原生 x64 `CONTEXT`。

## 恢复现场与 callback 边界

W23 的 `Wow64NtContinue` 位于 RVA `0xcd3c`，先调用 `CpuSetContext` 写入 x86 现场。普通转换返回时，WoW64 的 CPU 模拟循环读取该现场并恢复执行；如果还需要返回原生异常转换调用帧，则先返回相应转换链，再调用原生 `NtContinueEx`。因此，x86 的 `NtContinue` 不会每次都把同一块 `CONTEXT32` 直接交给原生内核安装。

WoW64 未捕获的系统 callback 异常还受该类 callback 边界的策略约束；不能仅凭前面的异常分派流程，就认定异常会越过所有 user32 帧回到应用调用者。具体边界见 [系统 callback 边界](boundaries.md#系统-callback-边界)。
