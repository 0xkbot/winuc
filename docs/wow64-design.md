# WoW64 跨模式执行：结构、接口与协作草案

本文描述 PE32 后端的 WoW64 跨模式扩展，供设计审阅。当前实现仍按[平台范围](architecture.md#平台范围)分别执行 x86 和 AMD64。Windows 自身的服务转换和异常分派见[系统机制参考](windows/wow64.md)。

WoW64 保留现有 x86 路径。进程初始化时解析本进程已加载的 **x64 ntdll**，为 WoW64 专用代码绑定系统入口、登记 x64 向量异常处理器（VEH），并把受监控的 NT 导出及服务号关联到 x64 签名和 handler。WoW64 专用 x64 代码独立实现，全部系统函数只取自这次解析的 x64 ntdll。独立 PE32+ 后端保持原构建和功能。

当前线程切换时，context 按**目标 CS 描述符**选择现场格式和 `NtContinue`。x86 HOST 和 x86 GUEST 使用 x86 入口，AMD64 GUEST 使用 x64 入口。64 位 `CONTEXT` 由后端静态 TLS 的 `wow64` 专属字段持有。每个真实线程仍只有 HOST 和 GUEST 两套上下文，同一 Uc 持有 GUEST 逻辑 CPU。

阅读顺序为[源码与头文件](#111-源码与头文件) → [初始化](#12-初始化与模块协作) → [TLS 与现场](#3-数据归属tls-与共享对象) → [NT 签名](#52-目标签名和签名图布局) → [异常交回](#104-输入保存交回和结果消费) → [按目标 CS 恢复](#105-按目标-cs-选择-ntcontinue)。

## 1. 目标和执行模型

PE32 Python、Unicorn 和普通后端代码继续以 x86 HOST 执行。同一 Uc 从 x86 创建，沿 GUEST 当前 CS 描述符及架构状态执行 x86 或 AMD64 指令。停止、继续和公开 context 保存恢复始终操作同一个逻辑 CPU。PE32 只承载本扩展所需的 WoW64 专用 AMD64 代码。

| 要素 | 决定的事情 | 权威来源 |
|---|---|---|
| HOST/GUEST 归属 | 当前推进谁的续行、独立栈和线程环境 | 既有 context 交接流程 |
| 真实 CPU 模式 | 当前机器码的译码、寄存器及实际寻址能力 | 真实 CS 描述符和架构状态 |
| GUEST 逻辑模式 | Unicorn 如何解释样本当前指令 | 同一 Uc 的 CS 描述符和架构状态 |
| 调用 ABI | 实参、返回值、寄存器和调用帧的交付方式 | 实际调用方、目标入口及其原型 |
| 对象布局 | 指针宽度、字段偏移和对齐 | 对象实际承载 ABI |

HOST 仿真 AMD64 指令时，硬件仍执行 x86 Unicorn；GUEST 的逻辑模式不是 HOST 调用方的 ABI。HOST 调用 AMD64 helper 仍属于 HOST，GUEST 自身远转移仍属于 GUEST。两者都不因改变代码模式而产生 HOST/GUEST 交接。

HOST/GUEST 是线程上下文的唯一划分，x86/AMD64 是各端内部实际执行和 ABI 的区别。普通调用按 ABI 自然使用寄存器及真实调用帧；后端不因这种调用额外保存、安装或恢复线程上下文。Unicorn 的指令执行、公开寄存器及 context 接口继续操作同一逻辑 CPU，不建立另一份后端寄存器副本。

x86 和 AMD64 延续当前端的 CPU 现场。远转移按处理器指令语义改变 CS、PC 等状态，不自动打包寄存器、转换函数参数或保存另一模式的环境。完整 GPR、XMM/YMM 高寄存器及 x87 状态保留在同一 Uc 中，不增加第二套逻辑 CPU。

WoW64 保留全部 x86 监控。AMD64 部分只对 x64 ntdll 中原有监控范围内的 NT 函数提供专用 handler、签名和日志，覆盖普通函数入口和直接 syscall。其他 64 位 DLL 的装载、通知和导出监控不在扩展范围内。原生 x64 后端继续保留原有完整能力。没有 handler、没有签名或索引未命中均不阻止执行，签名只服务观察和格式化。

## 2. 模式变化、函数调用与上下文切换

### 2.1 三类动作及其完成边界

| 动作 | 实际输入与消费者 | 完成边界 |
|---|---|---|
| CPU 模式变化 | 远转移或系统现场恢复消费目标 CS、PC 及相应架构状态 | CPU 到达目标指令；所属 HOST/GUEST 由原执行链决定 |
| 函数 ABI 适配 | 实际调用方与函数原型消费参数、栈、非易失寄存器及返回值 | 普通返回到本次调用帧；不返回的系统函数沿其原语义继续 |
| HOST/GUEST 上下文切换 | context 消费来源保存值及目标现场、独立栈和必要线程环境 | 到达目标端续行；之后的调用、返回和展开由实际 ABI 与系统承担 |

HOST 中的 x86 Unicorn 仿真 AMD64 指令时，实际 CPU 没有进入 AMD64 GUEST。HOST 为高地址访问调用 AMD64 helper，按本端实际函数 ABI 交接；GUEST 自身执行远转移也只推进同一逻辑 CPU。只有 HOST↔GUEST 才切换线程上下文，x86↔x64 不构成第三种线程上下文切换。

```mermaid
flowchart LR
    H32["HOST：x86 Python / Unicorn"] -->|x86 调用方负责 ABI 交接| H64["HOST：AMD64 helper"]
    H64 -->|返回原 x86 调用点| H32
    H64 -->|AMD64 调用方负责 ABI 交接| CACHE["HOST：x86 缓存函数"]
    CACHE -->|返回原 AMD64 调用点| H64
    H32 -.->|仿真指令，更新同一逻辑 CPU| U["同一 Uc：GUEST x86 / AMD64"]
    H32 -->|context：保存 HOST，安装 GUEST| G["GUEST：真实 Windows 调用链"]
    G -->|NX 等既有交回边界：保存 GUEST，恢复 HOST| H32
    G -->|样本远转移或实际函数调用| G
```

### 2.2 实际函数调用边界

**跨位数函数调用由调用方负责 ABI 交接。** 每个调用点按调用方与目标函数的实际 ABI 决定是否需要交接。同 ABI 直接调用。被调函数始终按自己的原型接收参数、保留寄存器并交付返回值，无需识别调用方位数。

| 调用方向 | 调用方发起交接的源码 | 正常返回 |
|---|---|---|
| x86 → x64 | `src/backend/runtime/wow64/wow64_x86.asm` | x86 调用方的交接代码接收 AMD64 返回值，回到原 x86 调用点 |
| x64 → x86 | `src/backend/runtime/wow64/wow64_x64.asm` | AMD64 调用方的交接代码接收 x86 返回值，回到原 AMD64 调用点 |

调用方负责一次完整交接，包括进入目标模式、按目标 ABI 调用以及正常返回后的收尾。汇编按实际执行位数分别编译。一次交接可以同时包含两个文件中的代码，目标模式下的落点仍属于发起方的这次调用。被调函数按本机 ABI 普通返回，返回过程不发起反方向的新调用。目标不返回或发生异常展开时，沿实际系统控制流继续。

#### 双向 ABI 交接代码

两个方向共用以下编排。汇编在构建时按具体原型展开。调用点确定目标符号、参数类型和位置、返回类型及清栈约定。交接代码只处理这些 ABI 差异，不查询 Uc、API 签名图或 handler，不接收运行期参数包，也不限定统一的参数个数。

```mermaid
sequenceDiagram
    participant C as 调用函数
    participant S as 调用方原模式代码
    participant T as 调用方目标模式落点
    participant F as 被调函数
    C->>S: 按原型交付实参
    S->>S: 保留调用方续用的寄存器和原栈位置
    S->>T: 沿本次调用帧进入目标模式
    T->>F: 按目标 ABI 交付参数并调用
    opt 目标正常返回
        F-->>T: 按目标 ABI 交付返回值
        T-->>S: 按清栈约定结束调用并回到原模式
        S-->>C: 恢复本帧保留值，按调用方 ABI 返回
    end
```

| 调用帧责任 | x86 调用 AMD64 | AMD64 调用 x86 |
|---|---|---|
| 发起与落点 | `wow64_x86.asm` 发起，`wow64_x64.asm` 执行 AMD64 落点 | `wow64_x64.asm` 发起，`wow64_x86.asm` 执行 x86 落点 |
| 参数位置 | 前四个整数或指针参数依次使用 RCX、RDX、R8、R9，后续参数从调用前的 `RSP+0x20` 起按 8 字节槽排列 | 按目标声明确定寄存器和栈位置。普通 x86 C 函数按 `__cdecl` 从右向左传栈参数，64 位整数仍占 8 字节 |
| 栈与寄存器 | 调用前 RSP 按 16 字节对齐，预留 32 字节 shadow space 及实际栈参数空间。保留 x86 调用方需跨调用保有的值 | x86 调用帧和被解引用的指针须能由 x86 寻址。交接代码保留 AMD64 调用方要求、而 x86 ABI 不保证保留的寄存器内容 |
| 正常返回 | 释放本次 AMD64 调用空间。64 位整数由 RAX 交给 x86 的 EDX:EAX | 按 x86 调用约定清栈。64 位整数由 EDX:EAX 交给 AMD64 的 RAX |

表中整数返回只适用于相应原型。窄整数按声明宽度消费，`void` 无返回值搬运。栈偏移以实际调用指令执行前为基准，AMD64 被调函数入口多出 8 字节返回地址，因此第 5 参数在入口处位于 `RSP+0x28`。依据见 [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)和 [__cdecl](https://learn.microsoft.com/en-us/cpp/cpp/cdecl)。

#### 交接代码的使用边界

| 实际场景 | 处理方式 |
|---|---|
| x86 HOST 调用 x86 后端函数或 x86 API | 直接使用原 x86 ABI |
| x86 HOST 调用 AMD64 访存函数 | x86 调用方通过 `wow64_x86.asm` 交接 |
| AMD64 HOST 访存函数调用 x86 缓存函数 | AMD64 调用方通过 `wow64_x64.asm` 交接，见[第 7.2 节](#72-调用链的完成与错误边界) |
| AMD64 helper 调用 AMD64 系统 API 或其他 AMD64 helper | 直接使用 AMD64 ABI，不绕回 PE32 入口 |
| AMD64 GUEST 调用 NT handler，handler 调用同 ABI 的原 NT 函数 | 保持原生调用链 |
| 系统 AMD64 异常分派调用 AMD64 VEH | 按系统交付的原型直接进入 |
| 原生 syscall 执行 | 消费原系统调用 ABI；只有转入不同 ABI 的 handler 时才适配对应差异 |
| GUEST 自身 x86/AMD64 远转移 | 执行样本原指令及其已有约定，不自动转换参数 |
| HOST/GUEST 交接 | context 恢复目标现场与环境；当前线程按目标 CS 选择恢复入口，具体函数调用仍按该处实际 ABI 连接 |

交接代码使用本次真实调用帧，保持当前 HOST/GUEST 归属，不借用系统 WoW64 工作栈，不增加备用栈或自动回切协议。AMD64 HOST 访存函数沿原 PE32 低地址栈调用 x86 缓存函数，x86 被调方可以寻址该调用帧。AMD64 GUEST 的 RSP 可以高于 4 GB，该路径的 handler 及系统依赖按 AMD64 ABI 直接连接。

参数声明区分对象地址和地址数值：PE32 对象指针按真实 32 位地址传入 AMD64；`gaddr_t` 地址值保留完整 64 位。句柄按具体 Windows 接口解释，伪句柄保留其约定值；不能把所有 32 位参数统一按无符号地址扩展。返回值也按真实原型交付，例如 NTSTATUS 保留系统状态，不能通过通用窄化规则处理。

需要判断 GUEST 当前模式时，查询同一 Uc，不保存持久模式副本：

```c
/* HOST 普通帧，只查询同一逻辑 CPU；不运行 Uc 或 hook，
 * 不改变 HOST/GUEST 归属。 */
bool uc_win_x86_is_amd64(uc_engine *uc);
```

ABI 适配只交付具体原型的参数、调用帧和返回值，不隐式调用 context、导出 Uc 或捕获现场。实际调用目标可以是 context 的现场转换或系统现场接口；这时转换、保存、安装是该显式操作本身的职责，适配入口不附带另一轮保存和恢复。`NtContinue`、Get/SetContext 的 CONTEXT 由实际调用方准备。HOST/GUEST 实际交接的位置和完整时序见 [context](modules/L2-runtime/context.md#线程上下文切换)。

### 2.3 一次执行的实际主线

```mermaid
sequenceDiagram
    participant H as x86 HOST 原执行帧
    participant U as 同一 Uc
    participant C as context / 后端 TLS.context 与 TLS.wow64
    participant G as GUEST 原 Windows 调用链
    H->>U: vm_start，按逻辑 CS 仿真
    U-->>H: 原生目标 / syscall / 未消费故障退出
    H->>H: 按实际模式选择监控，保存日志实参
    Note over H,U: 有 handler 只选择其入口；无 handler 保留原 PC 或服务号
    H->>C: 按 Uc 的目标 CS 导出 GUEST，捕获 x86 HOST 续行
    C->>C: 保存 HOST 环境，安装 GUEST 环境
    alt 目标为 x86 GUEST
        C->>G: x86 NtContinue，消费 TLS.context.guest_context
    else 目标为 AMD64 GUEST
        C->>G: x64 NtContinue，消费 TLS.wow64.context64
    end
    G->>G: 真实调用、callback、返回、异常搜索及展开
    G->>C: 受管入口触发 NX，对应 VEH 按来源格式保存有效组
    C->>C: landing 保存 GUEST 环境，安装 HOST 环境
    C->>H: x86 NtContinue，消费 TLS.context.host_context，回到原捕获点
    H->>U: context_guest_import 将本次来源有效组合入同一 Uc
    H->>H: call_return 观察实际返回
    H->>U: 继续同一逻辑 CPU
```

这条主线的三处边界不能互相替代：函数返回只推进 GUEST 真实调用链；NX 交回产生实际输入；HOST 恢复后才由原执行循环更新 Uc、观察返回及处理已有 UC hook。停止和继续沿该循环的原边界处理，不丢弃尚未返回的 Windows 帧或日志。WoW64 的 AMD64 扩展不增加未处理异常过滤器注册及对应通知路径；既有 x86 和原生 x64 后端保持原契约。

本端高地址 helper 不经过这条交接：x86 HOST 按具体原型进入 AMD64 实现，在原 HOST 栈形成实际调用帧，返回本次 x86 调用者。它不改 Uc 的 CS，不写 NX 输入，不捕获 HOST 续行，也不安装 GUEST 环境。真正的仿真故障投递以及需要 GUEST 环境的访问由 context 恢复 GUEST 后执行原固定调用点，不能用普通 HOST memcpy 替代。

原 `runtime_execute` 在仿真退出后按下表取得调用事实；表项是本次实际入口的 ABI 位置，不是另一套执行参数存储：

| 入口 | 索引与寄存器 | 栈参数锚点 | 日志返回边界 |
|---|---|---|---|
| x86 普通函数 | 原 x86 地址索引，按目标签名读取 | 原 ESP+4 | 原 ESP 处的 4 字节返回地址 |
| AMD64 普通 NT 函数 | AMD64 NT 地址索引，RCX/RDX/R8/R9 等按签名读取 | 原 RSP+0x28 | 原 RSP 处的 8 字节返回地址 |
| x86 syscall | 原 x86 服务号索引，原门及签名位置 | 保留现有 SYSENTER 的 EDX+8、INT 2E 的 EDX 规则 | 原 syscall 退出事实中的下一 PC |
| AMD64 syscall | AMD64 服务号索引，R10/RDX/R8/R9 | 原 RSP+0x28 | 原 syscall 退出事实中的下一 PC |

返回地址和参数读取经过实际地址宽度的 memory 路径，不使用 HOST `uintptr_t` 或 `sizeof(void *)` 决定 GUEST 字段宽度。索引未命中时不为无消费者的日志预读栈；原调用仍照常执行。

## 3. 数据归属、TLS 与共享对象

### 3.1 既有状态与共享元数据

`runtime_host_tls_t` 是 PE32 后端模块的静态 TLS。原 `context` 字段持有 x86 系统现场和 TEB32 保存值，`wow64` 字段持有 AMD64 系统现场和 TEB64 保存值。两者均随本线程的后端 TLS 定位。系统 WoW64 CPU area、系统 TLS 槽和样本的静态 TLS 表各有原用途，后端不借用它们存放 `CONTEXT`。

| 数据 | 所有者及使用方式 |
|---|---|
| GUEST 寄存器、段状态及当前逻辑模式 | 同一 Uc 持有，公开接口、监控及现场转换按需读写 |
| x86 HOST 续行 | `context.host_context` 由普通切出与暂停采集共用，恢复到原 HOST 调用帧或被中断指令 |
| GUEST 的 x86 / AMD64 系统表示 | `context.guest_context` / `wow64.context64` 按本次安装目标或实际交回来源择一使用，另一槽的旧内容无消费者 |
| NX 有效组及扩展特性 | `context.guest_source_flags` 和 `guest_source_xstate` 只描述本次实际来源，HOST 导入后结束使用 |
| 后端线程记录、唯一 Uc 引用 | thread 持有身份记录，TLS.record 定位该记录 |
| x86 模块索引与 AMD64 NT 索引 | PE32 HOST 的 API 模块分别维护，签名图按目标 ABI 生成 |
| call 记录 | 两种 ABI 的调用共用本线程的 HOST 日志栈 |
| region 表及读者计数 | PE32 region 所有者维护，AMD64 读侧借用同一份 |
| 系统 TEB、TLS/FLS 根、WoW64 CPU area 和转换帧 | Windows/Wine 继续管理 |

x64 OBJ 需要访问 PE32 元数据时，使用对象实际字段宽度及偏移。PE32 TLS 模块索引、外层记录指针和 TLS 表项继续按 PE32 布局读取，不能重编译整份结构后按 x64 指针布局解引用。低地址 PE32 对象在 AMD64 中可被寻址，不意味着其指针字段变成 8 字节。

固定入口优先传入本次具体操作所需的实参；确需取得线程身份时，通过既有 TLS 定位。Uc、线程记录、call、region 和策略状态都不因代码由 AMD64 编译而复制。R12–R15 属于 GUEST 可使用的寄存器，不能作为跨 GUEST 执行后仍成立的后端定位。

### 3.2 唯一 HOST 槽与实际续行

普通 HOST 续行在 x86 调用点捕获。`context.host_context` 使用 PE32 SDK 的 `CONTEXT`，保存目标 CS、返回 PC/SP、ABI 非易失现场及浮点控制。AMD64 GUEST 交回时，恢复的仍是这个 x86 调用点。WoW64 专用函数的正常 ABI 返回不写 HOST 槽。

固定 Wine 的 x86 服务转换还实际消费 R13、R14。进入 AMD64 GUEST 前，context 将 HOST 自己的这两个值保存在 `wow64` 字段，回到 x86 系统调用路径前恢复。它们补充 x86 系统格式未表示的续行值，不能取自样本或 NX 输入。

Suspend 的来源是被中断的真实 HOST 指令，系统采集覆盖该指令续行所需现场及调试组，不以普通调用 ABI 的保存范围缩减。Resume 只消费同一 HOST 槽，不把暂停时安装到真实线程的 GUEST 值反向覆盖 Uc。

```mermaid
flowchart LR
    TLS["PE32 后端静态 TLS"] --> C["context"]
    TLS --> W["wow64"]
    C --> H["host_context · x86"]
    HC["HOST 调用点 / 已暂停 HOST"] -->|捕获或系统采集| H
    H -->|恢复原续行| HOST["x86 HOST"]
    W --> R["固定 Wine 的 host_r13 / host_r14"]
    HC -->|进入 AMD64 GUEST 前保存| R
    R -->|恢复 x86 服务转换所需值| HOST
    C --> X["guest_context · x86"]
    W --> A["context64 · AMD64"]
    U["同一 Uc"] -->|目标 x86| X
    U -->|目标 AMD64| A
    N["系统 NX 来源"] -->|x86 VEH 保存| X
    N -->|AMD64 VEH 保存| A
    X -->|x86 来源有效组| U
    A -->|AMD64 来源有效组| U
```

### 3.3 TEB 视图与环境消费

TEB32/TEB64 是同一真实线程的系统视图，不分别对应 HOST/GUEST。context 保持每端必要环境值的唯一所有权；ABI 适配不保存或安装这些值。实际字段访问与仿真改道共同使用所属视图的地址、宽度及偏移：

| 实际消费者 | 视图与字段 | 保存、安装和仿真消费 |
|---|---|---|
| x86 普通代码及 x86 SEH | TEB32：4 字节栈地址、4 字节错误值及 ExceptionList | context 在来源有效时保存，恢复该端所需环境时安装；仿真访问按 TEB32 字段改道 |
| AMD64 普通代码、系统调用及展开 | TEB64：8 字节栈地址、4 字节错误值 | context 在来源有效时保存，恢复该端所需环境时安装；仿真访问按 TEB64 字段改道 |
| 后端线程元数据 | PE32 后端模块静态 TLS | AMD64 经实际 TEB 关系定位 TEB32，再读 4 字节系统表项及 PE32 字段，不更换系统 TLS 根 |
| 样本静态 TLS 寻址 | PE32 样本固定表及 TEB32 根字段 | 保留原 4 字节表项；TEB64 系统根不指向该表 |

字段范围沿 context 的栈边界、DeallocationStack、GuaranteedStackBytes、LastError、LastStatus 和 x86 SEH 契约，不复制整个 TEB，也不交接 x64 ExceptionList、系统 TLS/FLS 根或 CPU area。相同字段名不能证明两种视图中的值可以合并；每次交接明确来源字段、目标字段及实际消费者，完整布局归 context。两种视图的环境保存与恢复都属于同一次 `context_transfer`，不因多访问一个视图形成第二次切换。

下列声明归 WoW64 的 PE32 编译单元。`CONTEXT` 在此表示 x86 SDK 类型。`context64` 是 PE32 可寻址的借用指针，所指的 AMD64 `CONTEXT` 及其扩展区只由 WoW64 专用 AMD64 代码按 SDK 布局访问。段描述符类型只服务平台事实和同一 Uc 的段缓存。

```c
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;

/* context 保存的必要字段值，不是 SDK TEB 镜像，也不持有系统栈。 */
typedef struct context_teb32_values {
    uint32_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
    uint32_t exception_list;
} context_teb32_values_t;

typedef struct context_teb64_values {
    gaddr_t stack_base, stack_limit, deallocation_stack;
    uint32_t guaranteed_stack, last_error, last_status;
} context_teb64_values_t;

/* PE32 后端内嵌的环境。两块 x86 存储分别保存 HOST 和 GUEST。
 * allocation 为分配基址，context 借用 SDK 在该块内定位的地址。 */
typedef struct context_thread_env {
    context_teb32_values_t host_teb32, guest_teb32;
    void *host_allocation;
    CONTEXT *host_context;
    void *guest_allocation;
    CONTEXT *guest_context;
    DWORD guest_source_flags;
    uint64_t guest_source_xstate;
} context_thread_env_t;

/* 后端 TLS 的 WoW64 专属字段。context64 在 allocation64 内，
 * 容量包含 AMD64 SDK 的对齐和扩展区要求。 */
typedef struct context_wow64 {
    void *allocation64;
    void *context64;
    context_teb64_values_t host_teb64, guest_teb64;
    uint64_t host_r13, host_r14;
} context_wow64_t;

/* PE32 thread 唯一定义。AMD64 按 PE32 字段宽度和实际偏移定位。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;
    runtime_thread_record_t *record;
    runtime_tls_view_t runtime_tls_view;
    gaddr_t runtime_thread_host_stack_allocation;
    context_thread_env_t context;
    context_wow64_t wow64;
    call_state_t call;
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

`runtime_thread_record_t`、`runtime_tls_view_t` 和 `call_state_t` 沿用 thread 与 call 的定义。初始化线程由 `context_init` 调用 `context_env_prepare`，后续线程在后端 `DLL_THREAD_ATTACH` 准备本线程存储。PE32 context 取得和归还各块内存。x86 槽用本位数 SDK 初始化，`wow64_context_prepare` 在 `allocation64` 内定位 AMD64 现场并交付 `context64`。这些存储在第一次受管 NX 前已可用。准备存储不采集现场、不创建 Uc，身份配对及首次执行仍在 VEH 外进行。

```mermaid
flowchart LR
    INIT["context_init / DLL_THREAD_ATTACH"] --> PREP["context_env_prepare"]
    PREP --> X["TLS.context<br/>host_allocation / guest_allocation"]
    PREP --> W["TLS.wow64.allocation64"]
    W -->|wow64_context_prepare| A["TLS.wow64.context64"]
    X -->|借用两个 x86 SDK 地址| USE["context 切换 / 对应 VEH"]
    A -->|借用 AMD64 SDK 地址| USE
    USE -->|线程退出，消费者结束| FREE["context 按分配基址归还存储"]
```

Uc 关闭不释放线程存储。线程退出时 context 归还三个分配基址，SDK 定位地址随所属存储失效。`context` 和 `wow64` 内嵌在同一 TLS 块中，随该块回收。原生 x64 后端保持自身布局。

`context_env_open` 在真实线程接入时保存来源端环境，另一端新栈的边界由取得栈的所有者交付。两种 TEB 视图按实际字段分别保存和安装。系统原生工作栈归系统，TEB64 的栈值不能由 TEB32 的值扩宽得到。首次接入见第 10.4 节。

真实 `environment_save/install` 以及 `runtime_redirect_read/write` 一起迁移以上字段。仿真改道按实际线性地址落在哪个 TEB 字段选择对象，不按当前 CS 选择整套 TEB；因此 AMD64 代码显式访问 TEB32 时仍读写其 4 字节字段。TLS/FLS 根及未纳入环境隔离的字节沿原系统存储消费。

NX 来源从 VEH 保存至 HOST 导入 Uc 期间有效。x86 VEH 写 `context.guest_context`，AMD64 VEH 写 `wow64.context64`，分别保留本次来源的 `ContextFlags` 和 XSTATE 有效特性。HOST 按生产接口交付的体系及有效组读取对应槽。x86 输入未表示的高位保留 Uc 原值。FXSAVE/x87 的语义转换归 context，两种 SDK 对象之间不作指针强转。

## 4. AMD64 OBJ、SDK 接口和构建

### 4.1 WoW64 专用实现与系统入口

WoW64 的 AMD64 异常入口、现场转换、高地址访存、NT handler 及其必要依赖由扩展独立实现。PE32 构建只连接这些专用 AMD64 OBJ，不编入原生 PE32+ 后端的模块或依赖其构建产物。PE32 继续持有 Uc、线程记录、监控索引、签名元数据及 call 记录。保持这些对象的唯一所有者和原有行为，也保持原生 x64 后端的独立性。

进程初始化时，`loader_backend_init` 调用 `wow64_ntdll_init` 定位系统已加载的 x64 ntdll，解析所需导出。WoW64 专用代码在 AMD64 模式下使用的所有系统函数都取自这一映像。各模块在初始化期间绑定自己的入口，运行期直接使用绑定结果。x86 路径继续使用本位数系统入口，包含恢复 x86 目标的 32 位 `NtContinue`。

```c
/* wow64/wow64.h，PE32 HOST 进程初始化调用一次，非 VEH、无项目锁。
 * 返回时 x64 ntdll 入口及专用 AMD64 代码的展开信息可用。
 * 实际失败在取得方沿初始化诊断边界终止。 */
void wow64_ntdll_init(void);
```

| 消费者 | x64 ntdll 解析结果的用途 |
|---|---|
| context 与 exception | 初始化扩展现场、登记 AMD64 VEH、投递异常、恢复 AMD64 目标 |
| API 与 call | 由 NT 导出取得原函数地址及服务号，关联构建期生成的 x64 目标签名 |
| memory、线程控制、归档和 trace | 完成实际 VM、线程、文件、计时和终止操作 |
| 展开 | 在专用 AMD64 代码使用前登记其函数表 |

上述系统支持入口与样本监控范围分开。绑定一个 Rtl 支持函数不会自动将它加入样本 NT 监控索引。

### 4.2 承载、重定位和展开

WoW64 专用 AMD64 OBJ 和 PE32 普通对象分别按实际 ABI 编译。跨 ABI 的固定入口只适配实际原型。AMD64 内部调用和系统对 AMD64 VEH 的回调直接使用 AMD64 ABI。

COFF 承载转换处理实际节、符号、重定位及 `.pdata/.xdata` 引用，仅修改 Machine 字段不能完成连接。函数表 RVA 按实际原生代码基址解释，原生展开信息在代码进入前登记；代码和展开信息的使用期覆盖所有实际消费者。不能把所有原生入口都当作无调用帧的 leaf 函数。

构建按实际 COFF 重定位解释 addend 和目标符号，包括 `REL32_n` 的位移差异、RVA 引用及展开记录引用。编译器引入的内存操作、栈探测及异常处理依赖也必须满足 AMD64 ABI。由 WoW64 专用代码提供本地实现，所需系统函数仅绑定 x64 ntdll 的实际导出。PE32 CRT/IAT 中的同名符号不能供 AMD64 直接调用。

入口定位、展开登记及服务号解析的实际失败由取得方沿初始化失败边界处理。绑定流程不复制 NT 存根，不提供任意目标调用器，也不装载其他 x64 DLL。初始化顺序见[第 12 节](#12-初始化与模块协作)。

### 4.3 Windows 代码可借鉴的边界

依据 Microsoft `wow64cpu.dll 10.0.22621.2506` 的既有观察，平台和版本见 [Windows 机制总览](windows.md#平台与版本依据)。下列 RVA 只定位该版本，不作为可调用公共 ABI：

| 系统代码 | 可借鉴的责任边界 |
|---|---|
| `+0x7000 → +0x7009` | 远转移进入 AMD64，本身不要求应用准备完整 CPU 保存包 |
| `+0x1650` 原生执行帧与 `+0x1779` 服务准备 | 真实调用帧维护服务所需状态；系统私有栈交换不能推导成每次模式转移都要另存线程环境 |
| `+0x1687–+0x16BB`、`+0x16BE–+0x1777` | 普通服务返回和 reset 恢复有不同消费者，不复制其私有快慢恢复器 |
| `BTCpuResetToConsistentState +0x1D90` | 原故障现场与改写后的交接现场分开消费，不能将后者当作原 GUEST |

这条 Windows WoW64 异常路径使用自己的线程专有保存区，由系统 TLS 定位。Microsoft 的 [WOW64_CONTEXT 说明](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-wow64_context) 明确记录：Vista 至 Windows 8.1 等所列版本的 TLS 槽 1 持有结构指针，结构内偏移 4 是 WOW64_CONTEXT，并注明后续版本可能变化。它描述系统拥有的 x86 保存区，不是应用可借用的通用原生 CONTEXT 存储。

对本稿核对的 Windows 11 模块，`BTCpuResetToConsistentState` 的实际读写为：

1. 从系统传入的原生 CONTEXT 读取 `SegCs`；该版本只有 `0x23` 来源进入 x86 转换分支，其他来源直接返回。不能把这个版本的选择子值硬编码为项目的模式判据。
2. 经 `gs:[0x30]` 取得原生 TEB，从其 `+0x1488` 读取系统 TLS 槽中的 CPU area 指针，再由 `RtlWow64GetCpuAreaInfo` 取得该保存区的实际字段位置。
3. 调用 `RtlpWow64CtxFromAmd64` 将有效 x86 现场写入保存区，再改写供系统继续分派使用的原生工作现场。后续 filter 和系统展开沿原调用帧进入 x86 分派，完整机制见 [WoW64 异常往返](windows/wow64.md#硬件异常的原生准备与展开)。

上述保存区服务系统的 x86 异常转换，不能据此为本项目 ABI 适配增加线程结构或现场缓存。同版本 `+0x1779` 保存的是本次系统服务的 x86 续行，随后调用原生服务并沿 `+0x167F` 的返回流程消费；这些动作属于真实系统调用和 ABI 责任，不使 x86/AMD64 成为两套 WinUc 线程上下文。我方只有 HOST/GUEST 切换使用自己的 TLS 环境系统槽；系统 CPU area 仍归 Windows，不借用它，也不另建一份通用 CPU 传输结构。

固定 Wine 自带的异常桥也按来源模式区分：`BTCpuResetToConsistentState` 对原生 AMD64 来源直接返回，对 x86 来源转换并更新 CPU area；`Wow64PrepareForException` 另按其真实原生工作栈流程处理分派数据。这里以项目实际源码及补丁为依据，不将 Wine 的实现细节当作 Windows 私有布局证明。

系统工作栈、CPU area、私有寄存器约定及返回帧属于系统流程。WinUc 保持真实调用、callback、异常搜索与展开，不照搬这些私有状态。固定 Wine 从项目补丁及实际构建入口分析，不以其他版本的上游实现替代依据。

### 4.4 历史实现的使用范围与 WinUc 恢复职责

Git 提交 `0c643ff` 中的 `src/backend_del/` 保留了旧跨模式实现。它混合了模式变化、函数 ABI 和线程上下文交接，不能按旧调用层次迁移。只按当前消费者借鉴局部机制：

| 历史位置 | 可借鉴的具体动作 | 当前归属 |
|---|---|---|
| `context_wow64.c` 的 TEB/TLS 访问 | 从原生 TEB 定位 TEB32，读取 PE32 TLS 表项和字段 | thread/context 的实际寻址 |
| `context_native_x64.asm` | SDK 现场读写、实际调用帧 PC/SP 修正、原生展开声明 | 原 context 捕获及实际 ABI 调用点 |
| `common_access.c` 与 AMD64 编译选项 | 在实际 AMD64 复制帧中使用局部 SEH，按原接口返回结果 | 公开 UC 内存访问边界 |
| `pack-native-object.ps1` 与构建规则 | 节、符号、重定位转换及动态函数表登记 | 当前 AMD64 OBJ 构建 |
| NT handler 与 region 读侧 | 根据对象实际布局访问同一份状态 | WoW64 专用实现与 PE32 元数据所有者 |

旧的 `runtime_execution_t`、HOST64 bridge、通用参数调用包、借用系统转换工作栈、辅助异常 PC 改写和主动展开不属于上述局部机制；它们的旧消费者不能作为当前方案增加状态或协议的理由。旧 `__ptr64` 对象布局也不替代本稿的 PE32 原生布局及实际偏移访问。

WinUc 的 context 负责在 HOST/GUEST 交接时恢复目标端的执行模式、PC、SP 和线程环境。[固定 Wine](guide.md#wine-构建与运行) 的 `dlls/ntdll/unix/signal_x86_64.c` 中，`signal_set_full_context` 经 `NtSetContextThread` 安装 AMD64 控制组时，写入 PC、SP 和 EFlags，未将输入的 `SegCs/SegSs` 写入系统调用返回帧。因此不能仅凭传入的 CS 认定已恢复到 x86。交接以实际到达目标续行为准。Wine 保留自身的 WoW64 系统转换和异常桥，构建不为 WinUc 改写其返回帧。

## 5. AMD64 NT handler、签名与统一日志

### 5.1 只登记原生 NT 函数

x86 沿用现有完整模块和 API 登记。`api_init` 调用 `wow64_api_init`，消费初始化前段已经解析的 x64 ntdll 导出。它为受监控的 NT 函数建立 AMD64 地址索引，由实际服务入口取得编号建立 AMD64 syscall 索引，并关联各入口对应的签名和 WoW64 专用 handler。普通调用和直接 syscall 进入同一 NT 业务主体。扩展不遍历其他 x64 DLL，也不登记其装卸通知。

PE32 HOST 持有 AMD64 NT 元数据。两种 ABI 的普通项和 syscall 项复用原 `api_export_t`、`api_export_define_t`、`api_export_module_t`，各自索引负责区分查询空间。现有 `target/hook` 是 `uintptr_t`，不能表示高地址原生目标；仅将这两类实际代码地址数值改为 `gaddr_t`。名称、签名、定义引用和数组仍使用 PE32 原生指针，不另建 WoW64 同义类型。完整拟议布局为：

```c
/* HOST 所有者定义；普通项保留原导出元数据，syscall 项 ordinal/rva 为 0。
 * target 为本索引的真实地址或完整 EAX；服务号 0 有效。
 * hook 只作目标地址安装，不经 PE32 函数指针执行 AMD64 代码。 */
typedef struct api_export {
    const char *name;
    uint32_t ordinal;
    uint32_t rva;
    gaddr_t target;
    gaddr_t hook;
    const api_signature_t *signature;
} api_export_t;

/* 普通 NT 定义和 syscall 定义分别登记，指向各自查询项。
 * 原函数地址始终从普通定义的 function->target 取得。 */
typedef struct api_export_define {
    const char *name;
    gaddr_t hook;
    const api_signature_t *signature;
    api_export_t *function;
} api_export_define_t;

typedef struct api_export_module {
    const wchar_t *name;
    api_export_define_t *exports;
    uint64_t count;
} api_export_module_t;
```

原 x86 登记与查询也使用以上布局，地址数值扩宽不改变其 ABI、监控范围或对象指针宽度。AMD64 NT 的登记表同样由 PE32 编译持有，AMD64 handler 的原函数引用按该布局访问；不再把 AMD64 编译出的定义数组当成 PE32 定义数组。NT 导出别名和同一 API 的 handler 共用规则沿原 [API](modules/L2-runtime/api.md) 及 [handler](modules/L2-runtime/handler/handler.md#定位) 处理。

HOST 初始化及查询接口使用 PE32 ABI：

```c
/* HOST 初始化，非 VEH、无项目锁。消费已解析的 x64 ntdll 导出及
 * WoW64 的 AMD64 NT 签名。实际入口读取失败沿原初始化边界处理。
 * 索引和定义随后端存活，不登记其他 AMD64 DLL 的装卸。 */
void wow64_api_init(void);

/* HOST、非 VEH；返回上述 NT 元数据的进程期借用。
 * 未命中只表示不在该 NT 监控索引内，不限制原执行。 */
const api_export_t *wow64_api_match(gaddr_t target);
const api_export_t *wow64_api_match_syscall(uint32_t number);

/* 初始化帧读取实际 AMD64 NT 服务入口编号，不执行或改写目标。
 * 实际解析失败沿原失败边界，不推测相邻服务或版本。 */
static uint32_t wow64_syscall_number(gaddr_t target);
```

`wow64/wow64_api.c` 实现以上接口。`wow64/wow64.h` 向 `api/api.c` 声明 `wow64_api_init`，向执行循环声明两个查询接口。`wow64_syscall_number` 只在 `wow64_api.c` 内使用。查询结果借用进程期元数据，运行时按 GUEST 当前模式选择对应索引，不重新定位模块或解析导出。

### 5.2 目标签名和签名图布局

构建期按[签名生成器](modules/L2-runtime/api.md#签名生成器)的 SDK/Clang 规则，为 WoW64 单独生成 AMD64 NT 签名。x86 仍生成完整签名集。两份图都由 PE32 HOST 作为只读元数据持有，沿用 `api_signature_t` 和[签名图类型](modules/L2-runtime/api.md#签名图与查询)。AMD64 图以目标 ABI 描述 8 字节指针、结构偏移、参数和返回位置，图内节点链接使用 PE32 指针。生成过程无需原生 x64 后端的代码或签名表。

```mermaid
flowchart LR
    SDK["构建期 SDK / Clang<br/>AMD64 NT 原型与 ABI 位置"] --> SIG["PE32 持有的 x64 签名图"]
    DLL["初始化时解析的 x64 ntdll"] --> EX["真实 NT 导出地址"]
    EX --> NUM["实际服务号"]
    EX --> REG["wow64_api_init<br/>分别关联普通入口与 syscall 定义"]
    NUM --> REG
    SIG --> REG
    REG --> MATCH["执行时按地址或完整 EAX 查询"]
    MATCH --> CALL["call_prepare 保存原始实参"]
    CALL -->|实际返回| RET["call_return 按登记签名打印参数与结果"]
```

ntdll 提供入口和编号，函数原型来自构建期签名图。签名只服务取值和格式化。缺少签名时保留名称日志及已有 handler 干预，未覆盖 syscall 不新增日志。原生 x64 后端继续生成自身完整的签名集。

### 5.3 直接读取同一 Uc，共用 call 栈

当前 [call 接口](modules/L2-runtime/api.md#调用准备与日志)借用 runtime 已有的 CPU 传输值。本方案将其现场参数改为同一 Uc，按实际签名读取必要寄存器和参数；两种查询结果进入同一个 `call_prepare`，不增加 `wow64_call_prepare`：

```c
/* HOST、非 VEH、无项目锁，输入借用至返回；私有分配和日志可阻塞。
 * function 为已选定 ABI 索引的查询结果；有 hook 时在同一 Uc 设置实际目标 PC。
 * stack/syscall/return_pc 只供日志取值及返回观察，不构造执行参数。
 * 不运行样本、不安装系统现场，不因签名缺席而取消执行。 */
void call_prepare(call_state_t *state, uc_engine *uc,
    const api_export_t *function, gaddr_t stack,
    bool syscall, gaddr_t return_pc);

/* 同样在 HOST 调用；从同一 Uc 读取返回 PC 及签名需要的实际结果。
 * 按保存记录观察两种 ABI 的真实返回，未匹配时保留在途记录。 */
void call_return(call_state_t *state, uc_engine *uc);
```

两处原接口及内部按 ABI 取值的消费者一起迁移，不保留旧 CPU 参数版本或新增转发函数。call.c 的本次取值对象仅借用 Uc，不是现场副本：

```c
/* call.c 文件私有，本次取值有效，不进入 TLS 或待返回记录。 */
typedef struct abi_source {
    uc_engine *uc;
    gaddr_t stack;
    bool syscall;
} abi_source_t;
```

两种模式、普通调用与 syscall 都使用原 call 栈，其完整布局保留为：

```c
typedef struct call_pending {
    char *name;
    const api_signature_t *signature;
    uint8_t *arguments;
    gaddr_t return_pc;
    gaddr_t result_address;
} call_pending_t;

typedef struct call_state {
    call_pending_t *pending;
    uint64_t pending_count;
    uint64_t pending_capacity;
} call_state_t;
```

call 持有名称、原始实参值及指针地址，不在入口解引用指针目标；实际返回时统一格式化参数和结果，void 返回同样记录。签名图借用进程期只读元数据；记录自有存储由 call 在消费或 Uc 关闭时释放。

日志按记录中的目标签名解释返回值，不能仅凭返回点当前模式重解释已有记录。停止、执行返回、callback、展开及未处理异常通知不自动表示调用完成，不清除在途日志。`return_pc` 只服务日志匹配，不控制栈恢复或执行续行。

### 5.4 WoW64 专用 AMD64 NT handler

WoW64 为监控范围内的 NT 函数独立实现 AMD64 handler。普通 NT 调用和直接 syscall 的实际参数差异由各自入口处理，同一 API 只有一个业务主体。原函数地址取自初始化时用 x64 ntdll 绑定的普通定义。handler 的其他系统依赖也只使用同次解析的 x64 ntdll 入口。

AMD64 代码读取 PE32 定义及索引时，按对象实际字段偏移、4 字节指针字段和完整地址字段访问。

仅梳理这些 NT handler 实际依赖的线程、Uc、region、缓存、日志和策略状态，沿原所有者访问，不复制状态或扩大成全部 x64 handler 的移植工程。WMI、DXGI 及其他 DLL 的 AMD64 handler 不属于 WoW64 本次范围；原 x86 和原生 x64 后端的能力继续保留。

这些依赖需要交付实际调用边界，不能只把 handler 自身编译成 AMD64 后链接同名 PE32 函数：

| 实际路径 | 必须接通的协作 |
|---|---|
| NT 分配、保护、映射与释放 | 原调用返回后，在实际完成范围更新同一 region，并由原完成点发布 cache 失效；第 8 节的无锁读侧不代替这些写者 |
| NT 线程控制 | 按实际原型调用系统，成功后定位同一线程记录和 Uc；Suspend/Resume 消费同一 context HOST 槽及环境 |
| NT 时间、硬件与反调试 | 读取并按既有规则更新同一策略状态，输出对象按 AMD64 目标 SDK 布局解释 |
| NT 写入归档 | 保持原 handler 调用帧中的归档和资源收尾，以完整地址读取源内容，文件操作直接进入原生 NT 入口 |
| 干预日志和后端诊断 | 专用格式化代码消费 AMD64 变参，借用原日志状态，通过已绑定的 x64 ntdll 入口输出 |

依赖的 AMD64 代码随 WoW64 专用单元构建。全局状态仍由 PE32 所有者唯一定义，并按实际布局访问。AMD64 handler、归档和诊断在本次真实 GUEST 帧内直接调用同 ABI 的原生系统入口，其栈可以位于高地址。原 HOST 的低地址栈不参与这些调用，不增加 `context_call_host`、owner 调用包或另一个 HOST 执行层。元数据同步继续归原模块叶锁；共享存储及原生输出参数按以下实际消费者交付。

### 5.5 共享存储与原生系统资源

共享对象的布局和所有权不随分配代码的 ABI 改变。原来只由 PE32 服务取得和归还的对象继续使用 `common_alloc/free` 及原私有堆。region 表、缓存事件等需要由两种 ABI 取得或归还的对象，按对象类别将全部取得和释放调用迁移到同一共享资源接口；不在同一类对象中混用私有堆和虚拟内存。这些 PE32 元数据的容量及字段偏移由 PE32 编译单元交付，AMD64 不能用自身的 `sizeof` 重新决定。第 3 节的后端 TLS 由 PE32 定义。现场存储由 PE32 context 取得和归还，AMD64 代码只借用其中的 64 位现场，容量由 x64 ntdll 的布局查询给出。

拟议接口归 common，分别按实际调用方 ABI 编译，PE32 与 AMD64 符号由构建规则区分：

```c
/* common 唯一定义；PE32 common_init 从本进程 GetSystemInfo 的
 * lpMaximumApplicationAddress 保存，初始化后只读，两种 ABI 共同借用。
 * 是共享存储的实际最高结束地址，不是 GUEST 地址上限。 */
extern gaddr_t common_shared_address_limit;

/* HOST/GUEST 普通帧，非 VEH、无项目锁；可阻塞于系统分配。
 * size 是对象按其实际承载布局计算的完整容量，SDK 槽使用系统要求容量。
 * 返回零初始化的自有存储，由取得方持有或按所属模块移交所有权；
 * 两种 ABI 均以 common_shared_free 归还。失败在本入口沿 common 致命边界处理。 */
void *common_shared_alloc(uint64_t size);

/* HOST/GUEST 普通帧，非 VEH、无项目锁；归还上述取得的存储。
 * allocation 是原分配基址；调用方已结束该对象的实际消费者。
 * 接口只接受 common_shared_alloc 取得的对象，实际释放失败沿 common。 */
void common_shared_free(void *allocation);
```

`common_shared_alloc` 使用本 ABI 的 `NtAllocateVirtualMemoryEx`，在本次调用帧用 SDK `MEM_ADDRESS_REQUIREMENTS` 和 `MEM_EXTENDED_PARAMETER` 传入 `common_shared_address_limit`，以 `MEM_RESERVE | MEM_COMMIT` 取得存储。地址约束在系统分配时生效；返回的整个区间可由 PE32 寻址，AMD64 使用相同低地址。新提交页提供零初始化内容。释放使用本 ABI 的 `NtFreeVirtualMemory`，原基址、零大小和 `MEM_RELEASE` 交给系统。两种调用链消费同一系统分配，不建立第二个私有堆、分配来源标签或运行期选路。

地址要求结构描述最高可接受的结束地址，依据见 [MEM_ADDRESS_REQUIREMENTS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-mem_address_requirements) 和 [MEM_EXTENDED_PARAMETER](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-mem_extended_parameter)。固定 Wine 的实际 `dlls/ntdll/unix/virtual.c` 中 `NtAllocateVirtualMemoryEx` 读取该参数并传给 `allocate_virtual_memory`；WoW64 的参数转换归原系统入口。这里采用地址要求参数，不依赖两种 ABI 对 `ZeroBits` 的不同解释。

```mermaid
flowchart LR
    P32["PE32 原所有者"] -->|原有单端对象| HEAP["common_alloc/free<br/>原 PE32 私有堆"]
    P32 -->|需要跨 ABI 取得或归还的对象| SHARED["common_shared_alloc<br/>本 ABI 的 NtAllocateVirtualMemoryEx"]
    P64["AMD64 handler / 元数据写者"] --> SHARED
    SHARED -->|实际地址范围参数| BLOCK["低地址存储<br/>对象实际承载布局"]
    BLOCK -->|按原模块交付所有权及借用期限| OWNER["唯一对象所有者"]
    OWNER -->|所有消费者结束后| FREE["common_shared_free<br/>本 ABI 的 NtFreeVirtualMemory"]
```

region 表的写者取得新表并发布，读侧结束借用后由原 region 回收点释放旧表；缓存事件由发布者取得，原 cache 回收点释放。共享分配不改变这些消费者、叶锁或完成边界。按对象分配虚拟内存会增加地址空间占用和系统调用次数，因此仅迁移实际存在跨 ABI 分配释放的对象类别；纯 PE32 对象保留原分配方式。

AMD64 归档及 trace 的系统依赖按下表连接原生 ntdll，原函数继续持有本次任务及资源收尾：

| 消费者 | 实际原生依赖与结果消费 |
|---|---|
| 归档路径与目录 | 按原路径语义准备原生 SDK 对象；目录使用 `NtCreateFile` 的 `FILE_OPEN_IF` 和 `FILE_DIRECTORY_FILE`，文件使用 `FILE_OVERWRITE_IF`、`FILE_NON_DIRECTORY_FILE` 及同步文件选项，保持原共享访问语义 |
| 归档写入与关闭 | 以完整地址读取源内容到本帧归档缓冲；`NtWriteFile` 使用该缓冲及本帧原生 `IO_STATUS_BLOCK`，保持原分段、同步完成及实际写入结果；`NtClose` 在原真实帧及 `finally` 归还句柄 |
| 归档临时存储 | 本函数通过原生 VM 入口取得和归还，仅由 AMD64 消费的对象可以位于高地址，不写入 PE32 指针字段 |
| 干预日志与诊断 | WoW64 专用格式化代码，消费本 ABI 的 `va_list`；读取同一 PE32 TLS 中已有日志句柄，以原生 `NtWriteFile` 输出 |
| 计时、线程标识与致命终止 | 原生 `NtQueryPerformanceCounter`、实际 TEB64 线程标识和 `NtTerminateProcess`，保留原输出及致命边界 |

原生 SDK 输出对象由实际 AMD64 调用帧持有，系统指针不先缩为 PE32 指针。路径转换如由原生 Rtl 入口取得存储，沿该入口配套的原生释放函数归还。归档的 NTSTATUS、写入长度和资源失败由原归档边界处理；trace 保持原日志输出契约，不增加失败处理、重试或备用输出。相同句柄引用真实系统对象，参数扩展仍按实际接口解释伪句柄与普通句柄。

## 6. syscall 的识别、干预与实际执行

syscall 处理读取同一 Uc 当前 CS 的描述符状态，选择 x86 或 AMD64 的服务号索引，再以完整 EAX 查询。服务号数值不编码后端可通用使用的 ABI 标志，同值编号不能跨索引解释。两个索引分别从本进程实际 x86/AMD64 ntdll 的 NT 服务入口解析，不硬编码、不按导出序号、地址排序或相邻入口推算。

普通 x86 NT API 继续沿系统 WoW64 参数转换。样本自行进入 AMD64 后直接 syscall，系统按原生 ABI 解释其服务号、寄存器、SP 和所指对象；后端不自动把 x86 服务号或对象转成 AMD64 形式，也不为参数增加权限或格式预查。

AMD64 syscall 的首四参数来自 R10、RDX、R8、R9，后续参数从原 RSP+0x28 开始；普通 AMD64 函数入口第一参数来自 RCX。日志按实际入口取值；转入不同 ABI 的 handler 时，只在已有具体入口适配差异，进入同一业务主体。签名不参与构造执行参数。

有 handler 时执行原有模拟、重定向或结果改写；无 handler 时保留原服务号和参数交系统。无签名、索引未命中均不能拒绝、跳过或默认成无参调用。普通函数与 syscall 共用 call 记录和实际 GUEST 调用链，不增加固定 gate、专用执行返回队列或按 SP 选择续行的协议。

无 handler 的 syscall 按实际模式交系统执行。系统实际返回后仍属于 GUEST；到达既有 NX 等交回边界时，由 context 恢复原 HOST 续行。该恢复属于 HOST/GUEST 上下文切换，与函数 ABI 转换无关。

## 7. 高地址访存与公开 UC 内存

### 7.1 固定操作入口

以下是 PE32 调用方使用的具体入口，在 ABI 不一致处连接 WoW64 专用 AMD64 实现；AMD64 调用方直接使用相同 ABI 的实现，不绕回 PE32。地址及长度保留完整数值，输出对象由实际调用帧持有。

```c
/* HOST 系统区间查询，非 VEH、无项目锁；输出直接使用 SDK 类型。
 * 返回连续同属性系统区间的原查询结果和状态，由既有内存接口边界消费。 */
NTSTATUS wow64_query_memory(gaddr_t address,
    MEMORY_BASIC_INFORMATION64 *information);

/* HOST 已按既有访问语义确定的普通可访问内容，执行实际 memcpy。
 * bytes 为 PE32 调用帧可访问的缓冲；内部取址错误不返回默认内容。
 * 不能以此替代 GUEST 的 guard/NOACCESS 访问或公开 UC 的错误处理。 */
void wow64_memory_read(gaddr_t address, void *bytes, uint64_t size);
void wow64_memory_write(gaddr_t address, const void *bytes, uint64_t size);

/* 公开 UC 内存的原 runtime_mem_access 完整处理单元，见第 7.2 节。
 * HOST、非 VEH、无项目锁；uc/bytes 是本次借用的 PE32 对象。
 * prot/write、分段推进、局部 SEH、finally 和返回值保留原契约。
 * 实际 AMD64 处理体按 PE32 布局访问 uc，依赖连接随所属 memory 交付。 */
uc_err wow64_mem_access(uc_engine *uc, uint64_t address, uint32_t prot,
    void *bytes, uint64_t size, bool write);

/* HOST Windows VM 操作，非 VEH、无项目锁。
 * base/size 是本次系统调用的完整输入输出，不是 PE32 指针槽镜像。
 * 返回原状态；实际完成后的 region、归属与缓存发布由 memory 处理。 */
NTSTATUS wow64_allocate_memory(gaddr_t *base, uint64_t *size,
    DWORD allocation_type, DWORD protection);
NTSTATUS wow64_protect_memory(gaddr_t *base, uint64_t *size,
    DWORD protection, DWORD *old_protection);
NTSTATUS wow64_free_memory(gaddr_t *base, uint64_t *size, DWORD free_type);
NTSTATUS wow64_flush_instruction_cache(gaddr_t base, uint64_t size);

/* memory 既有值类型，compare/value 为输入，observed 为实际旧值。
 * 16 字节消费 lo/hi，小宽度消费相应低位，不持有目标地址。 */
typedef struct runtime_atomic_value {
    uint64_t lo;
    uint64_t hi;
} runtime_atomic_value_t;

/* HOST 普通直接 CAS 的实际 ABI 入口，非 VEH、无项目锁。
 * size 为 1/2/4/8/16，页面访问条件沿既有 TLB 语义，不另作预查。
 * compare/value/observed 仅本次借用；处理器决定提交及 observed。
 * 本入口不运行 Uc、不切换 HOST/GUEST。 */
void wow64_atomic_cmpxchg(gaddr_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed);
```

普通 HOST 高地址读取只需要实际寻址能力及必要 ABI 适配。`wow64_mem_access` 是 PE32 公共内存路径连接 WoW64 专用 AMD64 访存实现的固定边界，和 void 复制入口承担不同的实际结果契约，不能互相替代。GUEST 实际访问需要哪个环境及何时交接，由既有 [access](modules/L2-runtime/memory/access.md) 和 [atomic](modules/L2-runtime/memory/atomic.md) 契约决定；沿原 runtime 入口实施，不增加一套 WoW64 的 GUEST 访问转发接口。进入 AMD64 GUEST 后，实际访存和 CAS 直接调用同 ABI 的原生实现，不绕回上述 PE32 入口。

### 7.2 调用链的完成与错误边界

高地址查询接入 [uc_memory 的区间访问视图](modules/L2-runtime/memory/uc_memory.md#区间访问视图)：`runtime_memory_query` 取得连续同属性系统区间，与 `region_access_segment` 的 managed/current_x 范围及 TEB/KUSER 改道边界取交集，按值交付 `runtime_memory_view_t`。高地址入口提供实际系统查询结果，组合与分类仍由原 memory 所有者完成，不另建 WoW64 区间缓存。TLB 按页安装，`CPUIOTLBEntry.win_size/win_fetch` 只交付本次填充结果；地址和连续长度均保留完整数值。

| 消费者 | 必须保留的行为 |
|---|---|
| 高地址取指和代码读取 | 查询、复制、PC 和译码地址均不截断 |
| 软件 TLB 与 JIT 寻址 | 按连续区间消费、按页安装；HOST 指针不能表示的地址进入实际原生路径，不构造截断后的 addend |
| 指令读写及向量访问 | 同语义跨页保留原地址和宽度，遇不同语义才分段；保留原 hook 范围及部分完成语义，内部片段不重复通知 |
| 原子 RMW | 保持完整 CAS 和实际提交结果，16 字节不拆成低宽度非原子操作 |
| `uc_mem_*` / `uc_vmem_*` | 保留权限、错误结果、已完成前缀及保护恢复语义 |
| 映射、改权、解除映射和关闭 | 在 Windows 实际完成后由原 memory 所有者发布 region 和缓存变化 |
| 日志读取 AMD64 指针目标 | 按目标签名布局及完整地址读取，不先转为 PE32 uintptr_t |
| TEB32/TEB64 仿真访问 | 按实际视图及字段宽度改道，不把同名字段混为同一对象 |

UC 判定的仿真故障先交原 hook；实际 GUEST 访问的 guard、NOACCESS、栈增长及异常继续由 Windows/Wine 处理。公开 UC 内存接口仍在其原结果边界处理，不以 void memcpy 入口吞掉失败；不截获 GUEST 原生异常后改写、重放同一次访问。具体职责见 [memory](modules/L2-runtime/memory/memory.md)。

公开高地址读写沿原 `runtime_mem_access` 的完整处理单元接入：实际 AMD64 复制在 AMD64 局部 SEH 中执行，复制结果交回原 UC 返回点；临时改权在本次真实处理帧的 `finally` 中归还。PE32 外层的 SEH 不作为 AMD64 故障的处理边界。区间推进、失败段读输出、可能部分写入的失效及缓存刷新仍沿原契约，不新增通用故障对象、异常重投递或失败后重放。PE32 入口只在实际函数 ABI 边界适配，本次操作始终属于 HOST，不运行 Uc 或 hook，也不因此切换到 GUEST。第 7.1 节的 void 读写入口只用于其注释限定的普通可访问内容。

同一条 HOST 调用链可以包含两个独立的跨位数调用。PE32 访存调用方通过 `wow64_x86.asm` 调用 AMD64 访存函数。该函数需要调用 PE32 缓存接口时，它成为新的调用方，通过 `wow64_x64.asm` 完成反向调用。缓存函数先返回 AMD64 访存调用点，访存函数完成后再返回最初的 x86 调用点。缓存接口保持原型。

```c
/* 原 memory/cache 接口；AMD64 HOST 处理体的调用只适配其实际 ABI。
 * 无项目锁，不进入 GUEST，不增加 CPU 保存或上下文切换。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
void runtime_cache_sync(uc_engine *uc);
```

构建连接这些固定原型的实际调用边界，不增加任意目标入口。此处低地址 HOST 栈的条件来自 PE32 调用链，不能推广到 AMD64 GUEST 的高地址栈；NT handler 的写侧和资源依赖仍按第 5.4 节分别落实。

同一次访问只合并 rw、fetch、redirect 相同的连续区间，具体消费见 [access 的同属性跨页访问](modules/L2-runtime/memory/access.md#同属性跨页访问)。hook 或 GUEST 往返后结束旧视图有效期；实际访问正常完成直接交付结果，后续访问或 hook 重试重新取得当前区间。代码页成员、SMC 与 watchpoint 保持页级消费，停止后不触碰下一指令；内存变更仍由实际完成点发布失效并在所属 HOST 同步，见 [cache 的页面与执行边界](modules/L2-runtime/memory/cache.md#页面与执行边界)。

静态 TLS 样本寻址表保持样本 PE32 的实际索引和 4 字节表项，只供原仿真 TEB 寻址改道。进入 AMD64 不另建样本表、不安装到 TEB64，也不替换系统 TLS 根。

## 8. region 的 AMD64 读侧

当前 [region 契约](modules/L2-runtime/memory/region.md#受管范围类型)将表类型、根、读者计数、回收链及叶锁留在 region.c 文件私有范围，其他模块通过协作入口按值查询。本方案为 AMD64 VEH 增加同一不可变表的原生读者，只放开读取根及登记读者所需的定位符号；叶锁与回收链继续私有，所有者仍为 PE32 region.c。以下为拟议的 PE32 布局及共享声明，须同步纳入 region 与 [runtime 源码声明归属](modules/L2-runtime/runtime.md#源码声明归属)，不表示当前已存在这些外部符号：

```c
typedef struct region_info {
    gaddr_t base;
    uint64_t size;
    bool current_x;
    bool allocation_x;
    bool host_x;
} region_info_t;

typedef struct region_table {
    uint64_t count;
    struct region_table *retired_next;
    region_info_t blocks[];
} region_table_t;

/* 唯一对象由 PE32 region.c 定义；仅放开实际原生读者需要的定位符号。 */
extern _Atomic(region_table_t *) region_current_table;
extern _Atomic(uint64_t) region_readers;
```

这些声明归 PE32 所有者，AMD64 单元连接同名字节标号，使用 PE32 生成的字段偏移和宽度读取根与块，不按自身结构布局解引用。读取以顺序一致的原子操作先登记读者，再加载根和不可变块，按值复制查询结果后结束借用；原子宽度及顺序与原写者一致，表借用不跨 UC 执行、guest 回调或 HOST/GUEST 切换。

VEH 不等待写者、不取得叶锁、不分配或复制 region 表。PE32 写者仍在读者归零后回收旧表，不增加第二套计数、快照或 ready 状态。所有者、发布和回收见 [region](modules/L2-runtime/memory/region.md)。

## 9. Unicorn 动态模式及公开接口

完整 16 项整数/向量寄存器由同一 Uc 持有。[有效组合并规则](modules/L2-runtime/context.md#现场导出导入与-host-续行捕获)继续保留 x86 系统输入未表示的高位状态。上下文切换直接在同一 Uc 与 TLS 中按格式选定的 `context.guest_context` 或 `wow64.context64`之间转换，删除通用 CPU 传输结构及整份 get/set 接口。日志及普通状态操作读取同一 Uc，ABI 适配不采集逻辑 CPU。

Unicorn 改动沿实际消费者展开，不能仅扩大某个传输结构或改写初始 `uc->mode`：

1. 保留同一 Uc 的 x86 创建方式；样本执行远转移、写入 CS 或导入实际现场时，按真实描述符及系统交付状态实时进入对应模式。`runtime_x86_platform_t` 继续交付创建时的实际平台事实；另一模式的描述符及 TEB 寻址按真实进入路径取得，不另建 AMD64 寄存器初态或模式副本。
2. 远转移、CS 写入及实际现场导入更新段缓存和执行标志；译码、取指和指令语义使用当前模式。
3. 逐处区分 `uc->mode` 的创建配置用途与当前模式用途，不用全局改写配置代替架构状态。
4. 公开寄存器接口访问完整 GPR、XMM/YMM 高寄存器、x87 及实际段状态，不因 UC_MODE_32 初态裁掉高寄存器。
5. `emu_start` 的 begin/until、退出地址及 PC 读写保持接口所需完整宽度，并按当前执行语义消费。
6. Unicorn 自身 context 保存恢复包含同一 CPU 的完整寄存器、模式相关状态及其拥有的描述符存储，恢复后沿该现场继续；不依赖已失效的临时对象指针。
7. x86 系统输入仅合入其实际有效字段，缺席高位状态保留 Uc 原值，不能从系统转换后的临时硬件寄存器补造。

`run` 按本次同一 Uc 当前逻辑模式准备参数；入口地址本身不用于推测函数 ABI，也不自动改变 CS。需要按另一模式启动时，脚本先按公开寄存器/context 契约准备该模式及现场。装载与执行分开，构造不提前调用映像入口、初始 TLS callback 或 DllMain。Python 始终操作同一 Uc，不增加会话、RPC 或另一套执行控制模型。

交接期间 HOST 的续行值由[唯一 HOST 槽及其补充字段](#32-唯一-host-槽与实际续行)保存。GUEST 的寄存器来自同一 Uc 或本次真实来源。普通 ABI 调用只承担本次调用的寄存器保留责任。

## 10. 原生现场、异常与同一次上下文交接

### 10.1 x64 异常登记与处理范围

`context_init` 保留 x86 VEH 登记，并通过初始化时解析的 x64 ntdll 中的 `RtlAddVectoredExceptionHandler` 在 AMD64 异常链登记 WoW64 专用 VEH。两条链分别使用本 ABI 的回调、登记句柄及系统现场。首次受管 NX 前，线程上的两种 GUEST 现场存储均已准备。登记失败由 context 沿原初始化失败边界处理。

| 实际来源 | 处理与交付 |
|---|---|
| x86 NX | 原 x86 VEH 按归属条件保存 x86 现场，进入 x86 landing |
| AMD64 NX | WoW64 专用 AMD64 VEH 按同一归属条件保存 AMD64 现场，进入 AMD64 landing |
| 其他原生异常 | 交所属 Windows/Wine 分派链继续搜索和展开 |
| Uc 未消费的仿真故障 | HOST 按故障发生时的 GUEST 模式准备记录和故障现场，GUEST 按对应 ABI 投递。AMD64 路径使用已绑定的 x64 ntdll `NtRaiseException` |
| 系统 callback | 沿实际 GUEST 调用帧进入。受管入口由对应 VEH 交回，恢复 GUEST 后沿原调用帧继续 |

`runtime_exception_init` 继续负责既有 x86 未处理异常通知。新增的 x64 VEH 服务 NX 交回，不为 WoW64 另行注册 x64 `SetUnhandledExceptionFilter`。原生 PE32+ 后端的异常处理范围保持不变。

### 10.2 PE32 调用方需要的具体接口

以下是确有 PE32 调用者的固定边界。它们连接具体 AMD64 SDK 操作，不接受通用操作号或任意函数地址；AMD64 调用者直接调用同 ABI 实现。原 `context_init`、`runtime_exception_init` 继续由所属模块组织初始化，不再增加包办入口定位、布局、NX 和异常的 `wow64_init`，也不建立第二个异常初始化总入口。

```c
/* PE32 context 的 x86 SDK 容量、有效组与扩展特性。 */
extern uint64_t g_context_size;
extern DWORD g_context_flags;
extern uint64_t g_context_xstate;

/* WoW64 专用 AMD64 现场的布局参数，由 context 初始化取得。
 * 两种容量均以字节计，包含 SDK 要求的对齐余量。 */
extern uint64_t g_wow64_context_size;
extern DWORD g_wow64_context_flags;
extern uint64_t g_wow64_context_xstate;

/* 原线程初始化边界，非 VEH、无项目锁。准备 TLS.context 的 x86 槽和
 * TLS.wow64 的 AMD64 存储。不采集寄存器、不创建 Uc、不执行样本。
 * 分配及 SDK 初始化失败沿已有 common 诊断边界处理。 */
void context_env_prepare(void);

/* 线程初始化时调用，storage 容量为 g_wow64_context_size。
 * 调用原生 RtlInitializeExtendedContext2，在本帧用 SDK CONTEXT_EX
 * 定位 legacy CONTEXT，再将其低地址写入 PE32 的 *target。
 * target 与 storage 的起始地址不假定相同；不能向 void ** 写 8 字节。
 * flags/xstate 属于原生安装表示。无分配、无 Uc 操作，返回实际 NTSTATUS。 */
NTSTATUS wow64_context_prepare(void *storage, DWORD flags,
    uint64_t xstate, void **target);

/* 仅当目标 CS 对应 AMD64 时，由 PE32 context 调用。
 * target 借用 TLS.wow64.context64，按 AMD64 ABI 调用已绑定的
 * x64 ntdll!NtContinue。成功到目标续行，失败返回实际 NTSTATUS。 */
NTSTATUS wow64_continue(const void *target);

/* AMD64 系统格式的真实采集与安装，调用者保持目标暂停及生命周期。
 * 存储由 context 提供并准备；返回原 NTSTATUS，不预查句柄权限。
 * 原生采集与安装消费 AMD64 SDK 格式；x86 的 WOW64_CONTEXT 请求
 * 沿其真实接口解释，不能只按目标 CS 替换系统入口或强转存储。 */
NTSTATUS wow64_get_thread_context(HANDLE thread, void *target);
NTSTATUS wow64_set_thread_context(HANDLE thread, const void *source);
```

`wow64_continue` 是 PE32 调用方在 `wow64_x86.asm` 中使用的固定 ABI 交接入口，目标为 AMD64 `NtContinue`。x86 目标沿 x86 `NtContinue` 路径恢复。两者均用 `alert=FALSE`，入口选择及完成边界见[第 10.5 节](#105-按目标-cs-选择-ntcontinue)。

`g_context_size` 仍由 x86 SDK 查询取得。`g_wow64_context_size` 由初始化时绑定的 x64 ntdll `RtlGetExtendedContextLength2` 给出。`wow64_context_prepare` 使用同一映像的 `RtlInitializeExtendedContext2`。两种格式分别取得容量及定位地址。异常投递与 Get/Set 的 SDK 参数缓冲由各自调用帧持有，不占用在途现场槽。大小查询失败沿初始化边界处理，布局初始化失败由取得存储的所有者处理。

PE32 直接读写 `context.host_context->ContextFlags`，在恢复消费后清零。该字段只表达本次 HOST 捕获的有效组。

调试寄存器继续在原线程控制的 Get/Set/Suspend 转换处按实际 SDK 字段处理，不保留独立的 `wow64_debug_read/write` 字段服务或中转数组。原 context 的 CPU/系统格式转换已有这些实际消费者，应随完整转换单元适配。

下列 PE32 接口在切换前按目标 CS 选择 SDK 表示。`target_amd64` 是本次目标 CS 描述符的判定结果，只在当前调用中传递。

```c
typedef struct runtime_thread_record runtime_thread_record_t;

/* 捕获原 x86 HOST 调用点，out 为 TLS.context.host_context。
 * PC/SP 指向捕获点的真实续行，恢复后可从该调用点再次返回。 */
void context_host_capture(CONTEXT *out) __attribute__((returns_twice));

/* thread 定位目标真实线程的 TLS。to_guest 选择执行归属，
 * target_amd64 选择本次目标 CS 对应的现场与安装入口。
 * 当前线程安装成功到目标续行，失败先恢复来源环境再诊断终止。
 * 已暂停目标安装成功仍保持挂起，同步和生命周期归调用方。 */
void context_transfer(runtime_thread_record_t *thread,
    bool to_guest, bool target_amd64);

/* 按目标 CS 将同一 Uc 导出至本次选定的 SDK 存储。
 * out 借用 x86 guest_context、AMD64 context64 或故障参数缓冲。
 * 只写请求的有效组，不运行 Uc 或 hook。 */
void context_guest_export(uc_engine *uc, void *out);

/* 原 NX 的上下文切换输入保存，系统 source 仅在实际生产者借用期有效。
 * x86 和 AMD64 各自由本 ABI 的生产者写同格式的 TLS 槽，
 * 同时保存 guest_source_flags/xstate；x86 输入不补造缺席高位。
 * 不访问 Uc、不分配、不持项目锁，不能保留原系统指针。 */
void context_guest_save(const void *source, DWORD flags, uint64_t xstate);

/* 恢复 HOST 后或首次 HOST 接入时，直接将 TLS GUEST 槽导入同一 Uc。
 * 仅合入保存的来源有效组；x86 输入未表示的高位保持 Uc 原值。
 * 完成后结束本次来源借用，不修改真实线程寄存器、不运行 Uc 或 hook。
 * 普通交接不改写 Uc 的虚拟调试组。 */
void context_guest_import(uc_engine *uc);
```

`context_guest_save` 在各自 ABI 下接收本次异常来源，AMD64 生产者直接消费系统指针。`context_guest_import` 根据本次来源有效组中的体系信息选择相同格式的槽，在 HOST 中将有效组合入同一 Uc。原通用 CPU read/write 及全量 state get/set 接口随调用方迁移一起删除。

Unicorn 集成直接转换自身实际字段与真实 SDK 输入输出，接口分别按实际 SDK ABI 编译，构建连接对应符号。这里的 SDK 参数对象可以是环境系统槽或原 Get/Set 的调用参数；布局由该接口编译使用的 SDK 类型确定，不按目标 CS 或 flags 猜测 C 对象布局：

```c
/* 本编译 ABI 的 SDK CONTEXT 输入输出；只访问同一 Uc 的逻辑 CPU。
 * get 写 out 所请求的组；set 按来源 flags/xstate 合入有效组，保留其余。
 * x86 来源只覆盖实际表示的低 8 项，不把缺席高位写入 Uc。
 * 无分配、项目锁、样本或 hook 执行；跨线程使用由样本维持同步和寿命。 */
void uc_win_x86_context_get(uc_engine *uc, CONTEXT *out);
void uc_win_x86_context_set(uc_engine *uc, const CONTEXT *source,
    DWORD flags, uint64_t xstate);
```

HOST/GUEST 切换的 export/import 调用对应的 SDK 转换实现；thread Get/Set 在自身实际 SDK 边界使用相同转换算法，直接读写目标唯一 Uc，不借用或改写目标在途 GUEST 保存槽。Get/Set 原调用及来源请求组仍按原线程控制契约处理。loader 参数准备、调用日志、返回观察及普通状态读写只读写所需 Uc 寄存器，不为此构造整份现场，也不安装真实线程上下文。

PE32 传递的槽地址指向可寻址的存储。高地址异常指针只在 AMD64 生产者的借用期内消费。AMD64 实现通过已解析的 x64 ntdll Rtl 入口初始化和复制 SDK 现场，按 PE32 字段宽度回填定位地址。读取 Uc 时使用 PE32 编译单元交付的实际字段偏移及宽度。

### 10.3 系统实际调用的原生入口

以下原型属于 WoW64 专用 AMD64 编译单元。构建时与 PE32 同名符号分开连接。系统按 AMD64 ABI 调用 VEH，PE32 初始化调用点只为登记操作适配实际 ABI。

```c
/* WoW64 专用 VEH。info 仅本次借用，VEH 内不分配、不运行 Uc。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
bool context_veh_register(void);

/* AMD64 VEH 外落点，按 PE32 元数据定位，交回原 x86 HOST。 */
void context_landing(void);
__declspec(noreturn) void context_first_landing(void);

/* 实际 AMD64 GUEST 帧，调用已绑定的 x64 ntdll!NtRaiseException。
 * 系统接受后沿原异常流程继续，实际返回沿原失败边界记录并终止。 */
__declspec(noreturn) void runtime_exception_raise(
    EXCEPTION_RECORD *record, CONTEXT *fault, BOOLEAN first);

/* 原异常及访存调用点，保留原实际 ABI 和返回语义。 */
__declspec(noreturn) void __fastcall context_exception_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_access_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
__declspec(noreturn) void __fastcall context_atomic_call(
    const uintptr_t *arguments, uintptr_t origin_pc);
```

HOST 的故障转换沿原函数调整接口，直接更新同一 Uc，不再交付整份 CPU 中间结构：

```c
/* runtime_exception_facts_t 沿 runtime 原定义，只在本次调用借用。
 * HOST、非 VEH、无项目锁；读取实际模式和必要寄存器，填写 SDK 记录，
 * 将转换接受的 PC 调整直接写入同一 Uc。返回值表示是否首次机会，非成功标志。 */
bool runtime_exception_convert(uc_engine *uc,
    const runtime_exception_facts_t *fault, EXCEPTION_RECORD64 *exception);
```

`context_exception_call` 的参数是原异常调用帧已持有的三个实参，使用该 AMD64 入口实际消费的 8 字节字段，不指向 PE32 本机字数组，也不形成通用调用包。`runtime_exception_raise` 承担系统实际返回后的致命边界，无需再套一层返回状态函数。断点与其它仿真故障均使用同一 Uc 的实际生产事实准备输入，不应用初始化探测得到的 PC 偏移。

PE32 生产这些原固定 GUEST 调用点的实参时，分别使用 3 项、5 项、5 项的 `uint64_t` 本帧数组：异常为 record/fault/first；访问为 address/size/write/value/result；原子为 address/size/compare/value/observed。低地址对象指针转成完整实参值，GUEST 地址和 value 保留原宽度。这些数组只在实际 HOST 调用帧存活期内借用，直接由对应汇编入口消费，不加函数目标、操作号、参数数量或回切字段。源 GUEST 为 x86 时，仍使用原 x86 入口实际要求的字段排列；不能只扩大原 `uintptr_t` 数组后继续交给 x86 汇编。

原生 VEH 只在分派期间借用系统交付的 `EXCEPTION_POINTERS`。仅认领的 NX 需要将故障现场写入对应的 GUEST 槽，其他异常沿系统分派链继续。

### 10.4 输入保存、交回和结果消费

两种 VEH 都只在系统分派的借用期内读原始现场。满足[我方 NX 归属条件](modules/L2-runtime/context.md#nx-交接)后，`context_guest_save` 把有效组写入与来源相同格式的 TLS 槽，再将系统续行改至对应 landing。x86 故障经过系统 WoW64 转换时产生的 AMD64 工作现场由系统消费，不能作为 AMD64 GUEST 来源导入。

```mermaid
flowchart TD
    X["x86 VEH"] -->|保存 x86 现场| XC["TLS.context.guest_context"]
    A["WoW64 AMD64 VEH"] -->|保存 AMD64 现场| AC["TLS.wow64.context64"]
    XC --> XL["x86 landing"]
    AC --> AL["AMD64 landing"]
    XL --> H{"已有 HOST 续行？"}
    AL --> H
    H -->|有| R["context_transfer 恢复 x86 HOST"]
    H -->|首次接入| F["context_first_landing 在 VEH 外建立配对和 HOST 栈"]
    F --> T["context_transfer 进入 x86 runtime_thread_entry"]
    T --> NEW["创建本线程唯一 Uc"]
    NEW --> I["context_guest_import 按来源有效组导入"]
    R --> I
    I --> U["同一 Uc 继续仿真"]
```

首次接入时，`context_first_landing` 在 `context.host_context` 准备 x86 HOST 入口。即使首次来源是 AMD64，创建 Uc 也沿原 x86 入口，随后由真实来源确定 GUEST 逻辑模式。已配对线程恢复原捕获点。两种情况都在 HOST 取得本次输入后结束该来源的有效期。

下一次进入 GUEST 时，根据同一 Uc 当前的目标 CS 重新选槽并导出。上次 NX 来源的格式不限制新目标。实际 callback、异常搜索、恢复和展开归 Windows/Wine，交回本身不结束在途调用，也不清除待返回日志。

### 10.5 按目标 CS 选择 NtContinue

当前线程的恢复入口由**目标续行**决定。进入 GUEST 时读取同一 Uc 的目标 CS 描述符，回 HOST 时使用保存的 HOST 续行，首次接入使用已准备的 x86 HOST 入口。按[代码段属性](windows/wow64.md#处理器如何执行两种代码)区分 x86 兼容模式（`CS.L=0, CS.D=1`）与 AMD64（`CS.L=1`）。`SegCs` 保存选择子，模式位属于描述符。判断不依赖固定选择子数值、来源位数或地址高低。

| 目标续行 | 本线程 TLS 中的输入 | 实际恢复入口 |
|---|---|---|
| x86 HOST，含从 AMD64 NX 交回 | `context.host_context`，x86 CONTEXT | 32 位 ntdll 的 `NtContinue` |
| x86 GUEST | `context.guest_context`，x86 CONTEXT | 32 位 ntdll 的 `NtContinue` |
| AMD64 GUEST | `wow64.context64`，AMD64 CONTEXT | 初始化解析的 64 位 ntdll 的 `NtContinue` |

```mermaid
flowchart TD
    H["恢复 HOST<br/>保存的 x86 续行或首次入口"] --> MODE
    G["恢复 GUEST<br/>同一 Uc 的目标 CS"] --> MODE
    MODE{"目标 CS 描述符"} -->|x86| X["准备 x86 CONTEXT 与 32 位入口"]
    MODE -->|AMD64| A["准备 TLS.wow64.context64 与 64 位入口"]
    X --> TRANSFER["context_transfer<br/>保存来源环境，安装目标环境"]
    A --> TRANSFER
    TRANSFER -->|x86 调用 x86| N32["x86 ntdll!NtContinue"]
    TRANSFER -->|AMD64 调用 x86| A64["AMD64 调用方<br/>wow64_x64.asm"]
    A64 --> X86["x86 调用落点<br/>wow64_x86.asm"]
    X86 --> N32
    TRANSFER -->|x86 调用 AMD64| A32["x86 调用方<br/>wow64_x86.asm"]
    A32 --> X64["AMD64 调用落点<br/>wow64_x64.asm"]
    X64 --> N64["x64 ntdll!NtContinue"]
    N32 -->|成功| C32["x86 HOST 或 GUEST 续行"]
    N64 -->|成功| C64["AMD64 GUEST 续行"]
    N32 -->|实际失败| RESTORE["恢复来源环境"]
    N64 -->|实际失败| RESTORE
    RESTORE --> FATAL["common_failure_fatal"]
```

目标 CS 决定选用哪个 `NtContinue`，实际调用方的 ABI 决定由谁完成[函数调用交接](#22-实际函数调用边界)。例如，AMD64 GUEST 触发受管 NX 时，AMD64 VEH 把来源保存在 `wow64.context64`。landing 交回 x86 HOST，AMD64 调用方通过 `wow64_x64.asm` 交接到 x86 调用点，按 x86 ABI 调用 32 位 `NtContinue`，消费 `context.host_context`。调用帧须能由 x86 寻址，不能截断 AMD64 GUEST 的高地址栈指针。x86 入口之后的[系统转换](windows/wow64.md#恢复现场与-callback-边界)归 Windows/Wine。固定 Wine 的返回帧边界见[第 4.4 节](#44-历史实现的使用范围与-winuc-恢复职责)。

环境安装前准备好目标现场、入口及实际调用帧。限制窗口从 `environment_install` 安装目标环境开始，到调用 `NtContinue` 为止，其间只进行必要字段操作和该入口所需的 ABI 交接。成功时控制流直接到达目标续行，不执行普通函数的返回收尾。若 `NtContinue` 实际返回，交接代码将 NTSTATUS 交回调用方，由 `context_transfer` 先恢复来源环境，再按[致命终止](modules/L1-common/trace.md#致命终止)处理。

已暂停目标继续使用对应线程现场接口采集和安装，由 `context_transfer` 交接环境。安装成功仍保持挂起，Resume 恢复同一 HOST 槽后调用原系统入口。该流程不调用当前线程的 `NtContinue`。

## 11. 模块与接口归属

### 11.1 源码与头文件

WoW64 扩展的手写源码、头文件和汇编统一放在 `src/backend/runtime/wow64/`，归 L2 runtime。下表确定实施时的文件名、编译 ABI 和职责。所有文件只服务 PE32 的 WoW64 构建，原生 PE32+ 后端不编入这些文件。

| 文件 | 编译或使用方 | 负责的内容 |
|---|---|---|
| `wow64.h` | PE32 | 交付 `context_wow64_t`、AMD64 现场布局参数及 PE32 调用方使用的初始化、索引查询、现场和内存接口 |
| `wow64_x64.h` | AMD64 | 交付专用 AMD64 编译单元之间使用的 x64 ntdll 入口声明、SDK 现场操作、异常与访存入口声明 |
| `wow64_ntdll.c` | AMD64 | 定位本进程 x64 ntdll、解析实际导出、绑定系统入口并登记专用代码的展开信息 |
| `wow64_api.c` | PE32 | 持有 AMD64 NT 定义及两类索引，解析服务号、关联目标签名和专用 handler，实现第 5.1 节的登记与查询 |
| `wow64_context.c` | AMD64 | 准备和读写 AMD64 SDK 现场，访问 TEB64 保存值，处理现场转换、64 位恢复及线程现场操作 |
| `wow64_exception.c` | AMD64 | 登记和实现 AMD64 VEH，认领受管 NX，保存来源现场，处理首次接入与仿真故障投递 |
| `wow64_memory.c` | AMD64 | 高地址查询和访存、VM 操作、原子操作、公开 UC 访问的局部异常处理，以及 region 的 AMD64 读写 |
| `wow64_handler.c` | AMD64 | 实现受监控 NT 函数的普通及 syscall 入口、同一 API 的干预主体、原函数调用与归档收尾 |
| `wow64_common.c` | AMD64 | 实现专用代码使用的共享分配与释放、格式化、日志输出和致命诊断 |
| `wow64_x86.asm` | x86 | x86 → x64 的发起与返回收尾、x64 → x86 的目标模式落点，含 `wow64_continue` 的 x86 调用点 |
| `wow64_x64.asm` | AMD64 | x64 → x86 的发起与返回收尾、x86 → x64 的目标模式落点，另含 AMD64 异常 landing、异常与访存汇编调用点及展开声明 |

[双向 ABI 交接代码](#双向-abi-交接代码)和第 10.4 节的异常 landing 有不同的调用关系。普通交接落点由调用方进入，正常返回时继续原调用帧。异常 landing 由系统分派后的实际现场进入，消费 NX 输入并交回 HOST。

两个头文件按实际调用方交付声明。PE32 调用方通过 `wow64.h` 使用第 4、5、7、10 节的固定接口，AMD64 实现通过 `wow64_x64.h` 使用本 ABI 的系统类型。仅在一个源文件使用的符号留在该文件，例如 `wow64_api.c` 的 `wow64_syscall_number` 和 `wow64_exception.c` 的 `context_veh`。

第 5.2 节的签名图沿[签名生成器](modules/L2-runtime/api.md#签名生成器)写入构建目录下的 `wow64/sigdb.c` 和 `wow64/sigdb_exports.h`。生成表按 PE32 编译，`wow64_api.c` 引用其中的 AMD64 NT 具名签名。生成文件与手写源码分开存放。

### 11.2 与既有模块的分工

现有 `runtime.h` 引用 `wow64/wow64.h` 中的 `context_wow64_t`，继续定义唯一的 `runtime_host_tls_t`。`context/context.c` 持有线程存储的取得、释放和 `context_transfer`，`api/api.c` 在原初始化流程调用 `wow64_api_init`，`api/call.c` 继续维护统一的调用记录和返回观察。各模块只在原调用点接入专用实现。

| 所有者 | WoW64 扩展职责 | 与现有接口的关系 |
|---|---|---|
| loader | 沿 `loader_backend_init` 组织进程期初始化 | 完成后才进入实例构造，装载和启动仍分开 |
| thread / context | PE32 后端 TLS、两种系统现场及目标入口选择 | `context_env_prepare` 准备存储，`context_transfer` 交接环境和现场，普通交接与暂停共用唯一 HOST 槽 |
| context / exception | 独立实现 AMD64 VEH、landing 和故障投递 | 两种 VEH 写各自的 SDK 槽，`context_guest_import` 把有效组合入同一 Uc |
| API / call | 登记 AMD64 NT 地址、服务号及签名 | `api_export_t` 等类型的代码地址使用 `gaddr_t`，`call_prepare` 和 `call_return` 继续使用唯一日志栈 |
| WoW64 专用 handler | 实现受监控 NT 函数及其 AMD64 依赖 | 同一函数的普通入口与 syscall 入口共用业务主体，保持原有干预语义 |
| Unicorn / execute | 维护实际 CS 描述符、译码、寄存器和公开 context | 同一 Uc 与对应 SDK 现场直接转换，移除 `runtime_cpu_state_t`、`uc_win_x86_state_get/set`、`context_cpu_read/write` 及原中转消费者 |
| memory / region / cache | 高地址访存、原子操作、region 读写与缓存同步 | 保持原有错误边界、所有者和实际完成点 |
| common / trace / 归档 | 跨 ABI 资源取得与归还、日志和文件输出 | 专用 AMD64 代码借用原有状态，系统调用目标只取自初始化解析的 x64 ntdll |
| WoW64 构建 | 专用 AMD64 OBJ、固定 ABI 调用点、重定位及展开信息 | PE32 持有共享对象，PE32+ 后端独立构建 |

## 12. 初始化与模块协作

扩展接入现有[进程初始化顺序](modules/L3-loader/init.md#初始化顺序)。x64 ntdll 的解析必须早于 AMD64 展开登记、现场布局查询和 VEH 注册。`api_init` 在后续登记 NT 监控项时消费同一批解析结果。进程初始化完成前不执行样本。

```mermaid
sequenceDiagram
    participant L as PE32 loader_backend_init
    participant W as WoW64 专用代码
    participant N as 本进程 x64 ntdll
    participant C as context / exception
    participant A as API / call
    L->>L: common、trace、平台与 region 初始化
    L->>W: wow64_ntdll_init，定位已加载的 x64 ntdll 并解析导出
    W->>N: 登记专用 AMD64 代码的展开信息
    W-->>C: 交付现场、异常及线程操作入口
    L->>C: context_init，查询两种 SDK 布局
    C->>C: 准备当前线程 TLS，完成配对并登记 x86 VEH
    C->>W: 登记 WoW64 专用 AMD64 VEH
    W->>N: RtlAddVectoredExceptionHandler
    L->>C: runtime_exception_init，保留 x86 未处理异常通知
    L->>L: 完成原有系统、时间、硬件及进程初始化
    L->>A: api_init，保留 x86 模块、handler 与签名
    W-->>A: 交付同一 x64 ntdll 的 NT 导出
    A->>A: wow64_api_init，按地址和服务号关联 AMD64 签名及 handler
    A-->>L: 初始化返回，进入原 Uc 构造流程
```

系统入口、展开信息、异常登记和监控元数据按各自进程期消费者持有。后续线程只在后端 `DLL_THREAD_ATTACH` 中准备自己的[现场存储](#33-teb-视图与环境消费)，不重复解析模块、注册 VEH 或建立签名索引。首次受管入口按[第 10.4 节](#104-输入保存交回和结果消费)配对并建立本线程唯一 Uc。执行中改变 CS 不触发初始化。

实际入口解析、布局查询、展开或 VEH 登记失败时，由取得方在已有诊断边界记录并终止。VEH 和上下文切换期间不补建资源、不重新解析导出。

## 13. 实际回归范围

分别在原生 Windows WoW64、固定修补 Wine 新 WoW64、原生 x64 后端运行。固定 Wine 以项目补丁和实际构建源码为依据，保留原 x64 后端的独立回归。

| 场景 | 实际观察的结果 |
|---|---|
| 同一 Uc 反复跨模式 | CS、译码及寻址随实际转移改变，寄存器和样本调用关系连续 |
| ABI 一致的调用链 | AMD64 helper、handler 与系统 API 直接调用，不绕回 PE32 适配入口 |
| x86 → x64 → x86 的 HOST 访存与缓存调用 | 两次调用各由调用方交接，缓存函数返回 AMD64 访存调用点，访存函数再返回原 x86 调用点，参数、对齐、寄存器和返回值符合各自原型 |
| 两套上下文与 TLS 系统槽 | 只有 HOST↔GUEST 保存恢复线程现场；普通函数、helper、handler 及 x86↔x64 ABI 调用不写两端保存槽 |
| 初始化与线程接入 | 进程初始化完成 x64 ntdll 解析、AMD64 VEH 登记及 NT 签名关联，后续线程只准备自己的 TLS 存储 |
| 首次 NX 的来源期限 | x86 和 AMD64 VEH 在系统来源失效前分别保存到 `context.guest_context` 和 `wow64.context64`，HOST 只导入本次来源有效组 |
| 目标 CS 与当前线程恢复 | x86 HOST、x86 GUEST 都经 32 位 `NtContinue` 恢复，AMD64 GUEST 经 64 位 `NtContinue` 恢复，分别到达目标 PC/SP |
| AMD64 NX 交回 x86 HOST | 来源保留在 `wow64.context64`，x86 入口消费 `context.host_context`，原 HOST 恢复后导入 AMD64 来源 |
| HOST 实际续行 | GUEST 使用原生高寄存器后，恢复 HOST 自己的系统续行值，HOST 的后续普通 Windows 调用正常 |
| 双 TEB 视图 | 各按实际字段宽度保存、安装和仿真改道；GUEST 看到自己的栈边界、错误值及 x86 SEH，系统 TLS 根保持系统管理 |
| 停止继续与 Unicorn context | 两种模式、callback 和展开中停止后恢复同一逻辑 CPU |
| 完整寄存器与 x87 | GPR、XMM/YMM 高寄存器及 x87 在实际原生往返后保留所需值；x86 部分输入不覆盖缺席高位 |
| R12–R15 与后端定位 | 样本可自由使用这些寄存器，原生交回仍由 TLS 定位同一 Uc |
| 高地址访存与原子 | 无地址截断，保留跨页、向量、16 字节 CAS、hook 及实际故障语义 |
| 连续区间与视图有效期 | 同语义跨页保留原宽度及 hook 范围；语义变化才分段，hook 重试与原生往返后的后续访问使用当前区间 |
| 两种模式调用、callback 和 NX | 系统 callback 按实际 ABI 沿 GUEST 调用帧继续，受管入口通过对应的 VEH 交回同一 Uc |
| 普通 NT 调用和直接 syscall | 按当前 CS 选择对应 NT 索引及 handler；无 handler、未覆盖或无签名均沿原路径正常执行，x86/AMD64 行为一致 |
| 两种模式的相同 EAX 编号 | 不跨 ABI 串用服务号索引、handler 或签名 |
| 监控范围 | WoW64 的 AMD64 仅初始化已有 ntdll 的 NT 项，不登记其他 64 位 DLL 装卸或通用导出监控 |
| 异常投递及既有通知 | WoW64 AMD64 运行原生投递、断点及 NX 路径；既有 x86 和原生 x64 后端保持原未处理通知，WoW64 AMD64 不新增该注册 |
| 共享对象跨 ABI 取得归还 | 同类对象两端使用同一低地址 VM 分配及释放配对，保持 PE32 字段、原所有权和消费者期限 |
| 高地址 GUEST 中的归档及日志 | AMD64 实际帧直接调用原生 NT 入口，完整源地址、UTF-8 输出、归档内容及资源收尾保持原语义 |
| 原 context 输入与 ABI 调用 | 首次 NX 和反复原生往返沿既有 context 保存与消费；普通 ABI 调用不采集、导入或安装线程上下文 |
| Suspend/Get/Set/Resume | 延续原线程控制契约，保留 Uc 修改与实际调试组 |
| 公开 UC 内存接口 | 高地址复制的实际失败在 AMD64 局部边界返回原 UC 结果，保护恢复、已完成前缀、映射及关闭保持原完成点 |
| x86 及原生 x64 后端 | 保留原有完整 API/syscall、反调试、时间、硬件、WMI/DXGI、传感器及日志能力 |
| WoW64 的 AMD64 NT 监控 | WoW64 专用 handler 保持原有干预语义，日志按 AMD64 签名取值，所有 AMD64 系统函数取自同一 x64 ntdll |

本表定义实施后的功能回归，不表示本轮已经实施或运行这些场景。本轮只有设计文档变更。

## 14. 依据和后续归档

- [文档入口](README.md)、[架构](architecture.md)：已有模块、执行要素及状态所有权。
- [context](modules/L2-runtime/context.md)、[execute](modules/L2-runtime/execute.md)、[thread](modules/L2-runtime/thread.md)、[exception](modules/L2-runtime/exception.md)：HOST/GUEST 交接、SDK 现场与有效组合并、公开执行、线程生命周期及异常边界；通用 CPU 中转按本文删除。
- [API](modules/L2-runtime/api.md)、[handler](modules/L2-runtime/handler/handler.md)：登记、目标签名、统一调用与日志、业务处理责任。
- [memory](modules/L2-runtime/memory/memory.md)、[region](modules/L2-runtime/memory/region.md)：真实分配、权限完成、执行归属及发布回收。
- [uc_memory](modules/L2-runtime/memory/uc_memory.md)、[access](modules/L2-runtime/memory/access.md)、[atomic](modules/L2-runtime/memory/atomic.md)、[cache](modules/L2-runtime/memory/cache.md)：连续区间查询、TLB 交付、实际访问、公开 UC 内存、原子及代码变更同步。
- [Python 接口](python.md)、[构建与运行](guide.md)：当前脚本使用方式、固定位数范围及实际构建入口；动态模式与 AMD64 OBJ 承载按本文迁移。
- [WoW64 系统参考](windows/wow64.md)、[平台与版本](windows.md#平台与版本依据)：系统转换、实际调用帧及第 4.3 节版本观察的适用范围。
- [Wine 源码获取](../scripts/fetch-wine.sh)、[Wine 构建](../scripts/build-wine.sh)及[项目补丁范围](guide.md#wine-构建与运行)。
- Git `0c643ff:src/backend_del/`、`0c643ff:scripts/pack-native-object.ps1`：第 4.4 节限定的局部寻址、调用、SEH 与 COFF 操作参考；不作为当前执行模型的依据。
- [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[XSTATE 定位](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)、[动态函数表](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)：实际 ABI、系统扩展现场及展开接口依据。

通过审阅的完整声明和流程最终纳入各所属模块；本文不长期与模块契约并列维护另一套权威定义。
