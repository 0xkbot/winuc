# Windows 异常展开与现场恢复

本文说明选定处理目标后的真实展开、清理、嵌套异常与碰撞展开，以及现场恢复入口和限制。异常记录、disposition 与目标选择见[异常分派与搜索](exception.md)；WoW64 的架构转换见 [WoW64 异常往返](wow64.md#wow64-异常的跨架构往返)。

模块标识、平台与版本边界见[Windows 机制总览](../windows.md#平台与版本依据)。本页保留对应系统模块观察和公开接口依据。

## 展开与恢复

### 真实展开与清理

```c
/* 在当前线程发起真实展开；target_frame/target_ip 指定目标帧与续行，
 * record 为关联异常，return_value 交目标返回值现场消费；不接手记录存储。
 * 展开会调用语言处理器和终结处理，成功控制转移不按普通函数返回理解。 */
VOID NTAPI RtlUnwind(PVOID target_frame, PVOID target_ip,
                    PEXCEPTION_RECORD record, PVOID return_value);
/* 同上展开用途，context/history 为本次系统展开借用的工作存储，
 * 不代表调用方另行拥有 Windows 在途帧或可以跳过系统清理。 */
VOID NTAPI RtlUnwindEx(PVOID target_frame, PVOID target_ip,
                      PEXCEPTION_RECORD record, PVOID return_value,
                      PCONTEXT context, PUNWIND_HISTORY_TABLE history);
```

真实展开的目标由语言处理器或显式调用方决定。Windows 沿实际调用帧向目标前进，并调用需要参与展开的语言处理器；语言处理器再解释本语言的元数据，执行 finally 或对象清理。Windows 不会仅因栈中保存了句柄，就自动调用 `CloseHandle`。

```mermaid
sequenceDiagram
    participant L as 选中目标的语言处理器
    participant U as RtlUnwind / RtlUnwindEx
    participant F as 被经过帧的语言处理器
    participant R as 现场恢复
    participant T as 目标处理块
    L->>U: TargetFrame / TargetIp / record / ReturnValue
    U->>U: 建立展开工作现场，设置 UNWINDING
    loop 沿实际帧向目标展开
        U->>F: 当前帧 / 展开标志 / dispatcher 信息
        F->>F: 执行该帧需要退出的 finally 或语言清理
        F-->>U: ContinueSearch 或 CollidedUnwind
        U->>U: 前进到下一帧或接续碰撞位置
    end
    U->>U: 目标帧处理 TARGET_UNWIND / 设置目标状态
    U->>R: 安装目标帧现场与续行地址
    R->>T: 开始执行 except / catch 等目标代码
```

`RtlVirtualUnwind` 只改工作现场并返回处理器信息，不执行上述清理；`RtlUnwindEx` 才调用展开处理器。x64 的函数表使它能够还原被经过帧需要的非易失状态，不提供每个历史帧全部易失寄存器的快照。

x86 的 `RtlUnwind` 沿异常注册链调用展开处理器并推进 `FS:[0]`；编译器处理器还负责目标函数内部的局部展开。N23-32 的实现捕获调用 `RtlUnwind` 的续行，在目标记录处通过 `NtContinue` 返回该续行；本版本不读取 `TargetIp` 参数，后续进入 `__except` 的跳转由语言运行时完成。不能用 x64 的目标安装细节解释这个 x86 分支。

`TargetFrame == NULL` 表示未指定目标帧的退出展开（exit unwind），系统据此设置 `EXCEPTION_EXIT_UNWIND`。这里的“退出”描述展开形式，并不表示自动调用 `ExitProcess`。后续结果仍取决于实际展开与终止路径，不能仅凭该参数认定清理已完成或进程将退出。接口语义见 [RtlUnwind](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlunwind)和 [RtlUnwindEx](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlunwindex)。

展开无法完成时不会假装到达处理块。N23-64 的 `RtlUnwindEx` 在系统展开操作失败时以该状态调用 `RtlRaiseStatus`；栈或帧条件不成立时抛出 `STATUS_BAD_STACK`，处理器 disposition 不成立时抛出 `STATUS_INVALID_DISPOSITION`。遍历未到达目标而结束时，不能前进的函数表分支抛出 `STATUS_BAD_FUNCTION_TABLE`；其余终结分支以当前记录和工作现场调用 `NtRaiseException(..., FALSE)`，进入第二次机会。对应冷代码为 RVA `0xac7b9–0xac82a`，其中 `0xac7ee` 为第二次机会调用。N23-32 对不成立的目标帧抛出 `STATUS_INVALID_UNWIND_TARGET`，注册链耗尽后也有第二次机会终结分支。因此 exit unwind 不能当成保证返回原调用方的普通清理函数。

`__finally` 也会在正常离开其作用域时执行；搜索过程中尚未决定离开作用域时，不因已经调用了外层 filter 就执行它。进程被强制终止不触发普遍的 finally 展开。[try-finally](https://learn.microsoft.com/en-us/cpp/cpp/try-finally-statement)。

### 嵌套异常与碰撞展开

#### 搜索中的处理器再次异常

语言处理器、filter、VEH、VCH 都是执行中的代码；它们发生的新异常拥有自己的异常记录与现场。`EXCEPTION_RECORD.ExceptionRecord` 可关联记录，但该链不是 x86 的注册链，也不是展开目标表。

`RtlpExecuteHandlerForException` 为调用底层语言处理器建立系统包装帧。N23-64 的包装帧带 `RtlpExceptionHandler` 元数据。新的搜索经过该包装时，它将原分派的 `EstablisherFrame` 交给新分派器，并返回 `ExceptionNestedException`。新分派器标记嵌套区间，搜索越过该范围时清除标志。若内层处理恢复新异常，原处理器继续；若选定外层目标，则按新目标真实展开。

该包装服务帧式语言处理器；不能推导 VEH/VCH 也自动具有一套相同的嵌套包装协议。向量回调自己的异常仍走实际分派链。

#### 展开中的处理器改变展开位置

N23-64 `RtlpExecuteHandlerForUnwind` 的包装处理器是 `RtlpUnwindHandler`。展开中的 finally 或清理代码产生新的展开，后续经过这个包装帧时，系统复制正在展开的 `DISPATCHER_CONTEXT`，返回 `ExceptionCollidedUnwind`。外层展开器据此取得新的工作现场、函数条目、ScopeIndex 和目标，设置碰撞标志后接续，而不是重新从旧起点执行全部清理。

```mermaid
flowchart TD
    A[调用语言处理器] --> B{处理器正常返回}
    B -->|是| C[消费 disposition]
    B -->|否，发生新异常或展开| D[新一轮异常流程]
    D --> E{经过哪个系统包装帧}
    E -->|搜索包装| F[NestedException / 标出嵌套区间]
    E -->|展开包装| G[CollidedUnwind / 复制展开位置]
    F --> H[按新异常继续搜索]
    G --> I[按已更新位置接续展开]
```

模块依据：N23-64 `RtlpExecuteHandlerForException` RVA `0xa5e90`，其 `UNWIND_INFO` 指向 `RtlpExceptionHandler` RVA `0xa5e60`；`RtlpExecuteHandlerForUnwind` RVA `0xa5f10`，其处理器为 `RtlpUnwindHandler` RVA `0xa5eb0`。后者在 `0xa5efa` 返回 3；`RtlUnwindEx` 的 `0x20312–0x203e5` 消费该分支。分派器收到不属于其协议的 disposition 时，会抛出 `STATUS_INVALID_DISPOSITION`；不能把任意返回值当成继续搜索。

### 恢复执行的实际边界

#### NtContinue 与系统返回

`NtContinue` 消费调用方给定的 `CONTEXT`，安装当前线程请求的现场，不搜索处理器，也不补跑 finally。它不负责恢复 TEB 中任意由应用改动的元数据，更不是线程调度或跨线程状态发布接口。

K23 中 `NtContinue` RVA `0x41e960` 转入 `NtContinueEx`。用户请求由 `KiContinuePreviousModeUser` 读取：取得请求的现场组及扩展布局，处理系统允许的用户态现场，再由 `KeContextToKframes` 写入当前内核返回帧。系统返回恢复目标 PC/SP。实际现场处理失败返回状态；恢复成功后从目标继续执行。`test_alert` 参与系统的 alert/APC 处理，不能解释成“是否做异常搜索”。

#### RtlRestoreContext 与保护策略

x64 的 `RtlRestoreContext` 包含不同的现场恢复路径。N23-64 在基础组满足相应条件时可以直接执行 `XRSTOR` / `FXRSTOR` 及寄存器恢复；其它分支调用 `NtContinue`。`KiUserExceptionDispatcher` 使用的 `RtlGuardRestoreContext` 还会按进程的控制流保护策略处理恢复目标与 SP。N23-32 的 `RtlRestoreContext` 则直接调用 `NtContinue`。

系统提供恢复入口，不意味着它会接受任意 PC、SP、标志和 CET 状态。K23 的 `KiContinuePreviousModeUser` 调用 `KeVerifyContextXStateCetU` 和 `KeVerifyContextRecord`；N23-64 的 `RtlGuardRestoreContext` 存在控制流与栈约束分支。应用改 PC/SP 后的行为仍受这些系统规则约束。

`RtlRestoreContext` 还为 `STATUS_LONGJUMP` 与 `STATUS_UNWIND_CONSOLIDATE` 提供特殊语义：前者从跳转缓冲补非易失现场；后者在折叠帧视图下调用 consolidation callback，由 callback 返回目标 PC。这些语义不等价于重新搜索 VEH 或按一般异常重新展开。[RtlRestoreContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlrestorecontext)。

| 请求 | 是否自动搜索 | 是否自动执行帧清理 | 最终消费的数据 |
|---|---|---|---|
| 处理器返回继续执行 | 已经过本次搜索的一部分 | 不为恢复而展开原帧 | 异常 `CONTEXT`，含处理器的修改 |
| `NtContinue` | 否 | 否 | 调用方提交的系统 `CONTEXT` |
| `RtlRestoreContext` | 否 | 不进行一般逐帧清理 | 系统 `CONTEXT` 及可选特殊记录 |
| `RtlUnwindEx` | 不重新进行选择目标的搜索 | 沿到目标的真实路径调用清理处理器 | 展开得到的目标现场 |

继续执行并不保证跨过故障：AV、除零和非法指令在 PC 与致错条件都未改变时会再次故障。断点、单步和软件抛出的续行 PC 则必须按具体入口解释，不能统一加一或统一重试。[异常记录定义](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)。


## 模块定位索引

下列 RVA 相对各自模块映像基址，模块标识与文件版本见[平台与版本依据](../windows.md#平台与版本依据)。地址仅用于定位所述版本。

| 模块 | 函数 / 数据位置 | RVA | 说明 |
|---|---|---|---|
| K23 | `KiContinuePreviousModeUser` | `0x30d004` | 用户现场读取与安装 |
| N23-64 | `RtlUnwindEx` | `0x1ff40` | 真实展开 |
| N23-64 | `RtlGuardRestoreContext` / `RtlRestoreContext` | `0x6da10` / `0xa5360` | 保护策略入口与实际恢复 |
| N23-32 | `RtlUnwind` | `0x6d130` | 注册链真实展开 |
