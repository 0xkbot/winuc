# context/context_x64.asm：线程环境与现场机制

对应目标源码：`src/backend/runtime/context/context_x64.asm`。公共声明归 runtime.h，runtime 内部共享声明归 runtime_int.h；完整类型与接口在本页随职责定义，文件私有声明随实际执行流程说明。

## 类型与接口

### ABI 入口共享声明

```c
/* 汇编跳转入口，不是C调用。RAX指向context_abi_far32_t，offset为真实x86续行。
 * 执行无REX.W的FF/5 m16:32间接far JMP，到达offset即完成；不沿原C调用返回。
 * 仅改变CS/PC，不改flags、SS、SP，不消费返回项，也不新增通用寄存器破坏。
 * 不分配、不等待、不持项目锁，不自动回切；跳转前由调用方保存实际后续所需来源值。 */
extern const uint8_t context_abi_to32_entry[];
```

## x64 到 x86 的本端 ABI 转移

本页对应 `src/backend/runtime/context/context_x64.asm`。输入远指针的完整定义见 [x86 入口的操作数布局](context_x86.md#远转移操作数与入口声明)，不重复定义。


本入口使用同 CPL 的间接 far JMP，只改变 CS/PC，不改变 flags、SS 或 SP，不消费返回栈项。它不分配、不等待、不持项目锁，不解释业务函数或实参，也不自动回切。调用方在跳转前保存后续消费者实际需要的来源值；原生异常沿所属端 Windows/Wine 流程。目标 x86 续行到达即完成本端 ABI 转移，随后函数调用的对齐、参数和返回帧归普通调用点；HOST/GUEST 栈和环境仍分别归属原端。
