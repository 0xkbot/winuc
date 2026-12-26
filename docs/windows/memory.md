# Windows 内存访问与动态代码

本文说明页故障消解、栈增长、guard 页和动态代码的指令缓存责任。内存管理无法消解的结果交给[异常分派](exception.md#异常投递与分派)；异常恢复与栈清理见[展开与恢复](unwind.md)。

模块标识、平台与版本边界见[Windows 机制总览](../windows.md#平台与版本依据)。本页保留对应系统模块观察和公开接口依据。

## CPU 故障、陷阱与内存管理

CPU 先按异常向量进入内核入口。K23 的 `KiPageFault` 读取 CR2 与故障访问类型，调用 `MmAccessFault`。页调入、提交和正常栈增长成功后直接返回故障位置，不向应用投递一次 AV。只有无法由该路径消解的结果才组织异常码、故障 PC、访问类型及地址，进入 `KiExceptionDispatch`。

```mermaid
flowchart TD
    A[页故障 / KiPageFault] --> B[MmAccessFault]
    B -->|成功| C[内核返回 / 重试故障指令]
    B -->|AV| D[访问类型与访问地址]
    B -->|普通 PAGE_GUARD| E[guard 违例记录]
    B -->|栈增长失败| F[栈溢出记录]
    B -->|调页 IO 失败| G[IN_PAGE_ERROR / 第三项状态]
    D --> H[KiExceptionDispatch]
    E --> H
    F --> H
    G --> H
    H --> I[EXCEPTION_RECORD / 内核帧 / KiDispatchException]
```

普通 `PAGE_GUARD` 是一次性机制，系统在触发时撤掉该页的 guard 标志；它与 Windows 正常处理的线程栈增长有不同结果。`SetThreadStackGuarantee` 保留栈溢出处理所需空间；恢复栈溢出之后，MSVC 的 `_resetstkoflw` 负责重建 guard，不能把“异常已捕获”当成栈已恢复。[guard 页](https://learn.microsoft.com/en-us/windows/win32/memory/creating-guard-pages)、[栈保证](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadstackguarantee)、[_resetstkoflw](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/resetstkoflw)。

K23 定位：`KiPageFault` RVA `0x42f100`，`0x42f479` 调用 `MmAccessFault`，`0x42f513–0x42f55e` 组织异常结果；`KiExceptionDispatch` RVA `0x434140`，`0x434277` 调用 `KiDispatchException`。除零、非法指令、调试陷阱等从各自入口组织记录，不通过 `MmAccessFault`。

## 动态代码与指令缓存

生成或修改内存中的代码后，调用方应调用 [FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache) 同步指定进程的指令缓存。该接口接受范围；`lpBaseAddress == NULL` 时不限定局部范围。成功返回非零，失败返回零并通过 `GetLastError` 提供错误。它不负责第三方仿真器的翻译缓存。

[VirtualProtect](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect) 明确要求程序在代码就位后适当刷新指令缓存；不能把改成可执行保护本身当作 Windows 已承诺完成的指令缓存刷新。未履行这项缓存一致性责任时，系统文档不保证代码执行结果。

[PAGE_GUARD](https://learn.microsoft.com/en-us/windows/win32/memory/creating-guard-pages) 是一次性访问通知：首次访问产生 `STATUS_GUARD_PAGE_VIOLATION` 的同时，系统清除该标志。系统服务中的访问也可能消费它；读取代码不是无副作用的权限查询，不能假定额外读取之后，原访问者仍能收到同一次 guard 通知。

Wine 12.0-rc2 固定源码观察：[`kernelbase!FlushInstructionCache`](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/kernelbase/memory.c#L123) 调用 `NtFlushInstructionCache`；该版本的 [x86/x64 NT 实现](https://github.com/wine-mirror/wine/blob/ebef8a7e271b403529f7f757c1e3e9e699165ff9/dlls/ntdll/unix/virtual.c#L6393) 不另行执行硬件缓存清除并返回成功。这个实现事实不表示其它翻译引擎的缓存也已经同步。
