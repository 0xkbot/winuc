# execute：公开执行入口与宿主续行

## 用途

execute 是公开执行入口与宿主续行的权威处。`uc_emu_start` 经原 UC 核心 `uc_emu_start_internal` 进入 `runtime_execute` 的本线程 HOST 执行循环，由其保存并结束本次 HOST 续行、消费内层退出，并在公开执行返回后保留现场供继续；实例的线程资源由 `runtime_init` 准备，`runtime_close` 释放（[实例关闭](#实例关闭)）。

当前真实线程已持有唯一 Uc（定位见 [thread](thread.md#线程状态与交接接口)）；执行面向 Windows 接管实例，接管实例不支持在 Unicorn 用户 hook 内直接或间接再次调用 `emu_start` 或 `run`（见[架构执行边界](../../architecture.md#执行边界)与[执行入口与宿主续行](#执行入口与宿主续行)）。HOST/GUEST 两套线程上下文的基础见[线程上下文基础](../../architecture.md#线程上下文基础)，两者的切换归 [context](context.md#线程上下文切换)。

Windows 异常投递、NX 及未处理通知遵守[异常处理范围](exception.md#异常处理范围)：WoW64 只处理 x86 异常，不处理跨位数异常；原生 x64 后端处理 AMD64 异常。普通现场交接保持本构建位数，以下异常与 NX 流程均受此约束。

相关实现文档：[context](context.md)、[thread](thread.md)、[exception](exception.md)、[系统调用](api.md#系统调用门与服务号索引)、[cache](memory/cache.md)。

## 类型与接口

声明归 `runtime.h`，内部协作声明归 `runtime_int.h`，实现归 `src/backend/runtime/execute.c`。

### 执行与资源公共声明

```c
/* 本线程在 HOST 中准备已有 uc 的执行资源，调用时不持项目锁，也不在 VEH 中。
 * uc 仅本次借用；取得自有样本栈及必要线程资源，写入唯一 Uc 槽并登记身份。
 * 本线程尚无配对时调用 context_env_open(CONTEXT_ENV_ORIGIN_HOST)：保存 HOST 当前非 TLS 环境，建立 GUEST 必要初值和线程身份记录，保持系统 TLS 原表。
 * 不接收映像路径、RVA、init 或 loader 输出，不运行目标入口、TLS 或 DllMain。
 * 首次真实线程 NX 直接使用 runtime 的线程接入路径，不调用最高层 loader 构造。
 * 自有栈分配失败返回 UC_ERR_NOMEM；其它不可继续的实际内部资源失败沿 common 处理。
 * 已取得资源归 Uc 或线程的既有所有者，调用方通过公开关闭路径回收。 */
uc_err runtime_init(uc_engine * uc);
/* 当前线程 HOST 执行段；仅借用 uc，建立并结束本次实际 HOST 续行。
 * 同步运行，可等待Windows；退出结果由原UC执行核心消费，不回收在途GUEST帧。
 * 内层实际退出将本次原生目标、系统门或hook未消费的UC故障交给本HOST循环，
 * 按实际分支直接处理，不转成请求队列；只运行本线程唯一Uc。 */
void runtime_execute(uc_engine * uc);
/* 本线程 HOST，在原引擎 reset 后写接管 CPU 初态；借用 uc，不调用样本。
 * 只完成本次初态写入，不建立可恢复的 CPU 副本或其它线程的执行绑定。 */
void runtime_cpu_init(uc_engine * uc);
/* 当前执行线程的内层退出点；借用 uc，只请求结束当前内层。
 * 无等待或资源转移；退出后的交接及结果由本线程外层执行边界消费。 */
void runtime_exit_request(uc_engine * uc);
/* 所属线程 HOST；调用方已保证 Windows/其它线程不再使用该实例资源。
 * 同步释放本实例拥有的资源，不执行 guest 或取消 Windows 调用；具体关闭顺序见实例关闭。
 * 返回实际uc_err，非OK保留实例；成功后原UC销毁调用方结束uc的生命周期。
 * 直接调用各资源所属实现回收：撤线程/缓存登记，逐条释放 pending 的自有名称/实参存储，再释放 pending 数组、脚本 reservation
 * 和本实例取得的样本栈。首次NX的HOST栈归thread TLS，不并入Uc栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
uc_err runtime_close(uc_engine * uc);
```

### GUEST 故障投递薄入口

```c
/* runtime_int.h 声明，execute.c 实现，仅固定 GUEST 汇编调用点使用；本次真实 ABI 调用帧借用 record/fault，按 first 调用 NtRaiseException。
 * 系统交付后由 Windows 持有分派副本。正式投递不应返回；实际返回在发现处记录原 NTSTATUS 并终止。 */
__declspec(noreturn) void runtime_exception_raise(EXCEPTION_RECORD * record, CONTEXT * fault, BOOLEAN first);
/* context.h 的固定汇编调用点，context_x86/x64.asm 实现。
 * arguments 为 record/fault/first 三个本机字，借用本次 HOST 调用帧；origin_pc 为样本原 PC。
 * GUEST 环境安装后才写返回槽并建立真实 ABI 调用帧，调用 runtime_exception_raise；
 * 栈增长及异常沿 Windows 原流程，不在 HOST 写样本栈，不覆盖原 fault CONTEXT 的 PC/SP。 */
__declspec(noreturn) void __fastcall context_exception_call(
    const uintptr_t * arguments, uintptr_t origin_pc);
```

### 进程期样本映像事实

模块基址、默认入口与主模块身份恢复等进程期事实的定义、写者、消费者和期限归 loader，见 [init 的装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属) 与 [image 的状态](../L3-loader/image.md#状态)。原 `runtime_image_module`、`runtime_image_path` 即其中的映像事实；runtime 只消费装载交付的寻址事实，不另存副本，进程期映像事实不随 Uc 关闭清除。

### Unicorn CPU 数据接口

架构集成只向本段接口提供和消费已有 CPU 数据；具体实现行为由 Unicorn 集成补丁（`patches/unicorn-win-integration.patch`）承载。

```c
/* HOST/GUEST 当前调用帧、无项目锁、非 VEH；按统一内部接口普通访问已建立 CPU。
 * uc/state 仅本次借用，不执行 Uc、guest 或 hook，不切线程上下文，无分配或等待协议。
 * 跨线程访问由样本维持目标CPU同步及有效期，后端不预检或补同步。
 * CPU传输值：gpr/pc/eflags来自同一Uc；fx为FXSAVE的ST/XMM及控制状态，
 * FIP/FDP按实际CS解释；ymmh仅传递已有AVX上半部，segment[6]提供选择子和展开缓存。
 * get填写调用帧对象；set安装逻辑寄存器、段缓存及译码标志，均不安装硬件现场。
 * 不为返回日志或跨线程数据访问扩大现场采集。 */
void uc_win_x86_state_get(uc_engine * uc, runtime_cpu_state_t * state);
void uc_win_x86_state_set(uc_engine * uc, const runtime_cpu_state_t * state);

```

```c
/* runtime.h 的架构集成接口；hardware_query_cpuid 借用本线程唯一 Uc 调用。
 * 此入口在本线程当前的 HOST 或 GUEST 上下文中只读已建立的型号数据。
 * 调用时不持有项目锁，也不在 VEH 中执行；
 * 不运行CPU、guest或用户hook，也不切换ABI或HOST/GUEST。
 * leaf/sub来自本次CPU指令或处理器查询；regs为调用方四槽，依次写EAX/EBX/ECX/EDX，
 * 只交付型号原始结果，不应用画像。 */
void uc_win_x86_cpuid(uc_engine * uc, unsigned leaf, unsigned sub,
    unsigned * regs);

```

### 型号原始数据

`uc_win_x86_cpuid` 只读取调用方借用的 Uc 型号数据，与执行 CPUID 指令、调用用户 hook 及应用画像分开；HOST/GUEST 均在当前调用帧直接访问，不因 Uc 属于 HOST 后端存储而切换上下文。该接口只交付 CPU 型号原始值；运行时的指令及 API 查询在实际调用点直接消费 hardware_query_cpuid 的统一画像结果，属于同一 runtime 功能整体，不增加指令 hook 或共享页回调协议。

### UC 执行核心内部声明

```c
/* Unicorn 私有执行核心：所属 Uc 的本线程、HOST 入场，无项目锁、非 VEH。
 * uc 仅借用；begin/until 是本次执行地址，timeout 为微秒，count 为原 UC 指令限制。
 * 同步执行并可能等待原生调用、callback 或本轮计时线程；正常返回沿原 UC 收尾。
 * 返回原 uc_err；不转移 Uc 所有权，停止后的 CPU 和在途 GUEST 帧仍由实例保留。 */
uc_err uc_emu_start_internal(uc_engine * uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count);
```

### 固定位数 CPU

Windows 接管的执行位数由本构建与 `Uc` 创建模式共同确定：32 位 Python、后端和样本使用 `UC_MODE_32`，64 位配套使用 `UC_MODE_64`。同一 Uc 的逻辑 CPU 始终是该位数，不支持天堂之门、跨位数远转移或混合模式原生交接；普通 Unicorn 实例保留上游行为。

CPU 传输类型 `runtime_cpu_segment_t`、`runtime_cpu_state_t` 归 `context.h`，完整定义见 [CPU 现场与平台类型](context.md#cpu-现场与平台类型)。每种构建只保存自身寄存器，Windows 输入按有效组合入同一 Uc，不创建另一套逻辑 CPU。

#### 平台初态数据

`struct runtime_x86_platform` 定义在 `src/backend/runtime/context/context.h`，完整类型与初态采集接口见 [CPU 与平台声明](context.md#cpu-与平台声明)。

完整平台初态及其段描述符用于后端平台初始化和 CPU attach。后续现场捕获按本次 Windows CONTEXT 的有效组读取实际选择子及描述符；TEB 字段访问只取得当前线程所需的真实 TEB 地址，不重新采集平台段初态，也不新增线程期地址副本。Unicorn 为本实例取得用户段描述符存储，CPU 释放时归还；真实 Windows GDT 与 TEB 仍由系统持有。公开段寄存器写入按当前 GDTR/LDT 的实际描述符更新段缓存，描述符观察读取不需要活动执行帧。失效的描述符、权限或实际读取失败按 UC 寄存器接口返回异常错误，不改变 CPU。

接管实例及其 `uc_context` 的寄存器接口使用本位数 Unicorn 的寄存器集合，并保留同名别名、batch 与 context 读写。context 保存和恢复同位数 CPU 及段缓存，不扩大32位实例的寄存器能力。

`emu_start(begin, ...)` 按本位数 CPU 写入 begin 并继续当前现场；64位后端保留完整 PC，32位后端使用32位地址。`uc_query` / `ctl_get_mode` 报告本构建配套的创建模式。

### 自有段描述符表与 context

| 对象 / 操作 | 自有表、地址与生命周期 |
|---|---|
| 接管 Uc | 取得并释放用户段描述符表 |
| 保存的 CPU context | 持有表字节副本；归属位在 context 模式元数据中，内容不保存 context 缓冲区裸指针 |
| `context_reg_*` | 按当前 context 地址定位副本；不借用原 Uc，bytes/pickle 搬移及原 Uc 结束后仍可读写 |
| 恢复到接管 Uc | GDTR 指向目标 Uc 自有表 |
| 样本外部 GDTR/LDT | 只保存 guest 地址，不复制外部内存或接管其生命周期 |
| 普通 Uc 导入 WinUc 自有 GDT | 架构导入只复制固定 CPU 区，取得目标自有表并重定位 GDTR；后续 restore 导入，关闭时释放 |
| 普通 Uc 导入的能力边界 | 不启用 Windows 接管、访存或 hooks，不将表映射进普通虚拟内存 |
| 普通 Uc 的 `context_size/save` | 保留 CPU-only 路径和已分配容量；GDTR 按普通模型只存地址；纯普通 Uc 恢复走原 generic 路径 |
| WinUc 导入 CPU-only context | 保留 attach 确定的私有表存储与容量，只安装来源 GDTR；已有 context 保存容量保持稳定 |

## 唯一环境切换契约

本页是公开执行入口与宿主续行的权威处。切换本身（保存来源、安装目标、完成边界）归 [context 的线程上下文切换](context.md#线程上下文切换)；上下文基础、HOST/GUEST 边界与 WoW64 承载规则归[线程上下文基础](../../architecture.md#线程上下文基础)与[核心概念](../../../AGENTS.md#核心概念真实线程上下文与-abi)。本节只列契约要点及 execute 一侧的边界，不复述两端定义。

| 边界 | 执行内容 | 交接规则 |
|---|---|---|
| HOST | Unicorn、Python hooks、后端自身系统调用和本端支持代码 | 切出前捕获本次 HOST 续行 |
| GUEST | 样本 Windows API、handler、实际辅助指令及其异常处理 | 受管取指经 NX 交回 HOST；普通返回使用同一环境切换 |
| 同一端内部 | 初始化、日志、访存及 handler 普通调用 | 函数按本构建 ABI 使用统一内部数据，真实调用帧承担寄存器、栈及返回责任 |
| 当前线程跨 HOST/GUEST | 来源环境保存、目标环境安装、现场恢复 | 经 `context_transfer` 安装目标模式、PC/SP、独立栈和线程环境，到达续行后按实际目标 ABI 继续普通调用 |

HOST/GUEST 使用本构建的同一 ABI、各自独立的栈和环境。context_transfer 安装目标现场及环境，到达真实续行即完成切换，其后的函数调用和返回沿该端真实调用帧执行。syscall 是实际 ABI 不同的特殊函数调用，与普通 API 共用 call 的调用准备、handler、日志记录及 `call_return`。地址或服务号查询只确定监控和干预，不决定执行许可。已绑定的 handler 继续完成既定干预，签名为空只影响观察格式化；无 handler 或监控索引未命中时，以原地址或原服务号、原寄存器与 SP 及原参数区交 Windows 执行，不要求未覆盖服务具备 C 原型。两种构建不保留另一位数执行通道。

普通函数入口先调用 `api_match(cpu.pc)`；已识别项从原 SP 读取本机字宽的真实返回地址，并以 x64 的 `SP + 0x28` 或 x86 的 `SP + 4` 作为日志栈实参锚点，连同函数项交给共同 `call_prepare`。这些值只用于观察，不改写真实调用帧；未识别项不读取日志参数。恢复 HOST 并导入实际现场后只调用同一个 `call_return`，实例关闭和线程退出均只释放该统一记录栈。

系统调用分支以完整 EAX 调用 `api_match_syscall`，按实际指令把原参数区锚点交给同一 `call_prepare`：SYSCALL 为原 RSP + 0x28，SYSENTER 为原 EDX + 8，INT 2E 为原 EDX；日志返回边界使用本次退出事实 `win_exit.syscall.next_pc`。CPU 的 PC 保持原指令，查询未命中或无 handler 时不改原服务号、寄存器、SP 和参数区，直接交同一 context 切换。已绑定 handler 自行处理其实际 ABI，call 只选择入口与记录日志。原址页权限及 NX 接管归 memory/context 原有职责，本分支不改变权限或建立另一执行层。

execute 一侧的边界：[执行入口与宿主续行](#执行入口与宿主续行)定义谁可以进入执行、宿主续行由哪个真实调用帧捕获；[公开执行与返回](#公开执行与返回)定义正常返回、异常与停止条件的结果通道；[停止与继续](#停止与继续)定义停止后保留的现场及再次执行入口；[实例状态](#实例状态)与[实例关闭](#实例关闭)定义 Uc 自有资源的期限。现场采集、系统布局转换、续行槽存储、线程环境字段与 NX 归 context。

## 执行入口与宿主续行

| 执行入口 | 约束 |
|---|---|
| 用户 hook | 不支持直接/间接 emu_start、run，或同线程启动另一 Uc；等待 hook 及本次执行调用返回 |
| hook 内 emu_stop | 只是停止请求，不产生重入入口；不增加预检、拒绝码或外层执行保存恢复 |
| Windows 真实 callback | Windows 调用受管代码时，经同一上下文切换恢复 HOST 并使用同一 Uc 仿真；回调离开受管代码后恢复 GUEST，继续原 Windows 调用帧 |
| 原生交接 | 沿同一循环继续，不重新初始化执行限制 |
| 调度 | 只控制当前 Uc；其它线程交 Windows，样本/脚本负责同步；Suspend 原调用成功后将 HOST CONTEXT 保存到配对环境的唯一 HOST 槽，再安装目标 GUEST 上下文；Resume 从同一槽恢复 HOST（含硬件调试组）及既有环境，再调用原入口，见 [线程职责](handler/thread.md#线程职责) |

上层已准备的普通函数调用与 `uc_emu_start` 共用该执行核心；begin/until/count/timeout、hook 异常及 uc_err 沿原 UC 契约。

宿主续行在本次 GUEST 目标准备完成、实际切出 HOST 前，直接捕获到配对环境的[唯一 HOST 现场](context.md#host-现场的唯一存储)。运行 Unicorn 时不提前保留旧 HOST 续行；访存和原子访问中的同步 GUEST 调用也使用同一槽。恢复后沿原捕获点继续并清零 ContextFlags，公开返回结束本次现场有效期，不释放线程期存储。

## 公开执行与返回

### 真实调用返回与异常

```mermaid
flowchart TD
    CALL["GUEST：真实调用方调用目标"] --> TARGET["样本 / Windows API"]
    TARGET -->|正常返回| NORMAL["真实返回位置<br/>取得仍需写回 Uc 的结果现场"]
    NORMAL --> SWITCH["同一次 GUEST → HOST 切换<br/>恢复本次 HOST 续行"]
    SWITCH --> HOST["HOST：合入必要现场，沿原调用继续"]
    TARGET -->|异常| SYSTEM["Windows/Wine 分派<br/>样本处理器、搜索及实际展开"]
    SYSTEM -->|处理成功| TARGET
    SYSTEM -->|到达已登记的系统未处理回调| EXCEPT["runtime_unhandled_exception<br/>借用系统异常记录与故障 CONTEXT"]
    EXCEPT --> ERROR["同一次 GUEST → HOST 切换<br/>合入故障现场，写现有线程日志"]
    ERROR --> UC["原 UC 收尾 → UC_ERR_EXCEPTION<br/>Python 获知、记录或尝试介入"]
    SYSTEM -->|未进入通知回调而实际终止| TERM["Windows/Wine 原终止流程"]
```

| 真实执行位置 | WinUc 必要动作 | 完成边界 |
|---|---|---|
| 目标正常返回 | 在普通 helper 覆盖前取得所需来源现场，按 [context](context.md#guest-交回现场)合入同一 Uc | 真实 ABI 返回，不设置完成 PC 或伪造返回位置 |
| 样本或系统处理成功 | 继续仿真实际恢复位置；受管处理器及 finally 经 NX 执行 | 不产生 UC 错误通知，不另设修复标记 |
| 搜索、处理或展开期间停止 | 保留当前 CPU、GUEST 栈和 pending 日志 | 不跳过实际处理器、不提前认定调用结束 |
| 系统未处理异常回调 | 消费系统交付的记录及故障 CONTEXT，经既有切换恢复仍有效的 HOST 续行 | 原 UC 错误通道返回 UC_ERR_EXCEPTION，详见 [未处理异常通知](exception.md#未处理异常通知) |
| Python 获得异常通知 | 可读取 Uc 现场、记录或尝试修改后继续 | 不承诺可靠恢复，不表示异常展开或 Windows 调用已经完成；pending 保留 |
| 系统实际终止 | 沿 Windows/Wine 原行为 | 不承诺返回 Python；不建立额外终止接管协议 |
| until / count / timeout / stop | 沿原 UC 执行控制 | 不将停止等同于函数返回或异常处理完成 |

| 结果与现场 | 约束 |
|---|---|
| 异常数据 | 系统 EXCEPTION_RECORD / CONTEXT 在本次交接中借用；公开返回前合入 Uc 并消费日志字段，不长期保留系统指针 |
| 现场范围 | 只消费系统已交付的有效组，见 [现场范围](context.md#现场范围)；不为通知补采无人使用的全量快照 |
| 异常帧 ABI | 使用实际 x86 SEH 链或 AMD64 展开帧；不伪造另一架构的展开链，见 [异常归属与执行边界](exception.md#异常归属与执行边界) |
| 通知日志 | 系统异常码、地址及实际参数沿 [现有线程日志](exception.md#未处理异常通知日志)输出；不新增 Python 异常对象或专用通道 |
| 禁止额外协议 | 不主动 RtlUnwind/RtlUnwindEx，不创建公共完成入口、完成 PC、异常包或回调收尾状态机；标准系统回调只承担必要交接 |

系统机制依据：[Windows 未处理异常与终止](../../windows/termination.md#未处理异常与终止)、[SetUnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)。

### 事件处理

| 事件 | 保留的原有语义 |
|---|---|
| UC_HOOK_INSN_INVALID 返回已处理 / UC_HOOK_INTR 已被调用 | 原 Unicorn 消费语义 |
| 无效访存 hook 修复后 | 重新取得实际地址/权限并重试 |
| 异常处理范围内未消费的非法指令、PROT / UNMAPPED | 先投递 Windows，不提前返回原指令或访存错误；见 [故障转换](exception.md#cpu-故障事实与记录转换) |
| 原生 API 异常、真实 callback | 沿 Windows 原分派；系统未处理通知不替代实际搜索与展开 |
| 到达系统未处理回调且本线程有分析调用消费 | 同一环境切换后返回 UC_ERR_EXCEPTION；原 Python 绑定呈现 UcError |
| 没有本线程分析调用消费，或系统实际终止 | 沿系统原未处理流程；普通 Uc 的原始错误返回不变 |
| count / until / timeout / stop | 原 UC 执行控制 |

## 执行边界

停止、继续与公开返回时的现场保留和禁止动作见[停止与继续](#停止与继续)。接管实例不支持从 Unicorn 用户 hook 内直接或间接再次调用 `emu_start`，也不支持通过 `run` 或其它 Uc 在同一线程重入执行；不为此增加重入预检、额外错误码、嵌套执行层或外层执行状态保存恢复。Windows 的真实 callback 与普通函数调用按原流程处理（[架构执行边界](../../architecture.md#执行边界)）。

### Unicorn 集成补丁

对应目标实现：`patches/unicorn-win-integration.patch`。本页对应同一集成补丁，不增加实现源文件；执行准备保留真实访存与停机语义，补丁保证写 hook 请求停止后不继续 store、实际访问失败立即退出，执行入口与访存使用同一份后端接口。

### 指令能力

接管实例上 `RDTSC` / `RDTSCP` 的计数取 [time_tsc](time.md#时间视图公共声明)（`RDTSCP` 的 ECX 沿 Unicorn 原值）。仿真执行不支持 AVX / AVX2 / FMA / F16C 等 VEX 编码指令（BMI1 / BMI2 除外），hook 未处理且属于本后端异常处理范围时，按[事件处理](#事件处理)投递 `STATUS_ILLEGAL_INSTRUCTION`；CPUID 特性交集见 [hardware 的处理器能力](handler/hardware/hardware.md#处理器能力与-cpuid)，原生 API 内部的 AVX 由真实 CPU 执行。

### x64 跳转缓冲区

Unicorn 执行循环以本线程内仍存活的捕获帧的专用跳转返回，不执行 Windows 逐帧展开；构建限定 clang-cl，原因见[编译模式与关键选项](../../guide.md#编译模式与关键选项)。

## 停止与继续

停止只影响当前 Uc，其它真实线程继续运行；停止不取消 Windows 调用，也不发起展开。停止与继续沿原 UC 执行控制和当前 CPU、栈进行，不保存另一层执行状态。

| 状态 / 动作 | 保留与处理 |
|---|---|
| 分析停止（`emu_stop` / `runtime_exit_request`） | 保留 Uc CPU、TLS Uc 引用、GUEST 环境及真实在途栈；本次 HOST 调用返回前结束唯一槽中该次现场的有效期（[HOST 现场唯一存储](context.md#host-现场的唯一存储)）；pending 与在途 Windows 调用保留 |
| 原生调用阻塞时停止 | 保留停止请求，待控制返回后端再消费；不捕获任意 HOST/JIT 暂停点作为 guest CPU |
| 继续同一次调用（再次 `emu_start`） | 从当前 PC、寄存器与栈继续；捕获新的 HOST 续行，不引用已返回帧，不恢复旧快照；普通 ret、分派及展开交 Windows |
| 新 RUN | 沿既定布置准备新调用；不完成、取消或展开旧调用；不能覆盖仍被使用的资源 |
| 公开返回 | 沿原 UC 流程收尾，并等待本轮实际启动的计时线程结束 |
| until / count / timeout / stop | 沿原 UC 执行控制；不将停止等同于函数返回或异常处理完成 |
| 禁止附加动作 | 不取消 callback、不发起 RtlUnwind、不运行额外 finally、不另设跨线程停止集合 |

loader 启动帧正常完成时设置原 UC 的 `emulation_done` 并恢复当前 HOST 续行。`runtime_execute` 在导入 NX 输入之前消费完成位并退出循环；此时同一 Uc 已持有目标真实返回时取得的现场，不能用此前 NX 交接的现场覆盖。RUN 的目标限制及计时线程期限见 [启动帧与实际调用点](../L3-loader/init.md#启动帧与实际调用点)。

## 实例状态

每个真实线程只有一个 Uc；资源由所属模块直接维护，资源身份使用 Uc，不建立统一实例或执行聚合对象。

以下成员直接加入既有 Unicorn `uc_struct`；它们是后端所需的实例成员，不定义另一份实例或执行对象。CPU 当前 SP 与即时环境栈边界继续由原 CPU 和线程环境持有，不以资源释放字段代替这些值。`uc_struct` 的后端成员只有本节与 loader 的[装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属)两处，不另设集中列表；后端线程元数据不在此，见 [thread 的后端线程 TLS 统一布局](thread.md#后端线程-tls-统一布局)。

```c
/* runtime.h 定义内层退出输入；生产者写入后请求退出，runtime_execute 完全退出内层后消费并把 kind 置 NONE。
 * NONE 表示无退出输入：原 UC 的停止、完成及重入原因由原 UC 返回码表达，不在此结构。
 * SYSCALL 交付指令种类及原指令续行；Uc CPU 的 PC 保留在尚未原生执行的原指令，SP 仍取自 CPU。
 * next_pc 是原指令真实续行：统一调用日志用于观察，已绑定 handler 在自身实际 ABI 帧中消费。
 * 它不驱动原指令执行，不另建公共返回匹配队列；清 kind 不清该次联合体，handler 首次消费后保存在自身帧。
 * 非受管取指不写 win_exit，原生续行目标端按 SP 所属栈决定（见 [context](../L2-runtime/context.md#切换完成边界)）。 */
typedef enum runtime_exit_kind {
    RUNTIME_EXIT_NONE,
    RUNTIME_EXIT_SYSCALL,
    RUNTIME_EXIT_CPU_FAULT,
    RUNTIME_EXIT_MEMORY_FAULT,
    RUNTIME_EXIT_UNHANDLED, /* 系统未处理回调交付的通知；不再次投递。 */
} runtime_exit_kind_t;
typedef struct runtime_exit_input {
    runtime_exit_kind_t kind;
    union {
        struct {
            runtime_syscall_gate_t gate;
            gaddr_t next_pc;                 /* 原指令真实续行；日志观察及已绑定 handler 的自身 ABI 续行消费，CPU 保持原指令 PC。 */
        } syscall;                          /* SYSCALL 有效 */
        runtime_exception_facts_t cpu_fault;  /* CPU_FAULT 有效 */
        EXCEPTION_RECORD64 memory_fault;      /* MEMORY_FAULT 或 UNHANDLED 有效；后者为系统已交付的记录值。 */
    };
} runtime_exit_input_t;
/* uc_struct 的 runtime 自有资源成员；runtime_init 或实际资源取得位置写入，
 * runtime_close 配对释放；借用 Windows 原 GUEST 栈时为 0。 */
/* 原聚合对象指针缩为接管标识；构造/首次线程接入置 true，
 * 原 UC 各接管分支只读取本位，资源仍由原取得方直接持有。 */
bool win;
gaddr_t win_stack_allocation_base;
runtime_exit_input_t win_exit;
```

`win_stack_allocation_base` 只回答分配归属和释放地址。首次真实线程接入取得的 HOST 栈由 [thread 模块 TLS](thread.md#线程状态与交接接口)直接持有，不写入这个 Uc 字段；Windows 原 GUEST 栈不由后端释放。

配对建立时已发布线程身份记录；公开构造和首次受管线程建立唯一 Uc 后，调用 [runtime_thread_register(uc)](thread.md#线程身份索引)写入该记录的唯一 Uc 槽。停止、继续、真实 callback 与公开执行返回均不改变槽值；实例销毁前先注销 Uc。记录和身份句柄按线程配对期限保留，不承担系统 TLS 更新，到解除配对才结束有效期。

## 实例关闭

缓存发布者在 cache 叶锁内通过已登记节点消费记录中的 Uc；关闭先摘除缓存节点，再清 Uc 槽，避免仍登记的节点指向已清空槽。两项元数据动作分别在其所属叶锁内完成，不嵌套锁。

资源已不再被 Windows 调用、callback 或其它线程使用，由脚本维持该生命周期；后端不增加预检或取消协议。跨资源关闭顺序与 loader 编排见 [init 的整体关闭](../L3-loader/init.md#整体关闭)。

| 动作 | Uc 与自有资源 | 线程及 Windows 状态 |
|---|---|---|
| runtime_close 成功 | 清除记录 Uc 槽及缓存登记，释放自有实例栈、pending 记录的自有名称/实参存储及数组、脚本内存 | 配对记录、身份句柄、线程日志和固定样本表保留；系统 TLS 原表及模块块仍由 Windows 维护 |
| uc.close 失败 | 返回实际 uc_err；Python 抛 UcError | 不报告关闭成功 |
| Python close 成功 | 返回 None，对象随后不可执行 | 不运行 finally、不修复样本、不回滚对象或真实内存 |
| 自动资源释放 | 只处理自有资源 | 不执行样本或取消 Windows 操作 |
| DLL_THREAD_DETACH / 进程结束 | 线程自有资源 / 进程期后端资源分别按各自期限回收 | 不改变其它线程运行状态 |

```mermaid
flowchart TD
    CLOSE["runtime_close：所属线程 HOST"] --> CACHE["runtime_cache_detach<br/>先摘除缓存登记，撤销事件引用"]
    CACHE --> INDEX["runtime_thread_unregister<br/>再清空唯一 Uc 槽，保留配对记录与身份句柄"]
    INDEX --> CALLS["释放统一 call_pending 记录的名称副本及自有实参存储<br/>释放 pending 数组，清零 TLS 内联日志状态"]
    CALLS --> MEMORY["memory_script_close(uc)<br/>按 Uc 身份释放自有 reservation"]
    MEMORY --> OWN["runtime 释放该 Uc 实际取得的栈等资源<br/>清除唯一 Uc 引用及登记"]
    OWN --> THREAD["线程日志、配对环境、静态 TLS 视图<br/>继续按各自线程期限存活"]
```

## 函数控制流交接图

图按设计职责给出函数边界。环境切换安装目标执行模式、独立栈和线程环境后，从目标真实调用流程继续；函数正常返回与现场安装分别标明。“runtime_execute 内部循环”是本函数职责，不是另一执行入口。已有 HOST 帧直接恢复；新真实线程首次受管 NX 的建立过程见[首次线程接入](thread.md#首次线程接入与资源回收)。

### 执行调用与内层退出

```mermaid
flowchart TD
    ENTRY["uc_emu_start"] --> CORE["uc_emu_start_internal<br/>原 UC 参数、停止条件、计时线程"]
    CORE --> EXEC["HOST：runtime_execute(uc)<br/>使用 TLS 中本线程唯一 Uc"]
    EXEC --> VM["Unicorn 内层执行、用户 hooks"]
    VM -->|真实 Windows 页面访问| ACCESS["GUEST 完成本次实际读写；正常完成后交回内层调用点"]
    ACCESS -->|Windows 最终未处理| UNHANDLED
    VM --> REASON{"实际退出原因"}
    REASON -->|原生目标 / 系统调用| INPUT["HOST：准备原 GUEST 现场或实际 handler 调用点<br/>必要 ABI 适配仅用于已有 handler，日志只观察"]
    REASON -->|hook 未消费的仿真故障| FAULT["HOST：转换实际故障事实<br/>准备 Windows 记录与 GUEST 投递现场"]
    INPUT --> CAPTURE["准备完成后捕获 HOST 到唯一槽"]
    FAULT --> CAPTURE
    CAPTURE --> SWITCH["context_transfer：HOST → GUEST<br/>安装目标执行模式、现场及独立环境"]
    SWITCH --> GUEST["GUEST：真实目标函数 / 原系统调用 / 异常投递<br/>Windows 维护调用、返回及异常流程"]
    GUEST -->|系统实际返回| NEXT["GUEST：从实际调用点的下一条指令继续"]
    NEXT -->|进入受管代码| BACK
    GUEST -->|Windows callback 进入受管代码| BACK["受管 NX 保存 Windows 已捕获的必要现场<br/>context_transfer 直接恢复原 HOST 续行及环境"]
    BACK --> IMPORT["HOST：导入同一 Uc<br/>仅匹配真实返回时由 call_return 消费统一调用日志"]
    IMPORT -->|继续执行| VM
    GUEST -->|正常返回调用方| CALLER["GUEST 实际调用方取得必要来源现场<br/>同一次 GUEST → HOST 切换"]
    GUEST -->|系统到达未处理异常回调| UNHANDLED["runtime_unhandled_exception<br/>借用系统记录与故障现场<br/>同一次 GUEST → HOST 切换"]
    UNHANDLED --> NOTICE["HOST：合入故障现场、记录通知<br/>原 UC 错误通道取得 UC_ERR_EXCEPTION"]
    NOTICE --> RETURN
    CALLER --> RESULT["HOST：合入来源现场<br/>沿原调用分支消费结果"]
    RESULT --> RETURN
    REASON -->|原 UC 停止| RETURN["结束本次 HOST 现场有效期，保留 TLS Uc<br/>原 UC 收尾并等待计时线程结束，返回 uc_err"]
```

系统未处理回调将本次记录按值写入 win_exit.memory_fault，kind 置 UNHANDLED，并在既有 context_nx_* 槽保存故障 CPU 的有效组。同一次切换恢复 HOST 后，execute 消费记录及 CPU，写线程通知日志并设置 UC_ERR_EXCEPTION；不再投递、不保存系统指针、不结束在途 GUEST 帧。

CPU、访存与系统调用事件分别按所属契约生产事实；循环只消费实际结果，不把不同业务建立为不同切换协议。系统调用的原生执行与返回沿 Windows 流程，后端不保存按 SP 匹配的执行返回队列、不设置专用出口，也不把日志记录作为执行、栈恢复或续行选择的依据。正常返回与系统异常处理后的结果消费见[公开执行与返回](#公开执行与返回)。

### 真实 callback 与域内函数调用

```mermaid
flowchart TD
    API["GUEST：真实 Windows API / handler"] -->|Windows 调用受管 callback| NX["NX 保存实际必要现场<br/>同一 context_transfer 恢复 HOST"]
    NX --> CPU["HOST：导入 Uc，仿真 callback"]
    CPU -->|callback 离开受管代码| RETURN["准备 GUEST 续行与实际系统现场<br/>context_transfer 恢复其执行模式及独立环境"]
    RETURN --> API
```

普通数据处理、CPUID、region 发布和归档留在本次上下文，内部使用承载 ABI 的布局，外部调用按真实原型执行，不建立函数编号、参数包或 HOST 服务。callback 返回沿原 Windows 调用帧继续；切换不传函数编号、业务包或完成标记，不增加 leave/post/abandon 协议。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_init` 自有栈分配失败 | 返回 `UC_ERR_NOMEM` |
| 其它不可继续的内部资源失败 | 沿 [common 致命终止](../L1-common/trace.md#致命终止)处理，不包装为样本非法或成功 |
| `runtime_close` 实际失败 | 返回实际 `uc_err`，非 OK 保留实例；不报告关闭成功 |
| Python `close` 成功 | 返回 `None`，对象随后不可执行；不运行 finally、不修复样本、不回滚对象或真实内存 |
| 现场安装后未到达目标续行 | 恢复来源环境，在发现处写后端诊断日志并终止，见 [context 转移入口](context.md#转移入口声明) |
| 系统未处理异常回调 | 同一环境切换后经原 UC 错误通道返回 `UC_ERR_EXCEPTION`；不表示展开或调用已完成，pending 保留（[真实调用返回与异常](#真实调用返回与异常)） |
| 系统实际终止 | 沿 Windows/Wine 原行为，不承诺返回 Python |
| hook 内重入 `emu_start` / `run` | 不支持；不增加预检、错误码或外层执行状态保存恢复 |
| 线程资源回收 / 无公开调用方意外返回 | 见 [thread 的线程登记与回收](thread.md#线程登记与回收)：向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
