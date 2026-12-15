# 数据与现场

本文是 [Windows 异常处理流程](README.md)的一部分，适用范围与系统模块简称见[平台与版本依据](README.md#平台与版本依据)。内部函数名、偏移和 RVA 只对应其中注明的架构与版本。

## 异常记录和恢复记录

```c
typedef struct _EXCEPTION_RECORD {
    DWORD ExceptionCode;
    DWORD ExceptionFlags;
    struct _EXCEPTION_RECORD *ExceptionRecord;
    PVOID ExceptionAddress;
    DWORD NumberParameters;
    ULONG_PTR ExceptionInformation[EXCEPTION_MAXIMUM_PARAMETERS]; /* 15 项容量 */
} EXCEPTION_RECORD;

typedef struct _EXCEPTION_POINTERS {
    PEXCEPTION_RECORD ExceptionRecord;
    PCONTEXT ContextRecord;
} EXCEPTION_POINTERS;
```

`EXCEPTION_RECORD` 描述本次异常事实，`CONTEXT` 描述供继续执行使用的架构现场。`ExceptionAddress` 标识异常发生位置，现场中的 PC 决定从哪里恢复执行，访存异常参数中的地址则标识访问目标。这三项数据的含义不同，不能相互替代；软件抛出、断点及单步的具体 PC 语义由对应入口决定。

`GetExceptionInformation` 只能在 `__except` 的过滤表达式中取得本次信息。处理块开始时原搜索和展开已发生，不能把过滤器借到的栈上指针当成独立拥有、可永久保存的记录。[try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)。

| 数据 | 产生与读取 | 有效期及动作 |
|---|---|---|
| 内核 trap / exception frame | 陷阱和系统调用入口建立，内核分派及返回代码读取 | 支持本次内核执行与返回用户态 |
| 异常 `CONTEXT` | 内核由帧转换，或软件抛出方捕获；过滤器及处理器可按语义修改 | 被恢复例程消费，决定续行 PC/SP 与请求的寄存器组 |
| 搜索用 `CONTEXT` 副本 | x64 `RtlDispatchException` 建立，虚拟展开逐帧修改 | 只服务搜索；不把搜索得到的外层现场自动安装到 CPU |
| `DISPATCHER_CONTEXT` | 分派器为当前候选帧建立 | 语言处理器读取函数、scope、展开目标等信息；嵌套和碰撞展开也使用它 |
| `EXCEPTION_POINTERS` | 调用向量处理器、过滤器时建立 | 只借用其指向的异常记录和现场，不转移存储所有权 |

AV 的 `ExceptionInformation[0]` 为 0 读、1 写、8 执行，`[1]` 为访问地址；`EXCEPTION_IN_PAGE_ERROR` 另有 `[2]`，表示底层 NTSTATUS。其它异常的参数必须按其自身定义解释。[EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)。

## 标志与返回值的不同层次

Windows SDK 中的下列标志同时服务搜索与展开；它们不是重新抛出的异常码。

| `ExceptionFlags` 位 | 值 | 用途 |
|---|---|---|
| `EXCEPTION_NONCONTINUABLE` | `0x01` | 不能按普通继续执行语义恢复本次异常 |
| `EXCEPTION_UNWINDING` | `0x02` | 本次调用处于展开阶段 |
| `EXCEPTION_EXIT_UNWIND` | `0x04` | 没有指定目标帧的退出展开 |
| `EXCEPTION_STACK_INVALID` | `0x08` | 搜索遇到无效栈或注册帧 |
| `EXCEPTION_NESTED_CALL` | `0x10` | 搜索处于嵌套异常区间 |
| `EXCEPTION_TARGET_UNWIND` | `0x20` | 展开已到达目标帧 |
| `EXCEPTION_COLLIDED_UNWIND` | `0x40` | 从发生碰撞的展开位置接续 |

语言过滤表达式与底层语言处理器使用不同的返回体系：

| 调用边界 | 返回值 | 分派方采取的动作 |
|---|---|---|
| VEH / VCH | `EXCEPTION_CONTINUE_SEARCH = 0` | 继续遍历相应向量链 |
| VEH / VCH | `EXCEPTION_CONTINUE_EXECUTION = -1` | 停止相应向量链；最终是否恢复由调用它的分派分支决定 |
| `__except` 过滤器 | `-1 / 0 / 1` | 分别选择恢复现场、继续搜索、进入处理块 |
| 底层语言处理器 | `ExceptionContinueExecution = 0` | 请求恢复异常现场 |
| 底层语言处理器 | `ExceptionContinueSearch = 1` | 搜索下一帧，或继续展开 |
| 底层语言处理器 | `ExceptionNestedException = 2` | 向外层分派器报告嵌套区间 |
| 底层语言处理器 | `ExceptionCollidedUnwind = 3` | 从 `DISPATCHER_CONTEXT` 接续已发生的展开 |

`EXCEPTION_EXECUTE_HANDLER` 不是 VEH 的有效处理结果，也不是底层处理器的 `EXCEPTION_DISPOSITION` 枚举项。编译器的语言处理器负责把过滤表达式的结果转成分派或展开动作。[try-except](https://learn.microsoft.com/en-us/cpp/cpp/try-except-statement)、[向量回调原型](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)。
