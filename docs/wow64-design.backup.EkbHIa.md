# WoW64 跨模式执行：结构、接口与协作草案

本文描述 PE32 后端的 WoW64 跨模式扩展。PE32 产品已接入 [AMD64 HOST 内存操作](modules/L2-runtime/memory/uc_memory.md#amd64-host-地址访问)及[双表区域登记](modules/L2-runtime/memory/region.md#双表元数据接口)。已配对线程具备[普通 AMD64 原生执行和 NX 交回](modules/L2-runtime/context.md#已配对线程的-amd64-原生往返)、[原生故障投递](modules/L2-runtime/context.md#amd64-仿真故障的原生投递)及 AMD64 普通 NT 调用日志。[同位数 HOST/GUEST 交接](#同位数-hostguest-交接)、首次未配对线程接入、直接 AMD64 syscall 和 AMD64 NT handler 仍属设计范围。Windows 自身的服务转换和异常分派见[系统机制参考](windows/wow64.md)。

PE32 后端保留原 x86 系统现场和 API 登记。AMD64 单元用本机 SDK 结构表示现场，NT 定义、签名图和高地址 region 各有本位数的所有者。进程初始化时先解析本进程已加载的 **x64 ntdll** 及所需函数，再注册 x64 异常处理器、关联签名和 handler。专用 AMD64 代码的系统入口只取自该映像。独立 PE32+ 后端保持原构建和功能。

线程首次触发我方受管 NX 时，只为尚未初始化的线程建立环境，已初始化的线程复用原环境。x86 HOST 主动接入时仍在首次切出前准备环境。普通切出在原 HOST 栈的 AMD64 交接点捕获本次续行。恢复任一端时，context 按**目标 CS 描述符**选择现场格式和 `NtContinue`。64 位 `CONTEXT` 归后端静态 TLS 的 `wow64` 专属字段。每个真实线程仍只有 HOST 和 GUEST 两套上下文，同一 Uc 持有 GUEST 逻辑 CPU。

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

x86 → AMD64 和 AMD64 → x86 沿用当前端的 CPU 现场。仿真远跳重新装载同一逻辑 CPU 的 CS 和 PC，进入目标描述符指定的执行模式；后续取指、译码和寻址持续消费该模式。通用寄存器、向量寄存器及 x87 状态由同一 Uc 持有，目标模式决定指令可访问的寄存器范围。原生远转移在当前真实线程的 CPU 上执行；HOST 续行的捕获属于实际 HOST/GUEST 交接。见[同一 Uc 的逻辑执行模式](modules/L2-runtime/execute.md#同一-uc-的逻辑执行模式)。

WoW64 保留全部 x86 监控。AMD64 部分只对 x64 ntdll 中原有监控范围内的 NT 函数提供专用 handler、签名和日志，覆盖普通函数入口和直接 syscall。其他 64 位 DLL 的装载、通知和导出监控不在扩展范围内。原生 x64 后端继续保留原有完整能力。没有 handler、没有签名或索引未命中均不阻止执行，签名只服务观察和格式化。

## 2. 模式变化、函数调用与上下文切换

### 2.1 三类动作及其完成边界

| 动作 | 实际输入与消费者 | 完成边界 |
|---|---|---|
| CPU 模式变化 | 远转移或系统现场恢复消费目标 CS、PC 及相应架构状态 | CPU 到达目标指令；所属 HOST/GUEST 由原执行链决定 |
| 跨位数函数调用 | 仅 x86 函数调用 AMD64 函数或反向调用时，由调用方负责 ABI 交接 | 普通返回回到发起调用的原帧，系统展开由 Windows/Wine 处理 |
| HOST/GUEST 上下文切换 | context 消费来源保存值及目标现场、独立栈和必要线程环境 | 到达目标端续行；之后的调用、返回和展开由实际 ABI 与系统承担 |

HOST 中的 x86 Unicorn 仿真 AMD64 指令时，实际 CPU 没有进入 AMD64 GUEST。HOST 为高地址访问调用 AMD64 helper，按本端实际函数 ABI 交接；GUEST 自身执行远转移也只推进同一逻辑 CPU。只有 HOST↔GUEST 才切换线程上下文，x86↔x64 不构成第三种线程上下文切换。

```mermaid
flowchart LR
    H32["HOST：x86 Python / Unicorn"] -->|x86 调用方负责 ABI 交接| H64["HOST：AMD64 helper"]
    H64 -->|返回原 x86 调用点| H32
    H64 -->|AMD64 调用方负责 ABI 交接| CACHE["HOST：x86 缓存函数"]
    CACHE -->|返回原 AMD64 调用点| H64
    H32 -.->|仿真指令，更新同一逻辑 CPU| U["同一 Uc：GUEST x86 / AMD64"]
    H32 --> P["原 HOST 栈上的 AMD64 交接点"]
    P -->|捕获 AMD64 HOST 续行，按目标 CS 安装 GUEST| G["GUEST：真实 Windows 调用链"]
    G -->|NX 交回，恢复已保存的 HOST| P
    P -->|沿原调用帧返回| H32
    G -->|样本远转移或实际函数调用| G
```

### 2.2 实际函数调用边界

**只有不同位数的函数相互调用时，才由调用方执行跨 ABI 交接。** 同位数函数直接调用。判断依据是本次发起调用的函数和被调函数的执行位数。数据属于哪种布局、当前在哪一端、系统如何投递异常，都不会单独触发 ABI 交接。

**异常处理器和 handler 直接使用当前原生栈。** 异常处理器在系统分派帧内读取交付的异常记录和故障现场。handler 直接按入口约定读取原生寄存器和栈参数。两者入口均不经过 ABI 桥，不复制或重排原生参数帧。处理函数内部若确实调用另一位数的函数，只有该次调用由调用方交接。

| 调用方向 | 调用方发起交接的源码 | 正常返回 |
|---|---|---|
| x86 → x64 | `src/backend/runtime/wow64/wow64_x86.S` | x86 调用方的交接代码接收 AMD64 返回值，回到原 x86 调用点 |
| x64 → x86 | `src/backend/runtime/wow64/wow64_x64.S` | AMD64 调用方的交接代码接收 x86 返回值，回到原 AMD64 调用点 |

下文的“交接代码”仅指表中两个方向的函数调用。调用方负责按实际原型传参并在正常返回后收尾。汇编按执行位数分别编译，目标模式的落点仍属于该次调用。目标函数沿自己的原生帧执行，异常展开沿系统控制流继续。

#### 双向 ABI 交接代码

两个方向共用以下编排。汇编在构建时按具体原型展开。调用点确定目标符号、参数类型和位置、返回类型及清栈约定。交接代码只处理这些 ABI 差异，不查询 Uc、API 签名图或 handler，不接收运行期参数包，也不限定统一的参数个数。

| 方向 | 调用方可见的固定函数 | 目标函数与返回落点 |
|---|---|---|
| x86 → AMD64 | x86 ABI 的 `wow64_<name>`。用原 x86 `ESP` 定位实参，进入配对的 `wow64_landing_<name>` 建立 AMD64 调用帧 | 调用 `wow64_native_<name>`；正常完成后恢复原 x86 栈，在 `wow64_return_x86` 返回原 x86 调用点 |
| AMD64 → x86 | AMD64 ABI 的 `wow64_x86_<name>`。从 AMD64 调用帧取参，在原栈排列目标原型所需的 x86 实参 | 通过配对的 x86 落点调用固定 x86 符号；正常完成后经 `wow64_return_<name>` 清理本次调用空间并返回原 AMD64 调用点 |

例如，x86 的 `wow64_memory_read(gaddr_t address, void *bytes, uint64_t size)` 将 `address`、`bytes`、`size` 分别传入 AMD64 的 `RCX`、`RDX`、`R8`。地址数值和长度保留 64 位，PE32 缓冲区指针按实际地址零扩展。反向调用 `wow64_x86_alloc(uint64_t size)` 时，AMD64 入口把 `RCX` 中的完整 `size` 放入 x86 栈交给 `common_alloc`，再把 x86 `EAX` 中的返回指针零扩展到 `RAX`。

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
| 发起与落点 | `wow64_x86.S` 发起，`wow64_x64.S` 执行 AMD64 落点 | `wow64_x64.S` 发起，`wow64_x86.S` 执行 x86 落点 |
| 参数位置 | 前四个整数或指针参数依次使用 RCX、RDX、R8、R9，后续参数从调用前的 `RSP+0x20` 起按 8 字节槽排列 | 按目标声明确定寄存器和栈位置。普通 x86 C 函数按 `__cdecl` 从右向左传栈参数，64 位整数仍占 8 字节 |
| 栈与寄存器 | 调用前 RSP 按 16 字节对齐，预留 32 字节 shadow space 及实际栈参数空间。保留 x86 调用方需跨调用保有的值 | x86 调用帧和被解引用的指针须能由 x86 寻址。交接代码保留 AMD64 调用方要求、而 x86 ABI 不保证保留的寄存器内容 |
| 正常返回 | 释放本次 AMD64 调用空间。64 位整数由 RAX 交给 x86 的 EDX:EAX | 按 x86 调用约定清栈。64 位整数由 EDX:EAX 交给 AMD64 的 RAX |

表中整数返回只适用于相应原型。窄整数按声明宽度消费，`void` 无返回值搬运。栈偏移以实际调用指令执行前为基准，AMD64 被调函数入口多出 8 字节返回地址，因此第 5 参数在入口处位于 `RSP+0x28`。依据见 [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)和 [__cdecl](https://learn.microsoft.com/en-us/cpp/cpp/cdecl)。

#### 交接代码的使用边界

| 实际场景 | 处理方式 |
|---|---|
| x86 HOST 调用 x86 后端函数或 x86 API | 直接使用原 x86 ABI |
| x86 HOST 调用 AMD64 访存函数 | x86 调用方通过 `wow64_x86.S` 交接 |
| AMD64 高表需要低表快照或 PE32 共同存储 | AMD64 调用方通过 `wow64_x64.S` 调用原 PE32 所有者 |
| AMD64 helper 调用 AMD64 系统 API 或其他 AMD64 helper | 直接使用 AMD64 ABI，不绕回 PE32 入口 |
| GUEST 进入 NT handler | 在当前原生调用帧直接取参，调用同位数的原函数时直接调用 |
| Windows/Wine 分派异常 | 对应位数的 VEH 直接在系统分派帧内读取异常记录与现场 |
| 原生 syscall 及其 handler | 按指令入口实际的寄存器和栈位置取参。与普通函数的参数位置差异不触发跨位数交接 |
| GUEST 自身 x86/AMD64 远转移 | 执行样本原指令及其已有约定，不自动转换参数 |
| HOST/GUEST 交接 | context 按目标现场恢复执行。交接过程中只有实际跨位数的函数调用使用上述汇编 |

交接代码使用本次真实调用帧，保持当前 HOST/GUEST 归属，不借用系统 WoW64 工作栈，不增加备用栈或自动回切协议。AMD64 HOST 访存函数沿原 PE32 低地址栈调用 x86 缓存函数，x86 被调方可以寻址该调用帧。AMD64 GUEST 的 RSP 可以高于 4 GB，该路径的 handler 及系统依赖按 AMD64 ABI 直接连接。

参数声明区分对象地址和地址数值：PE32 对象指针按真实 32 位地址传入 AMD64；`gaddr_t` 地址值保留完整 64 位。句柄按具体 Windows 接口解释，伪句柄保留其约定值；不能把所有 32 位参数统一按无符号地址扩展。返回值也按真实原型交付，例如 NTSTATUS 保留系统状态，不能通过通用窄化规则处理。

需要判断 GUEST 当前模式时，沿用[创建配置与当前模式](modules/L2-runtime/execute.md#创建配置与当前模式)的内部查询契约。CPU 尚未初始化时按创建模式判断，不触发初始化。初始化后每次读取同一逻辑 CPU 的当前模式，不保存持久模式副本。

```c
/* HOST 普通帧，只查询同一逻辑 CPU；不运行 Uc 或 hook，
 * 不改变 HOST/GUEST 归属。 */
bool uc_win_x86_is_amd64(uc_engine *uc);
```

跨位数调用只处理具体函数的调用帧、参数和返回值。现场捕获、转换和安装归显式执行这些操作的 context 接口。HOST 两种系统现场的准备见 [HOST 跨位数现场转换函数](#host-跨位数现场转换函数)，HOST/GUEST 的安装见[线程上下文切换](modules/L2-runtime/context.md#线程上下文切换)。

### 2.3 一次执行的实际主线

```mermaid
sequenceDiagram
    participant H as HOST 原执行帧
    participant U as 同一 Uc
    participant C as context / 后端 TLS.context 与 TLS.wow64
    participant G as GUEST 原 Windows 调用链
    H->>U: vm_start，按逻辑 CS 仿真
    U-->>H: 原生目标 / syscall / 未消费故障退出
    alt 普通调用或 syscall
        H->>H: 按入口模式查询索引，观察实参并选择实际入口
    else 未消费故障
        H->>H: 按故障来源准备系统记录及故障现场
    end
    H->>C: 按目标 CS 导出 GUEST，在 AMD64 HOST 交接点捕获续行
    C->>C: 保存 HOST 环境，安装 GUEST 环境
    alt 目标为 x86 GUEST
        C->>G: x86 NtContinue，消费原 x86 调用帧上的 GUEST 现场
    else 目标为 AMD64 GUEST
        C->>G: x64 NtContinue，消费 AMD64 专属 GUEST 现场
    end
    G->>G: 真实调用、callback、返回、异常搜索及展开
    G->>C: 受管入口触发 NX，对应 VEH 按来源格式保存有效组
    C->>C: landing 保存 GUEST 环境，安装 HOST 环境
    C->>H: 按已保存的 HOST 目标 CS 调用对应 NtContinue，回到原捕获点
    H->>U: 按本次 NX 来源合入有效组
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

返回地址和参数读取经过实际地址宽度的 memory 路径，不使用 HOST `uintptr_t` 或 `sizeof(void *)` 决定 GUEST 字段宽度。索引未命中时不为无消费者的日志预读栈；原调用仍照常执行。

PE32 受管页内的 AMD64 `syscall` 归 HOST 中的同一 Uc。它使用 Uc 中的 AMD64 现场，不进入上表的原生系统调用交接。服务结果的来源见[直接系统调用](#6-syscall-的识别干预与实际执行)。

## 3. 数据归属、TLS 与共享对象

### 3.1 既有状态与共享元数据

**线程由 PE32 管理，AMD64 专用对象由 64 位编译单元定义和解释。** 每个真实线程沿用一份[后端静态 TLS](modules/L2-runtime/thread.md#后端-tls-定位)、一条配对记录和一个 Uc 槽。PE32 的 `runtime_host_tls_block` 保留原有字段，末尾追加 `wow64`。它提供本线程 AMD64 环境的存储，PE32 代码只定位这块存储，不按 32 位指针宽度解释其中的字段。

按对象的实际消费者划分所有权。系统 WoW64 CPU area、TLS/FLS 根和系统栈仍由 Windows/Wine 管理。样本的静态 TLS 数据块、后端模块块和 AMD64 专属环境各有自己的用途。

| 数据 | 所有者及使用方式 |
|---|---|
| GUEST 寄存器、段状态及当前逻辑模式 | 同一 Uc 持有，公开接口、监控及现场转换按需读写 |
| HOST 续行 | x86 使用原 `context.host_context`，AMD64 使用 `wow64` 内的 `host.context`。捕获、恢复及清理只涉及本次选用的槽 |
| GUEST 安装现场 | x86 沿用原调用帧中的 SDK 对象，AMD64 使用 `wow64` 内的 `guest.context` |
| NX 单次输入 | x86 保留 `context.context_nx_cpu` 和原有效组字段，AMD64 使用 `wow64` 内嵌的 `nx`。只消费本次故障来源 |
| 配对记录与唯一 Uc 引用 | PE32 context 建立配对记录，thread 通过 `TLS.record` 在该记录中登记和注销 Uc |
| 线程自有 HOST 栈、日志句柄及样本 TLS 寻址表 | PE32 thread 按[原线程生命周期](modules/L2-runtime/thread.md#线程登记与回收)管理，两种模式共用 |
| API 定义、索引、签名图 | PE32 持有原 x86 模块和签名，WoW64 AMD64 单元独立持有 64 位 NT 定义、索引和签名 |
| call 记录 | PE32 call 维护每线程唯一的返回观察顺序，签名由原登记位数的实现解释 |
| region 表及读者计数 | [32 位表与 64 位表](#8-region-分表与回收)分别发布和回收。x86 只遍历 32 位表，AMD64 遍历两张表 |
| 系统 TEB、TLS/FLS 根、WoW64 CPU area 和转换帧 | Windows/Wine 继续管理 |

x64 OBJ 需要访问 PE32 元数据时，使用对象实际字段宽度及偏移。PE32 TLS 模块索引、外层记录指针和 TLS 表项继续按 PE32 布局读取，不能重编译整份结构后按 x64 指针布局解引用。低地址 PE32 对象在 AMD64 中可被寻址，不意味着其指针字段变成 8 字节。

固定入口优先传入本次具体操作所需的实参；确需取得线程身份时，通过既有 TLS 定位。Uc、线程记录、call 和策略状态沿用原所有者。AMD64 直接读取 32 位 region 表，无需维护它的副本。R12–R15 属于 GUEST 可使用的寄存器，不能作为跨 GUEST 执行后仍成立的后端定位。

### 3.2 分模式的 HOST 槽与实际续行

同一线程只有一个活跃 HOST 续行。已经配对的普通原生往返使用 AMD64 的 `host.context`，首次 x86 接入、局部 x86 同步调用和暂停现场沿实际 x86 系统格式使用原 `context.host_context`。续行消费后清理该现场的 `ContextFlags`。

两种普通 GUEST 入口使用原 HOST 栈上的同一 AMD64 捕获点。捕获的是该调用点实际的 CS、PC、SP 和 ABI 要求保留的现场。进入 x86 GUEST 由实际 x86 `NtContinue` 消费已准备的 x86 现场，系统 WoW64 工作帧保持原职责。AMD64 GUEST 由实际 AMD64 `NtContinue` 安装。PE32 Python 和 Unicorn 继续按 x86 ABI 执行，AMD64 点恢复后沿原 HOST 调用帧返回。

仿真中的 GUEST 远转移更新同一 Uc 的逻辑 CS。需要进入原生 GUEST 时，主循环读取当时的逻辑模式，进入实际 AMD64 HOST 交接点捕获续行，再按目标 CS 安装 GUEST。GUEST 在原生执行期间改变模式后，NX 来源决定本次合入 Uc 的现场格式，交回恢复先前捕获的 HOST 续行。没有待恢复续行时沿首次接入契约，见[第 10.4 节](#104-输入保存交回和结果消费)。

固定 Wine 中，从低地址 x86 栈进入原生 AMD64 警报等待时，未受管的自身 x86 APC 可运行并返回 `STATUS_USER_APC`。若 APC 回调入口触发执行违例，系统此时的原生分派帧仍在低地址栈，普通分派会按真实 TEB64 栈范围拒绝该帧。双向普通 NX 回归使用可由真实系统分派的现场。APC 分派与返回继续由系统管理，见[系统异常恢复边界](windows/wow64.md#恢复现场与-callback-边界)。

Suspend / Resume 沿用[线程职责](modules/L2-runtime/handler/thread.md#线程职责)。**异步暂停的调用时机、线程间同步和目标对象的生命周期由样本负责。** 这也适用于目标正在原生 Windows 调用中或正在交接 ABI 的情况。后端不为这些时序增加预检、等待、协作挂起或补救流程。挂起计数、调度和实际结果由 Windows 决定。

对暂停在 HOST 中的目标，后端按被中断指令的实际模式保存完整续行及调试组。Resume 从本次保存的槽恢复 HOST，保留暂停期间对 Uc 的修改。具体交接顺序见[第 10.5 节](#105-按目标-cs-选择-ntcontinue)。

固定 Wine 的 x86 服务转换所需 R13、R14 等 HOST 值由实际 HOST 调用链保留，不能从 GUEST 来源补造。

```mermaid
flowchart LR
    P["主执行循环：AMD64 HOST 捕获点"] --> A["AMD64 环境的 host.context"]
    S["PE32 x86 首次入口、局部同步调用及暂停采集"] --> X["TLS.context.host_context"]
    X -->|按保存的 CS 恢复| R["原 HOST 续行"]
    A -->|按保存的 CS 恢复| R
    N["x86 NX 输入"] -->|只合入本次有效组| U["同一 Uc"]
    M["AMD64 NX 输入"] -->|只合入本次有效组| U
    U -->|目标 x86| G["原 x86 调用帧中的 GUEST 现场"]
    U -->|目标 AMD64| W["AMD64 环境的 guest.context"]
```

#### 同位数 HOST/GUEST 交接

本方案适用于 PE32 已配对线程的普通原生往返。**交接边界上的两端使用同一模式**。进入原生 GUEST 时，以本次目标 GUEST 的 CS 选择同位数的 HOST 交接点。GUEST 交回时，以实际交回现场的 CS 选择同位数的 HOST 续行。GUEST 在原生执行期间改变模式后，交回使用改变后的模式。

| GUEST 模式 | HOST → GUEST | GUEST → HOST |
|---|---|---|
| x86 | 在约定的 x86 HOST 交接点安装 x86 GUEST 现场 | 从 x86 GUEST 来源保存有效组，经本次调用帧准备并安装 x86 HOST 续行 |
| AMD64 | 在约定的 AMD64 HOST 交接点安装 AMD64 GUEST 现场 | 从 AMD64 GUEST 来源保存有效组，安装本次保存的 AMD64 HOST 续行 |

HOST 自身跨模式使用既有固定原型及其配对落点。为本次 GUEST 处理高地址时，AMD64 HOST helper 完成实际内存操作，再按原 ABI 返回；GUEST 进入 HOST 时仍按上述同位数落点交接。两种 HOST 落点服务同一条 HOST 调用链，本次只安装一个目标续行。

##### HOST 跨位数现场转换函数

两条转换限定在本线程、本次普通原生往返的 HOST 调用帧。转换在后台准备目标系统现场，调用方借用源现场和仍然有效的原调用帧，随后把结果交给目标位数的恢复入口。给定同一份保存现场和调用帧，目标指令、栈位置和取值规则确定。

```text
wow64_host_context_x86_to_amd64(x86 HOST 入口现场, 本次 HOST 原生保存值) -> AMD64 CONTEXT
wow64_host_context_amd64_to_x86(已保存的 AMD64 HOST 现场, 原 x86 HOST 调用帧) -> x86 CONTEXT
```

| 来源 | 目标控制现场 | 目标寄存器来源 |
|---|---|---|
| x86 HOST 进入 AMD64 交接 | `Rip` 为本次固定调用的 AMD64 落点，`SegCs` 为实际 AMD64 代码段，`Rsp` 为原 x86 入口栈位置。该落点以 `ECX` 接收原 x86 `ESP`，并建立实际 AMD64 调用帧 | x86 入口的有效寄存器、该固定 ABI 所需的入参，以及本次 HOST 已保存的 AMD64 寄存器和 WoW64 工作状态。已有 AMD64 HOST 恢复现场时，直接安装该现场 |
| AMD64 HOST 返回 x86 调用方 | `Eip` 为现有 `wow64_return_x86`，`SegCs` 为原 x86 代码段，`Esp` 指向原 x86 调用帧的返回地址槽。落点的 `retl` 消费该地址，回到 x86 调用方 | 按实际 AMD64 返回序列还原原 x86 调用帧所需的非易失寄存器和返回状态，段值取自原 x86 环境 |

`R13`、`R14` 等 WoW64 工作值沿本次 HOST 原生调用帧保留。直接选用 x86 返回落点前，原交回路径先交付本次 GUEST 输入，并结束 AMD64 HOST 续行和借用的有效期。两个函数只填写目标现场，`NtContinue` 以及 HOST/GUEST 环境的保存和安装仍由本次交接负责。

### 3.3 TEB 视图与环境消费

**样本在 x86 和 AMD64 模式下一直使用本线程原有的 32 位 TLS。** 同一线程切换模式时沿用 PE32 样本的模块索引、4 字节表项及对应的数据块。各线程仍持有自己的样本 TLS 数据。固定表的用途和生命周期沿用[静态 TLS 寻址视图](modules/L2-runtime/thread.md#静态-tls-寻址视图)。

后端也沿用同一份 PE32 模块静态 TLS。`wow64` 是该块中的专属字段，保存 AMD64 现场及必要的环境值。TEB32 和 TEB64 是同一真实线程的系统视图，读取 TEB64 的系统字段不会改变样本的 TLS 布局。实际字段访问与仿真改道按所属视图的地址、宽度及偏移进行。

| 实际消费者 | 视图与字段 | 保存、安装和仿真消费 |
|---|---|---|
| x86 普通代码及 x86 SEH | TEB32：4 字节栈地址、4 字节错误值及 ExceptionList | context 在来源有效时保存，恢复该端所需环境时安装；仿真访问按 TEB32 字段改道 |
| AMD64 普通代码、系统调用及展开 | TEB64：8 字节栈地址、4 字节错误值 | context 在来源有效时保存，恢复该端所需环境时安装；仿真访问按 TEB64 字段改道 |
| 后端线程元数据 | PE32 后端模块静态 TLS | AMD64 经实际 TEB 关系定位 TEB32，再读 4 字节系统表项及 PE32 字段，不更换系统 TLS 根 |
| x86 与 AMD64 模式下的样本静态 TLS 寻址 | 同一 PE32 样本固定表及 TEB32 根字段 | 模式变化保留本线程原有的样本块。固定表仅用于仿真改道，不安装到真实 TEB |

字段范围沿 context 的栈边界、DeallocationStack、GuaranteedStackBytes、LastError、LastStatus 和 x86 SEH 契约，不复制整个 TEB，也不交接 x64 ExceptionList、系统 TLS/FLS 根或 CPU area。相同字段名不能证明两种视图中的值可以合并；每次交接明确来源字段、目标字段及实际消费者，完整布局归 context。两种视图的环境保存与恢复都属于同一次 HOST/GUEST 交接，不因多访问一个视图形成第二次切换。

#### 两种编译目标的声明

PE32 静态 TLS 的 `context.wow64` 持有原生环境地址，具体 SDK 布局由 `wow64_context.c` 解释。首次需要环境时从本线程真实 TEB64 保存栈字段，GUEST 错误值独立起始。PE32 新建样本栈只影响 TEB32，后续 GUEST 对 TEB64 的显式写入及原生保存值继续由同一环境持有。环境随线程解除配对回收。普通原生往返借用原 PE32 调用帧的数值 CPU 对象作为本次 NX 交付位置，x86 和 AMD64 VEH 都只合入实际来源有效组。下文内嵌 NX 存储是首次未配对线程接入的设计。

PE32 的 `context_thread_env_t`、`runtime_cpu_state_t` 和原 x86 NX 输入布局沿用 [context](modules/L2-runtime/context.md)。WoW64 构建只在 PE32 的 `runtime_host_tls_t` 末尾增加一块对齐存储。容量和对齐值由构建期 AMD64 编译单元对下文 `wow64_thread_env_t` 求得，随生成头文件交付给 PE32。两端共用这块存储，运行时无需另建一份布局副本。

```c
/* wow64.h，PE32 使用。两个常量分别取自 AMD64 的 sizeof 和 _Alignof。 */
typedef struct context_wow64 {
    _Alignas(WOW64_THREAD_ENV_ALIGN)
    unsigned char storage[WOW64_THREAD_ENV_SIZE];
} context_wow64_t;

/* runtime.h 的 WoW64 构建。原生 PE32+ 后端保持原声明。 */
typedef struct runtime_host_tls {
    uint64_t thread_log_file;
    runtime_thread_record_t *record;
    runtime_tls_view_t runtime_tls_view;
    gaddr_t runtime_thread_host_stack_allocation;
    context_thread_env_t context;
    call_state_t call;
    context_wow64_t wow64;
} runtime_host_tls_t;

extern __declspec(thread) runtime_host_tls_t runtime_host_tls_block;
```

以下类型由 `wow64_x64.h` 在 AMD64 目标下定义。SDK 的 `CONTEXT`、对象指针以及栈地址均取本机宽度。只有 AMD64 单元能访问这些成员。

```c
typedef struct wow64_teb_values {
    uintptr_t stack_base, stack_limit, deallocation_stack;
    DWORD guaranteed_stack, last_error, last_status;
} wow64_teb_values_t;

typedef struct wow64_context_slot {
    void *allocation;       /* 取得的 SDK 存储基址，含对齐与扩展区 */
    CONTEXT *context;       /* 借用该块内的 AMD64 现场 */
    wow64_teb_values_t teb;
} wow64_context_slot_t;

typedef struct wow64_nx_input {
    CONTEXT cpu;            /* 本次有效的 AMD64 现场，含 ContextFlags */
    DWORD64 xstate;         /* 本次实际交付的扩展特性 */
    M128A ymm_high[16];     /* 仅在对应特性有效时消费 */
} wow64_nx_input_t;

typedef struct wow64_thread_env {
    wow64_context_slot_t host;
    wow64_context_slot_t guest;
    wow64_nx_input_t nx;
} wow64_thread_env_t;
```

`nx` 是随 PE32 静态 TLS 已经存在的单次输入区。AMD64 异常处理器直接读取原生故障现场，只保存交回 HOST 后仍需要的值。系统异常指针的借用在回调结束时到期。首次接入时尚无配对记录、Uc 或动态 SDK 存储也能保存输入。建立环境时保留这份待消费输入。

```mermaid
flowchart TD
    TLS["每线程一份 PE32 后端静态 TLS"] --> I["内嵌 NX 输入，配对前可用"]
    TLS -->|配对后由 record 定位| R["线程身份记录"]
    R --> U["唯一 Uc 槽，Uc 关闭时清空"]
    TLS --> T["thread 管理的 HOST 栈、日志及样本寻址表"]
    TLS --> X["context 管理的 x86 HOST 存储"]
    TLS --> W["wow64 内嵌环境及按需取得的 AMD64 SDK 存储"]
    T --> D["线程退出，runtime_thread_detach 释放自有资源"]
    D --> C["context_env_close 在身份索引锁内摘下线程记录"]
    C --> F["锁外释放现场存储、关闭身份句柄并释放记录"]
    F --> END["清空 tls->record，最后清空 common_host_tls_slot"]
    X --> F
    W --> F
    R --> C
```

`context_env_open` 保存来源端的线程环境，另一端新栈的边界由取得栈的所有者交付。HOST 主动构造 Uc 的线程在首次切出前已经需要 HOST 环境，保留原有准备时序。从 GUEST 进入时按[第 10.4 节](#104-输入保存交回和结果消费)处理。两种 TEB 视图分别保存和安装，TEB64 栈值不能由 TEB32 扩宽得到。系统工作栈归系统。

PE32 context 沿原生命周期管理配对，负责发起环境建立与解除。原 x86 路径继续使用 PE32 SDK。WoW64 的 AMD64 context 在首次需要相应系统现场时取得本槽存储，按 64 位 SDK 定位对象并持有分配基址。此工作在 VEH 外、安装环境前完成。初次使用另一个模式时只准备所需现场，保留既有配对及 Uc。

关闭 Uc 保留线程配对。线程退出时，`context_env_close` 沿用[配对环境回收顺序](modules/L2-runtime/context.md#配对环境建立与回收)。锁内摘链后，身份索引不再发布该记录。草案中的 AMD64 分配块和原 x86 现场存储分别由各自所有者在锁外释放。清空 `common_host_tls_slot` 后解除配对完成，内嵌输入和环境随模块 TLS 回收。

真实 `environment_save/install` 以及 `runtime_redirect_read/write` 一起迁移以上字段。仿真改道按实际线性地址落在哪个 TEB 字段选择对象，不按当前 CS 选择整套 TEB；因此 AMD64 代码显式访问 TEB32 时仍读写其 4 字节字段。TLS/FLS 根及未纳入环境隔离的字节沿原系统存储消费。

NX 输入的有效期从 VEH 保存开始，到 HOST 导入 Uc 结束。HOST 只按本次来源的 `ContextFlags` 和 XSTATE 有效特性合入现场，x86 输入未表示的高位保留 Uc 原值。FXSAVE/x87 的语义转换归 context，两种 SDK 对象之间不作指针强转。

## 4. AMD64 OBJ、SDK 接口和构建

### 4.1 WoW64 专用实现与系统入口

PE32 构建只连接 WoW64 专用 AMD64 OBJ。x86 后端继续管理 Uc、线程记录、x86 索引、x86 签名和 call 记录。WoW64 专用 AMD64 单元独立持有 64 位系统函数引用、NT 索引、签名图及 64 位 region。原生 PE32+ 后端的构建、实现和生成物均保持独立。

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
| 展开 | 解析登记函数后登记专用 AMD64 代码的函数表，随后才启用依赖该表的入口 |

上述系统支持入口与样本监控范围分开。绑定一个 Rtl 支持函数不会自动将它加入样本 NT 监控索引。

### 4.2 承载、重定位和展开

WoW64 专用 AMD64 OBJ 和 PE32 普通对象分别按实际 ABI 编译。异常处理器和 handler 直接使用对应位数的原生入口和调用帧。只为确实跨位数的函数调用连接固定原型的交接代码。

COFF 承载转换处理实际节、符号、重定位及 `.pdata/.xdata` 引用，仅修改 Machine 字段不能完成连接。函数表 RVA 按实际原生代码基址解释。定位 x64 ntdll、解析所需函数和发起登记的初始化代码先于登记完成执行，其自身的展开依据仍需结合最终构建确定。后续依赖该表的入口在登记完成后启用，代码和展开信息的使用期覆盖全部消费者。

HOST 内存接入由 CMake 的 `wow64_objects` 生成专用对象。AMD64 `.text`、`.pdata` 和 `.xdata` 分别进入 PE32 映像的 `.w64text`、`.w64pd` 和 `.w64xd`。`scripts/pack-wow64-object.py` 处理两种 COFF 的符号修饰、RVA 和相对重定位，保留 AMD64 指令。`wow64_ntdll_init` 以承载映像基址和 `.w64pd` 的边界调用 x64 `RtlAddFunctionTable`，登记完成后由 `wow64_init` 建立高表。

构建按实际 COFF 重定位解释 addend 和目标符号，包括 `REL32_n` 的位移差异、RVA 引用及展开记录引用。编译器引入的内存操作、栈探测及异常处理依赖也必须满足 AMD64 ABI。由 WoW64 专用代码提供本地实现，所需系统函数仅绑定 x64 ntdll 的实际导出。PE32 CRT/IAT 中的同名符号不能供 AMD64 直接调用。

绑定流程不复制 NT 存根，不提供任意目标调用器，也不装载其他 x64 DLL。初始化顺序与实际系统调用的诊断边界见[第 12 节](#12-初始化与模块协作)。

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
| NT handler 与 region | 按各表实际布局查询，写入和回收由各表分别维护 | PE32 region 与 WoW64 专用 AMD64 实现 |

旧的 `runtime_execution_t`、HOST64 bridge、通用参数调用包、借用系统转换工作栈、辅助异常 PC 改写和主动展开不属于上述局部机制；它们的旧消费者不能作为当前方案增加状态或协议的理由。旧 `__ptr64` 对象布局也不替代本稿的 PE32 原生布局及实际偏移访问。

WinUc 的 context 负责在 HOST/GUEST 交接时恢复目标端的执行模式、PC、SP 和线程环境。[固定 Wine](guide.md#wine-构建与运行) 的 `dlls/ntdll/unix/signal_x86_64.c` 中，`signal_set_full_context` 经 `NtSetContextThread` 安装 AMD64 控制组时，写入 PC、SP 和 EFlags，未将输入的 `SegCs/SegSs` 写入系统调用返回帧。因此不能仅凭传入的 CS 认定已恢复到 x86。交接以实际到达目标续行为准。Wine 保留自身的 WoW64 系统转换和异常桥，构建不为 WinUc 改写其返回帧。

## 5. AMD64 NT handler、签名与统一日志

### 5.1 只登记原生 NT 函数

x86 的 `api_export_t`、`api_export_define_t`、`api_export_module_t` 和签名生成结果沿用[原 API 契约](modules/L2-runtime/api.md#符号索引的内部声明)。WoW64 产品的 `wow64_api.c` 按 AMD64 编译，消费当前进程的 x64 ntdll 导出与同位数签名图，建立进程期的[普通 NT 调用索引](modules/L2-runtime/api.md#pe32-的-amd64-nt-观察)。以下声明描述后续 handler 和服务号索引的目标设计。

```c
/* wow64_x64.h，所有指针和 uintptr_t 均为 AMD64 原生宽度。 */
typedef struct wow64_api_export {
    const char *name;
    uint32_t ordinal, rva;
    uintptr_t target;
    uintptr_t hook;
    const api_signature_t *signature;
} wow64_api_export_t;

typedef struct wow64_api_define {
    const char *name;
    uintptr_t hook;
    const api_signature_t *signature;
    wow64_api_export_t *function;
} wow64_api_define_t;

typedef struct wow64_api_module {
    const wchar_t *name;
    wow64_api_define_t *exports;
    uint64_t count;
} wow64_api_module_t;

/* 两个查询只在 AMD64 单元内返回进程期借用。未覆盖时返回 NULL。 */
const wow64_api_export_t *wow64_api_match(gaddr_t target);
const wow64_api_export_t *wow64_api_match_syscall(uint32_t number);

/* wow64_api.c 私有。仅在初始化时读取实际入口。 */
static uint32_t wow64_syscall_number(gaddr_t target);

/* wow64.h，PE32 api_init 在初始化阶段调用一次，非 VEH、无项目锁。 */
void wow64_api_init(void);
```

普通索引按真实地址登记，保留有签名但无 handler 的 NT 项。syscall 索引只消费显式 syscall 定义中有 handler 或签名的项，普通签名命中不扩大 syscall 范围。两类项分别使用本模式定义，普通项的 `target` 为原函数地址，syscall 项为完整服务号，编号零有效。`ordinal`、`rva` 只由普通项消费。别名和原函数引用沿用[原有登记语义](modules/L2-runtime/api.md#运行期编号来源与覆盖范围)。

PE32 调用点不接收或解引用 `wow64_api_export_t *`。AMD64 实现按实际目标查询，在原生单元内读取定义、签名和名称。交给 HOST 执行循环的目标地址保留完整宽度。未命中不影响原调用或服务号的执行。

### 5.2 目标签名和签名图布局

独立目标 `wow64_sigdb` 沿用全部采集组，按既有日志查询键区分大小写，保留所有以 `Nt` 或 `Zw` 开头的签名，包括仅按名称查询的项。节点指针、结构偏移、参数及结果位置使用 AMD64 目标布局。筛选、去重和符号规则见[独立 AMD64 日志图](modules/L2-runtime/api.md#独立-amd64-日志图)。普通 x86 和 x64 产品继续使用各自的全量图。

独立目标生成静态数据，PE32 产品将其编译为 AMD64 对象并嵌入本映像。两种目标各自解释本机的 [`api_signature_t`](modules/L2-runtime/api.md#签名图与查询)。跨模式返回记录持有签名引用，指针解引用和图遍历由该签名的原生实现完成。下图同时包含后续服务号索引的目标流程。

```mermaid
flowchart LR
    SDK["构建期 SDK / Clang<br/>AMD64 NT 原型与位置"] --> SIG["WoW64 独立 AMD64 签名图"]
    DLL["初始化时解析的 x64 ntdll"] --> EX["真实 NT 导出地址"]
    EX --> NUM["实际服务号"]
    EX --> REG["wow64_api_init<br/>分别关联普通入口与 syscall 定义"]
    NUM --> REG
    SIG --> REG
    REG --> MATCH["执行时按地址或完整 EAX 查询"]
    MATCH --> CALL["按原生签名观察实参，归入本线程 call 记录栈"]
    CALL -->|实际返回| RET["按入口签名格式化参数与结果"]
```

ntdll 提供入口和编号，函数原型来自构建期签名图。签名只服务取值和格式化。缺少签名时保留名称日志及已有 handler 干预，未覆盖 syscall 不新增日志。原生 x64 后端继续生成自身完整的签名集。

### 5.3 直接读取同一 Uc，共用 call 栈

当前两种构建的入口参数和返回值已直接从同一 Uc 及实际参数区读取，返回观察共用 `call_return(state, uc)`。[当前接口](modules/L2-runtime/api.md#调用准备与日志)由 execute 传入已查询的函数项和交接 PC 地址。下述按入口模式分派查询、保存两种签名引用的部分属于 WoW64 扩展。

两种模式共用一条[调用记录栈](modules/L2-runtime/api.md#调用准备与日志)。HOST 直接从同一 Uc 观察参数。入口处由对应位数的实现查询索引、解释签名并保存原始实参值。handler 在原生帧中自行读取实际参数，执行不依赖日志数据。

```c
/* PE32 HOST、非 VEH、无项目锁。target 为普通函数地址或完整服务号。
 * 入口模式取自本次 Uc。stack 和 return_pc 仅用于日志观察。 */
void call_prepare(call_state_t *state, uc_engine *uc, gaddr_t target,
    gaddr_t stack, bool syscall, gaddr_t return_pc);

/* 真实返回时消费记录，未匹配时保留在途记录。 */
void call_return(call_state_t *state, uc_engine *uc);
```

`call_prepare` 按本次入口选择 x86 或 AMD64 的查询和取值实现。原 x86 查询结果仍为 `api_export_t`，AMD64 查询结果留在 AMD64 单元。查询、格式化函数的调用遵循[第 2.2 节](#22-实际函数调用边界)，不改变 handler 的原生帧。下列取值对象只在调用期间借用 Uc。

```c
/* call.c 文件私有，本次取值有效，不进入 TLS 或待返回记录。 */
typedef struct abi_source {
    uc_engine *uc;
    gaddr_t stack;
    bool syscall;
} abi_source_t;
```

WoW64 构建中的待返回记录需要在 GUEST 改变模式后仍能选择原签名的解释方。记录中的 `amd64` 仅描述该次日志的签名归属，不参与执行模式选择、调用匹配或现场恢复。两个签名引用互斥，PE32 持有的 AMD64 引用仅按完整数值交还原解释方。独立 PE32+ 后端沿用原声明。

```c
typedef struct call_pending {
    char *name;
    bool amd64;
    union {
        const api_signature_t *signature;  /* x86 图，NULL 表示仅记录名称 */
        gaddr_t signature64;               /* AMD64 只读引用，0 表示仅记录名称 */
    };
    uint8_t *arguments;
    gaddr_t return_pc;
    gaddr_t result_address;
} call_pending_t;

typedef struct call_state {
    call_pending_t *pending;
    uint64_t pending_count;
    uint64_t pending_capacity;
} call_state_t;

/* 仅在 Uc 关闭或线程退出的原记录回收点调用。 */
void call_close(call_state_t * state);
```

PE32 call 管理记录顺序、名称副本和实参字节区。AMD64 单元按自己的图解释参数及结果，入口只保存原始值和指针地址，实际返回时才格式化。签名图在进程期只读借用。

按[调用记录释放](modules/L2-runtime/api.md#调用记录释放)的约定，正常返回时只释放匹配项及其上记录。仅 `runtime_close` 和 `runtime_thread_detach` 在原清理点调用 `call_close(&tls->call)`，释放剩余记录及数组，清空指针、计数和容量。

日志按记录中的目标签名解释返回值，不能仅凭返回点当前模式重解释已有记录。停止、执行返回、callback、展开及未处理异常通知不自动表示调用完成，不清除在途日志。`return_pc` 只服务日志匹配，不控制栈恢复或执行续行。

### 5.4 WoW64 专用 AMD64 NT handler

WoW64 的 AMD64 handler 在当前 GUEST 原生栈上执行，直接读取本次调用的寄存器及栈实参。普通调用和 syscall 的入口各按自身参数位置取值，共用同一业务主体。handler 入口不经过 ABI 桥，不使用参数副本或日志记录代替原生帧。调用同位数原函数和系统服务时直接调用。只有函数确实调用另一位数的函数，才由调用方负责交接。

AMD64 handler 直接引用 AMD64 普通定义中的原函数地址。其系统依赖只使用同次解析的 x64 ntdll 入口。原 x86 handler 继续使用本身的定义及原生调用帧。

仅梳理这些 NT handler 实际依赖的线程、Uc、region、缓存、日志和策略状态，沿原所有者访问，不复制状态或扩大成全部 x64 handler 的移植工程。WMI、DXGI 及其他 DLL 的 AMD64 handler 不属于 WoW64 本次范围；原 x86 和原生 x64 后端的能力继续保留。

这些依赖需要交付实际调用边界，不能只把 handler 自身编译成 AMD64 后链接同名 PE32 函数：

| 实际路径 | 必须接通的协作 |
|---|---|
| NT 分配、保护、映射与释放 | 原调用成功后，在实际完成范围内更新[所属 region 表](#8-region-分表与回收)，缓存失效仍由原完成点发布 |
| NT 线程控制 | 样本负责调用时机和同步。Suspend 成功后保存 HOST 并安装 GUEST，Resume 先从对应槽恢复 HOST 再调用原入口。Get/Set 原调用成功后读写目标唯一 Uc |
| NT 时间、硬件与反调试 | 读取并按既有规则更新同一策略状态，输出对象按 AMD64 目标 SDK 布局解释 |
| NT 写入归档 | 保持原 handler 调用帧中的归档和资源收尾，以完整地址读取源内容，文件操作直接进入原生 NT 入口 |
| 干预日志和后端诊断 | 专用格式化代码消费 AMD64 变参，借用原日志状态，通过已绑定的 x64 ntdll 入口输出 |

依赖的 AMD64 代码随 WoW64 专用单元构建。共享的 PE32 元数据仍由原所有者唯一定义。AMD64 的 region 表及其发布和回收状态由 WoW64 专用代码持有。AMD64 handler、归档和诊断在本次真实 GUEST 帧内直接调用同 ABI 的原生系统入口，其栈可以位于高地址。原 HOST 的低地址栈不参与这些调用，不增加 `context_call_host`、owner 调用包或另一个 HOST 执行层。元数据同步继续归原模块叶锁；共享存储及原生输出参数按以下实际消费者交付。

### 5.5 共享存储与原生系统资源

独立对象由本位数的所有者分配和释放。x86 现场及元数据沿用原有 PE32 布局，AMD64 现场、NT 索引、签名和高地址 region 采用各自的 AMD64 布局。只有实际存在跨位数取得或归还的对象才使用本节的共享存储，如缓存事件和低地址 region 表版本。共享存储的可寻址性不改变字段宽度，也不意味着两种 ABI 可以直接共用原生锁对象。

拟议接口归 common，分别按实际调用方 ABI 编译，PE32 与 AMD64 符号由构建规则区分：

```c
/* common 唯一定义；PE32 common_init 从本进程 GetSystemInfo 的
 * lpMaximumApplicationAddress 保存，初始化后只读，两种 ABI 共同借用。
 * 是共享存储的实际最高结束地址，不是 GUEST 地址上限。 */
extern gaddr_t common_shared_address_limit;

/* HOST/GUEST 普通帧，非 VEH、无项目锁；可阻塞于系统分配。
 * size 是按对象实际布局计算的完整容量。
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

[32 位 region 表](#8-region-分表与回收)可由两种 ABI 的写者发布和回收，使用共享分配。64 位表的存储归 AMD64 实现独立管理。缓存事件由发布者取得，在原 cache 回收点释放。共享分配不改变这些消费者、叶锁或完成边界。按对象分配虚拟内存会增加地址空间占用和系统调用次数，因此仅迁移实际存在跨 ABI 分配释放的对象类别；纯 PE32 对象保留原分配方式。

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

**受管入口由 HOST 识别和交接。** 硬件从物理 NX 页取指时，Windows 先交付执行访问违例，WinUc 认领自己的受管 NX 后恢复 HOST，由同一 Uc 继续。已在 Unicorn 内译码时，指令已经处于 HOST 控制下。WinUc 可以将已绑定的服务交给来源 ABI 的真实 `ntdll` 入口，原服务结果由 Windows 产生。原样本页继续以既有 NX 边界交回 HOST。[Windows DEP](https://learn.microsoft.com/en-us/windows/win32/memory/data-execution-prevention) · [WoW64 系统转换](windows/wow64.md#一次-x86-系统服务的完整往返)

| 来源 | 此次原生调用的续行 |
|---|---|
| x86 `CALL` 进入 WoW64 系统门 | 使用已建立的真实 `CALL` 帧所交付的返回地址 |
| 内联系统调用指令 | 使用 Unicorn 从原指令得到的 `next_pc`，由这次实际 NT 调用的 ABI 调用帧交付 |

真实返回到受管续行后，经已有 NX 保存实际现场并恢复 HOST，在同一 Uc 中从该处继续。`next_pc` 由内联指令的生产者交付。返回日志只消费该调用实际返回时的结果。早期 `51d5b95:src/unpacker/api/dispatch.c` 分别使用过上述两种续行来源，当时的服务登记还为实际调用帧提供参数数量。当前服务号绑定表达目标地址。若为原生服务重新组织栈参数，仍需确定该次 ABI 调用的参数范围。

当前已注册的 `UC_HOOK_INSN` `UC_X86_INS_SYSCALL` 回调在 HOST 中收到该 Uc，可以读取参数并写回仿真结果。当前 PE32 的 AMD64 内联指令在未命中 hook 时仍会查询 x86 服务号并准备 x86 现场。按来源 ABI 绑定真实导出和交付续行属于待实现行为。本路径以服务号在来源 ABI 的实际 `ntdll` 中对应一个服务为输入契约，无对应导出的请求超出本路径的样本范围。

普通 x86 NT API 沿系统 WoW64 参数转换。PE32 的 x86 系统调用与独立 PE32+ 后端的原生系统调用沿各自[承载 ABI 规则](modules/L2-runtime/api.md#运行期编号来源与覆盖范围)执行。服务号只在来源 ABI 中解释。现有 `call` 日志观察实际调用与实际返回，归 [API 调用控制流](modules/L2-runtime/api.md#调用与返回控制流)。

## 7. 高地址访存与公开 UC 内存

### 7.1 固定操作入口

以下入口供 PE32 函数调用 WoW64 专用 AMD64 实现。AMD64 调用方直接调用本机函数。地址及长度保留完整数值，输出对象由实际调用帧持有。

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

/* 公开 UC 内存访问中，本段实际复制的 AMD64 边界。
 * HOST、非 VEH、无项目锁。temporary 非零时在本帧改权并恢复。 */
memory_copy_result_t wow64_memory_copy(gaddr_t address, void *bytes,
    uint64_t size, bool write, DWORD temporary);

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

普通 HOST 高地址读取只需要实际寻址能力及必要 ABI 适配。`wow64_memory_copy` 是 PE32 公开内存路径连接 AMD64 复制和局部异常处理的固定边界，和 void 复制入口承担不同的实际结果契约，不能互相替代。GUEST 实际访问需要哪个环境及何时交接，由既有 [access](modules/L2-runtime/memory/access.md) 和 [atomic](modules/L2-runtime/memory/atomic.md) 契约决定；沿原 runtime 入口实施，不增加一套 WoW64 的 GUEST 访问转发接口。进入 AMD64 GUEST 后，实际访存和 CAS 直接调用同 ABI 的原生实现，不绕回上述 PE32 入口。

### 7.2 调用链的完成与错误边界

高地址查询接入 [uc_memory 的区间访问视图](modules/L2-runtime/memory/uc_memory.md#区间访问视图)：`runtime_memory_query` 取得连续同属性系统区间，与 `region_access_segment` 的 managed/current_x 范围及 TEB/KUSER 改道边界取交集，按值交付 `runtime_memory_view_t`。需要两张表的查询由 AMD64 路径按[第 8 节](#8-region-分表与回收)完成，向 PE32 调用方交付值和区间边界。原 memory 所有者组合查询结果，不另建 WoW64 区间缓存。TLB 按页安装，`CPUIOTLBEntry.win_size/win_fetch` 只交付本次填充结果；地址和连续长度均保留完整数值。

| 消费者 | 必须保留的行为 |
|---|---|
| 高地址取指和代码读取 | 查询、复制、PC 和译码地址均不截断 |
| 软件 TLB 与 JIT 寻址 | 按连续区间消费、按页安装；HOST 指针不能表示的地址进入实际原生路径，不构造截断后的 addend |
| 指令读写及向量访问 | 同语义跨页保留原地址和宽度，遇不同语义才分段；保留原 hook 范围及部分完成语义，内部片段不重复通知 |
| 原子 RMW | 保持完整 CAS 和实际提交结果，16 字节不拆成低宽度非原子操作 |
| `uc_mem_*` / `uc_vmem_*` | 保留权限、错误结果、已完成前缀及保护恢复语义 |
| `uc.mem_regions()` | 按同一 Uc 当前 GUEST 逻辑模式选择[枚举范围](#查询与遍历)，不随 PE32 Python 调用方固定为低地址 |
| 映射、改权、解除映射和关闭 | 在 Windows 实际完成后由原 memory 所有者发布 region 和缓存变化 |
| 日志读取 AMD64 指针目标 | 按目标签名布局及完整地址读取，不先转为 PE32 uintptr_t |
| TEB32/TEB64 仿真访问 | 按实际视图及字段宽度改道，不把同名字段混为同一对象 |

UC 判定的仿真故障先交原 hook；实际 GUEST 访问的 guard、NOACCESS、栈增长及异常继续由 Windows/Wine 处理。公开 UC 内存接口仍在其原结果边界处理，不以 void memcpy 入口吞掉失败；不截获 GUEST 原生异常后改写、重放同一次访问。具体职责见 [memory](modules/L2-runtime/memory/memory.md)。

公开高地址读写由 `runtime_mem_access` 推进区间，AMD64 复制在原 PE32 HOST 栈上的 AMD64 调用帧中执行。复制结果沿实际调用返回，局部处理器和 `finally` 沿系统异常分派及展开执行。栈范围与未处理异常的行为见 [AMD64 HOST 地址访问](modules/L2-runtime/memory/uc_memory.md#amd64-host-地址访问)。区间推进、失败段读输出、尝试写入区段的失效及缓存刷新沿原内存契约。第 7.1 节的 void 读写入口服务普通可访问内容。

同一条 HOST 调用链可以包含两个独立的跨位数调用。例如 PE32 枚举经 `wow64_x86.S` 借用 AMD64 高表版本，AMD64 通过 `wow64_x64.S` 调用低表所有者取得预留尾部空间的快照，再写入借用的高表版本。公开读写的缓存发布和消费在 AMD64 复制返回后由原 PE32 调用方执行。

```c
/* 原 memory/cache 接口；AMD64 HOST 处理体的调用只适配其实际 ABI。
 * 无项目锁，不进入 GUEST，不增加 CPU 保存或上下文切换。 */
void runtime_cache_invalidate(uint64_t address, uint64_t size);
void runtime_cache_sync(uc_engine *uc);
```

构建连接这些固定原型的实际调用边界，不增加任意目标入口。此处低地址 HOST 栈的条件来自 PE32 调用链，不能推广到 AMD64 GUEST 的高地址栈；NT handler 的写侧和资源依赖仍按第 5.4 节分别落实。

同一次访问只合并 rw、fetch、redirect 相同的连续区间，具体消费见 [access 的同属性跨页访问](modules/L2-runtime/memory/access.md#同属性跨页访问)。hook 或 GUEST 往返后结束旧视图有效期；实际访问正常完成直接交付结果，后续访问或 hook 重试重新取得当前区间。代码页成员、SMC 与 watchpoint 保持页级消费，停止后不触碰下一指令；内存变更仍由实际完成点发布失效并在所属 HOST 同步，见 [cache 的页面与执行边界](modules/L2-runtime/memory/cache.md#页面与执行边界)。

静态 TLS 样本寻址表保持样本 PE32 的实际索引和 4 字节表项，只供原仿真 TEB 寻址改道。进入 AMD64 不另建样本表、不安装到 TEB64，也不替换系统 TLS 根。

## 8. region 分表与回收

PE32 产品使用[双表元数据接口](modules/L2-runtime/memory/region.md#双表元数据接口)，PE32+ 使用本构建的表。独立 AMD64 数据测试使用数值范围覆盖同一表内算法。

**地址范围决定写入哪张表，执行查询的模式决定能遍历哪些表。** 两张表以 4 GiB（`0x1_0000_0000`）为界。每段受管地址只有一份登记，模式变化时不迁移、不镜像。地址和长度仍按 [region 的范围类型](modules/L2-runtime/memory/region.md#受管范围类型)保留完整宽度。

| 表 | 登记地址 | 遍历方 | 所有者 |
|---|---|---|---|
| 32 位 region 表 | 低于 4 GiB，含 `0xFFFF_FFFF` | x86、AMD64 | PE32 的 `memory/region.c` |
| 64 位 region 表 | 从 4 GiB 起 | AMD64 | WoW64 的 `wow64/wow64_region.c` |

### 查询与遍历

**公开枚举按调用时的 GUEST 逻辑模式选择范围。** [公开枚举](modules/L2-runtime/memory/uc_memory.md#公开内存枚举)每次只取一次模式。同一 PE32 Python 实例在 x86 模式下只列出低表，AMD64 模式下按地址顺序列出两张表。`uc.mem_regions()` 仍返回 `(begin, end, perms)`，结束地址包含在内。切回 x86 只影响后续新枚举，高地址登记和已取得的快照保持不变。

显式地址的读写、查询和范围变更按地址与长度处理，枚举范围不限制这些调用。单地址查询直接访问所属表，范围查询只处理相交部分。需要高地址结果时由 AMD64 路径按值交付，PE32 不持有 64 位表的内部指针。AMD64 读低地址表时遵循 PE32 表的布局和借用期限。

```c
/* 原有公开接口。返回数组沿用 UC 的分配释放约定。 */
uc_err runtime_mem_regions(uc_engine *uc, uc_mem_region **regions,
    uint32_t *count);

/* wow64_region.c 私有，AMD64 原生布局。 */
typedef struct wow64_region_info {
    gaddr_t base;
    uint64_t size;
    bool current_x, allocation_x, host_x;
} wow64_region_info_t;

typedef struct wow64_region_table {
    uint64_t count;
    struct wow64_region_table *retired_next;
    wow64_region_info_t blocks[];
} wow64_region_table_t;

static _Atomic(wow64_region_table_t *) region_current_table;
static _Atomic(uint64_t) region_readers;
static SRWLOCK region_lock = SRWLOCK_INIT;
static wow64_region_table_t *retired;
```

上面的根、计数、锁和回收链只归 64 位表。32 位表沿用 [PE32 region 的私有定义](modules/L2-runtime/memory/region.md#region-状态与发布)。枚举时按各自布局提取范围值，由原 UC 接口生成调用方持有的返回数组。

两张表分别遵循[读侧借用契约](modules/L2-runtime/memory/region.md#读侧查询与借用接口)。读者先在所读表登记，再读取该表当前版本，按值取出结果后结束借用。AMD64 读低地址时计入 32 位表的读者。VEH 查询无锁、不等待、不分配，借用不跨 UC 执行、样本回调或 HOST/GUEST 切换。

### 写入、发布和回收

分配、映射、改权、释放和解除映射沿用[既有登记规则](modules/L2-runtime/memory/region.md#写参数与登记接口)。Windows 操作成功后，按实际生效范围更新所属表。例如 AMD64 在 4 GiB 以下新建的范围只写入 32 位表，之后 x86 与 AMD64 查到同一份记录。任一方修改或撤销该范围都更新这张表。

若实际范围跨越 4 GiB，按边界把登记变更分成两段，各自交给所属表。样本发起的系统调用仍只执行一次，返回值和实际完成范围保持原语义，缓存失效仍由原完成点发布。

```mermaid
flowchart LR
    X["x86 遍历"] --> L["32 位表"]
    A["AMD64 遍历"] --> L
    A --> H["64 位表"]
    W["实际生效的地址范围"] -->|低地址段| L
    W -->|高地址段| H
    L -->|发布新版本| RL["32 位表回收链"]
    H -->|发布新版本| RH["64 位表回收链"]
    RL -->|32 位表读者归零| FL["释放旧的 32 位表"]
    RH -->|64 位表读者归零| FH["释放旧的 64 位表"]
```

两张表各自持有当前根、读者计数、写入叶锁和旧表回收链。每张表独立沿用[发布与回收流程](modules/L2-runtime/memory/region.md#region-状态与发布)。写者在锁外构造新版本，在本表锁内发布并将旧版本移入本表回收链。本表读者归零后，由本表写者摘下可回收的版本并在锁外释放。两张表不嵌套持锁，也不等待对方的读者退出。

低地址表保留唯一的 PE32 发布状态和回收链。两种模式对低地址的变更都归这个所有者处理，表版本按[共享存储契约](#55-共享存储与原生系统资源)取得和归还。高地址表由 `wow64_region.c` 独立发布和回收，无低地址分配要求。原生 PE32+ 后端继续使用原有 region 实现。

**同步责任。** 同一对象的所有写者必须遵循所有者的同步契约。AMD64 不能把 PE32 的 `SRWLOCK` 当作本机锁，也不能另设一把锁保护同一份低地址表。cache 事件队列和线程身份索引同样由各自的原所有者同步。AMD64 原生帧如何完成涉及这些 PE32 共享状态的写入仍需确认，独立的高地址表不解决这项调用条件。

## 9. Unicorn 动态模式及公开接口

当前 Windows 接管实例及其快照的[公开虚拟寄存器](modules/L2-runtime/execute.md#公开虚拟寄存器与快照)支持完整寄存器读写。[纯仿真](modules/L2-runtime/execute.md#同一-uc-的逻辑执行模式)已区分创建模式与当前 CS 译码。现有 x86 系统输入按[有效组合并规则](modules/L2-runtime/context.md#现场导出导入与-host-续行捕获)保留通用寄存器未提供的高 32 位。PE32 已接入 HOST 高地址访问和已配对线程的 AMD64 原生往返。

同一 Uc 持有完整的 GUEST 逻辑 CPU。x86 现场格式和原 NX 输入结构保持不变，AMD64 使用独立的原生现场和 `wow64_nx_input_t`。HOST 只合入本次来源实际表示的有效组，遵循[有效组合并规则](modules/L2-runtime/context.md#现场导出导入与-host-续行捕获)。普通函数、handler 和异常回调的原生参数无需通过 Uc 转交。

Unicorn 改动沿实际消费者展开，不能仅扩大某个传输结构或改写初始 `uc->mode`：

1. 保留同一 Uc 的 x86 创建方式；样本执行远转移、写入 CS 或导入实际现场时，按真实描述符及系统交付状态实时进入对应模式。`runtime_x86_platform_t` 继续交付创建时的实际平台事实；另一模式的描述符及 TEB 寻址按真实进入路径取得，不另建 AMD64 寄存器初态或模式副本。
2. 远转移、CS 写入及实际现场导入更新段缓存和执行标志；译码、取指和指令语义使用当前模式。
3. 逐处区分 `uc->mode` 的创建配置用途与当前模式用途，不用全局改写配置代替架构状态。
4. 公开寄存器接口访问完整 GPR、XMM/YMM 高寄存器、x87 及实际段状态，不因 UC_MODE_32 初态裁掉高寄存器。
5. `emu_start` 的 begin/until、退出地址及 PC 读写保持接口所需完整宽度，并按当前执行语义消费。
6. Unicorn 自身 context 保存恢复包含同一 CPU 的完整寄存器、模式相关状态及其拥有的描述符存储，恢复后沿该现场继续；不依赖已失效的临时对象指针。
7. x86 系统输入仅合入实际有效字段，缺席高位状态保留 Uc 原值，不能从系统转换后的临时硬件寄存器补造。
8. `uc.mem_regions()` 的可见范围按[第 8 节](#查询与遍历)随逻辑模式变化。显式内存操作保留地址参数的完整宽度。

[分模式的 HOST 槽](#32-分模式的-host-槽与实际续行)保存交接期间 HOST 的续行值。GUEST 的寄存器来自同一 Uc 或本次真实来源。普通 ABI 调用只承担本次调用的寄存器保留责任。

### 样本启动顺序

[`run(init=True)`](python.md#run) 是样本的默认启动方式。x86 和 AMD64 遵循同一套[启动顺序](modules/L3-loader/init.md#run-线性启动与-dll-context)。构造时只装载样本，每次 `init=True` 都在同一 GUEST 调用链中执行以下步骤。

1. 按 PE 的 TLS 回调数组顺序依次调用初始 TLS callback。
2. 对有入口的 DLL，调用 DLL 入口（DllMain）完成进程附加。入口返回值和启动 CONTEXT 沿用 loader 的处理规则。
3. 初始化成功后执行目标。显式指定非零 `entry` 时调用该目标。省略 `entry` 或传入零时，EXE 使用默认入口，DLL 完成初始化后结束本次调用，不重复调用 DllMain。

`init=False` 跳过前置初始化，直接按目标调用规则执行。原始二进制没有 PE 前置初始化。各调用点按实际 ABI 传参和返回，执行中改变 CS 不会重启、跳过或重排上述步骤。样本启动与[进程初始化和线程环境建立](#12-初始化与模块协作)各有独立的触发时机。

## 10. 原生现场、异常与同一次上下文交接

### 10.1 x64 异常登记与处理范围

`context_init` 保留 x86 VEH 登记。进程初始化解析完 x64 ntdll 所需函数后，通过其中的 `RtlAddVectoredExceptionHandler` 登记 WoW64 专用 AMD64 VEH。两条链分别使用本 ABI 的回调、登记句柄及系统现场。登记面向整个进程，不依赖每个线程已建立环境。登记失败由 context 沿原初始化失败边界处理。

**异常处理器直接使用系统建立的原生分派帧。** x86 VEH 读取 x86 异常记录和现场，AMD64 VEH 读取系统交付的 AMD64 异常记录和现场。系统回调直接进入本位数函数，不额外建立 ABI 桥接帧。故障时的寄存器值取自系统交付的 `CONTEXT`。x86 故障经过[原生分派](windows/wow64.md#硬件异常的原生准备与展开)时产生的工作现场归系统使用。

两个 VEH 分别将交回所需的有效值保存在对应模式的内嵌 NX 输入中。保存期限只覆盖系统借用结束到 HOST 合入 Uc 之间的间隔，不搬运原生栈。回调内不建立配对、不取得 HOST 栈、不创建 Uc。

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

/* AMD64 现场地址按完整数值传递，PE32 不解引用。
 * 仅在 PE32 函数确需调用相应 AMD64 函数时使用这些声明。
 * 地址对应的 AMD64 SDK 对象由原生所有者在调用期内保持有效。 */
NTSTATUS wow64_continue(gaddr_t target64);
NTSTATUS wow64_get_thread_context(HANDLE thread, gaddr_t target64);
NTSTATUS wow64_set_thread_context(HANDLE thread, gaddr_t source64);
```

`wow64_continue` 是 PE32 调用方在 `wow64_x86.S` 中使用的固定 ABI 交接入口，目标为 AMD64 `NtContinue`。x86 目标沿 x86 `NtContinue` 路径恢复。两者均用 `alert=FALSE`，入口选择及完成边界见[第 10.5 节](#105-按目标-cs-选择-ntcontinue)。

x86 使用原 `g_context_size` 和本位数 SDK。AMD64 的容量、有效组及扩展特性由 `wow64_context.c` 持有。专用实现按初始化绑定的 x64 ntdll 布局接口取得容量并在自己的分配块内定位 64 位 SDK 现场。PE32 不写入 AMD64 指针字段。异常投递与 Get/Set 的临时 SDK 参数仍由各自调用帧持有。

```c
/* wow64_context.c，独立 AMD64 编译单元私有。 */
static uint64_t g_wow64_context_size;
static DWORD g_wow64_context_flags;
static uint64_t g_wow64_context_xstate;

/* 在 VEH 外为本次需要的系统现场取得和定位存储，返回实际系统状态。 */
static NTSTATUS wow64_context_prepare(wow64_context_slot_t *slot);
```

两种 SDK 表示各由对应 ABI 的 context 代码读写 `ContextFlags`。该字段只描述本槽的有效组。消费本次续行后只清除本槽的有效组，线程环境继续有效。

调试寄存器继续在原线程控制的 Get/Set/Suspend 转换处按实际 SDK 字段处理，不保留独立的 `wow64_debug_read/write` 字段服务或中转数组。原 context 的 CPU/系统格式转换已有这些实际消费者，应随完整转换单元适配。

以下为各自编译目标的声明。`CONTEXT` 一律取声明所属目标的 SDK 类型。x86 HOST 的恢复使用原 PE32 现场，AMD64 单元独立读取本机现场。具体目标和首次入口依照[第 10.5 节](#105-按目标-cs-选择-ntcontinue)确定。

```c
typedef struct runtime_thread_record runtime_thread_record_t;

/* x86 的 next 和 out 为 PE32 SDK 对象，会话输入使用已保存的 CPU 值。 */
void context_host_capture(CONTEXT *out) __attribute__((returns_twice));
void context_transfer(runtime_thread_record_t *thread,
    bool to_guest, const CONTEXT *next);
void context_guest_export(uc_engine *uc, CONTEXT *out);
void context_guest_import_nx(uc_engine *uc, const context_thread_env_t *env);
```

以下声明只用于 `wow64_x64.h`。函数直接使用 AMD64 的 SDK 类型和本线程独立的输入区。普通 ABI 调用不捕获线程现场。

```c
/* 仅在 AMD64 HOST 切出时捕获本模式续行。 */
void context_host_capture(CONTEXT *out) __attribute__((returns_twice));

/* 原生现场的生产和消费。异常 source 仅在系统回调内借用。
 * save 无分配、无项目锁，不访问 Uc。import 在 HOST 内消费有效组。 */
void context_guest_export(uc_engine *uc, CONTEXT *out);
void context_guest_save(const CONTEXT *source, DWORD flags, uint64_t xstate);
void context_guest_import(uc_engine *uc, const wow64_nx_input_t *source);
```

x86 来源沿用原 x86 导入路径，包括原未处理异常通知。AMD64 来源只消费本次 `nx` 的有效组，不能经 x86 现场中转。选择来源依据是本次交付的故障现场，恢复的 HOST 模式和 Uc 上次保存的 CS 均不能替代它。原生执行正常完成时沿已有完成路径返回，不重复导入上次 NX 输入。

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

GUEST 导出和 thread Get/Set 在实际 SDK 边界直接转换同一 Uc 的逻辑 CPU，Get/Set 不使用目标线程的 NX 输入或在途安装现场。原调用及请求组仍按原线程控制契约处理。loader 参数准备、调用日志、返回观察及普通状态读写只操作所需的 Uc 寄存器。

PE32 向 AMD64 交付的 Uc 是原 PE32 实例，专用单元依照其实际布局访问。AMD64 SDK 对象和签名图均由 AMD64 单元解释。系统交付的异常指针仅在原回调期间借用，不保存在 PE32 字段中。

### 10.3 系统实际调用的原生入口

以下声明归 WoW64 AMD64 编译单元。系统直接在原生栈上调用 VEH，handler 也直接使用本次 GUEST 原生调用帧。PE32 初始化函数调用 AMD64 注册函数时才需要交接，系统随后调用已注册的回调时不经过这段交接代码。

```c
/* WoW64 专用 VEH。info 仅本次借用，VEH 内不分配、不运行 Uc。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
bool context_veh_register(void);

/* AMD64 VEH 外落点。首次接入沿用 PE32 线程管理及资源所有权。 */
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

当前两种构建的 [HOST 故障转换](modules/L2-runtime/exception.md#异常转换与初始化接口)已直接更新同一 Uc 的提交 PC。下述接口共用同一组参数，按 GUEST 逻辑模式跨位数处理异常仍属扩展设计。

```c
/* runtime_exception_facts_t 沿 runtime 原定义，只在本次调用借用。
 * HOST、非 VEH、无项目锁；读取实际模式和必要寄存器，填写 SDK 记录，
 * 将转换接受的 PC 调整直接写入同一 Uc。返回值表示是否首次机会，非成功标志。 */
bool runtime_exception_convert(uc_engine *uc,
    const runtime_exception_facts_t *fault, EXCEPTION_RECORD64 *exception);
```

下列参数描述 HOST 发起的仿真故障投递、访存和原子操作，分别属于既有的三个固定 GUEST 调用点。系统异常回调和 NT handler 的实参直接来自原生帧，不使用这些数组。断点和其他仿真故障按同一 Uc 的实际故障事实准备输入，保留原有 PC 语义。

PE32 生产这些原固定 GUEST 调用点的实参时，分别使用 3 项、5 项、5 项的 `uint64_t` 本帧数组：异常为 record/fault/first；访问为 address/size/write/value/result；原子为 address/size/compare/value/observed。低地址对象指针转成完整实参值，GUEST 地址和 value 保留原宽度。这些数组只在实际 HOST 调用帧存活期内借用，直接由对应汇编入口消费，不加函数目标、操作号、参数数量或回切字段。源 GUEST 为 x86 时，仍使用原 x86 入口实际要求的字段排列；不能只扩大原 `uintptr_t` 数组后继续交给 x86 汇编。

### 10.4 输入保存、交回和结果消费

**PE32 的首次接管目前从 x86 NX 进入。** 线程身份记录用于定位线程，Uc 槽表示当前是否有实例，HOST 现场有效组表示是否有待恢复续行。x86 路径用 `context_env_open` 发布的 `common_host_tls_slot` 表达环境已就绪。AMD64 NX 使用已经捕获的 HOST 续行。

两种 VEH 只处理满足[我方 NX 归属条件](modules/L2-runtime/context.md#nx-交接)的来源。回调返回前将本次有效输入保存到静态 TLS，再把续行指向对应的 landing。离开 VEH 后只使用保存值，系统交付的 `EXCEPTION_POINTERS` 借用期已经结束。

```mermaid
flowchart TD
    X["x86 VEH 保存 x86 来源"] --> XL["x86 landing"]
    A64["AMD64 VEH 检查本线程的 HOST 续行"] --> AH{"已有待恢复的 HOST 续行？"}
    AH -->|有| AL["AMD64 VEH 保存 AMD64 来源，进入 landing"]
    AH -->|无| S["继续 Windows 异常搜索"]
    XL --> E{"本线程的 PE32 后端环境已初始化？"}
    AL --> R
    E -->|否| O["沿 PE32 线程管理流程建立 GUEST 来源配对"]
    E -->|是| H{"已有待恢复的 HOST 续行？"}
    O --> F["准备 x86 HOST 首次入口"]
    H -->|无| F
    H -->|有| R["按保存的 HOST CS 恢复原续行"]
    F --> T["进入 HOST，由 PE32 runtime_thread_entry 复用或创建 Uc"]
    T --> A["HOST 将本次有效输入合入 Uc"]
    R --> A
    A --> U["同一 Uc 继续仿真"]
```

`context_first_landing` 负责准备首次 HOST 入口的原生现场，资源沿用[首次线程接入与资源回收](modules/L2-runtime/thread.md#首次线程接入与资源回收)流程。PE32 的 `runtime_thread_open` 负责 HOST 栈和日志等资源，只有环境尚未初始化时才由 `context_env_open(CONTEXT_ENV_ORIGIN_GUEST)` 保存来源环境并建立配对。若已有待恢复的 HOST 续行，直接交回该续行。

PE32 的 `runtime_thread_entry` 取得已有 Uc，或在槽为空时创建并登记唯一 Uc。已关闭 Uc 的线程可沿用原配对和已有线程资源。

**AMD64 首次接入使用原 PE32 模块块及线程入口。** 普通 x86 线程完成装载后，在 AMD64 中仍能访问同一线程的 PE32 静态 TLS。首次 AMD64 VEH 应按该故障的有效组保存完整宽度的来源现场。VEH 外沿实际可继续的 WoW64 工作帧进入现有 PE32 线程入口，由该入口建立或复用线程配对、HOST 栈及唯一 Uc，再从原 AMD64 RIP 开始仿真。

固定 Wine 已观察到普通 `CreateThread` 跨模式前后的 TEB32、WinUc 模块块及 GUEST SP 相同。首次 NX 之前本线程 HOST 槽为空。诊断回调沿原 WoW64 工作现场回到 x86 后，普通 x86 API 和原首次 x86 NX 接入均能完成。AMD64 fault 中的 R13 被实际调用占用时，即使线程身份、TLS 与 SP 相同，回到 x86 后的第一次真实系统转换仍会失败。首次入口必须从真实系统调用链取得可继续的工作现场。回归从同一普通 Windows 线程启动，经 AMD64 受管页导入原寄存器和栈，沿实际 x86 线程调用帧返回，以线程退出值确认往返。

当前 AMD64 VEH 对尚无 PE32 模块块或 HOST 续行的来源继续系统搜索。固定 Wine 对高地址原生线程入口保留 AMD64 loader。Windows 11 23H2 的原生映像启动分支也可跳过 PE32 静态 TLS 安装。 [Windows 启动路径](windows/wow64.md#初始化与第一段-x86-执行) · [异常处理范围](modules/L2-runtime/exception.md#异常处理范围)

下一次进入 GUEST 时按同一 Uc 的新目标 CS 导出。实际 callback、异常搜索、恢复和展开归 Windows/Wine。交回本身不结束在途调用，也不清除待返回日志。

普通 x86 `SleepEx` 交付受管 APC 时，x86 VEH 沿已捕获的 HOST 续行交回同一 Uc。回调返回后系统以原 APC 现场完成等待，返回 `WAIT_IO_COMPLETION`。固定 Wine 通过 [WoW64 APC 续行补丁](windows/wow64.md#apc系统回调与嵌套执行)保留该系统现场。

固定 Wine 上，以 PE32 低地址栈执行 AMD64 可警报等待时，系统投递的 x86 APC 可以在该栈形成新的原生工作帧。受管 APC 入口触发 NX 后，原生分派按实际 TEB64 栈范围查找该帧。帧落在范围之外时，系统在进入 x86 VEH 前终止分派。Windows 11 23H2 的静态路径也从被打断的 RSP 建立原生 APC 帧，并在进入 x86 异常分派前按 TEB64 范围搜索。见[WoW64 异常的原生准备](windows/wow64.md#硬件异常的原生准备与展开)。

### 10.5 按目标 CS 选择 NtContinue

当前线程按**目标续行**选择恢复入口。进入 GUEST 读取同一 Uc 的目标 CS，回 HOST 读取保存的 HOST 续行或首次入口的 CS。按[代码段属性](windows/wow64.md#处理器如何执行两种代码)区分 x86 兼容模式（`CS.L=0, CS.D=1`）与 AMD64（`CS.L=1`）。`SegCs` 保存选择子。各模式的 context 实现按本机类型消费目标现场，共同完成一次 HOST/GUEST 交接。

| 目标续行 | 目标现场来源 | 实际恢复入口 |
|---|---|---|
| x86 HOST | `context.host_context`，x86 CONTEXT | 32 位 ntdll 的 `NtContinue` |
| AMD64 HOST | AMD64 环境的 `host.context` | 初始化解析的 64 位 ntdll 的 `NtContinue` |
| x86 GUEST | 原 PE32 调用帧中的 x86 CONTEXT | 32 位 ntdll 的 `NtContinue` |
| AMD64 GUEST | AMD64 环境的 `guest.context` | 初始化解析的 64 位 ntdll 的 `NtContinue` |

```mermaid
flowchart TD
    H["恢复 HOST<br/>保存的续行或首次入口"] --> MODE
    G["恢复 GUEST<br/>同一 Uc 的目标 CS"] --> MODE
    MODE{"目标 CS 描述符"} -->|x86| X["准备 x86 CONTEXT 与 32 位入口"]
    MODE -->|AMD64| A["准备 TLS.wow64 中的 AMD64 CONTEXT 与 64 位入口"]
    X --> TRANSFER["context 保存来源环境，安装目标环境"]
    A --> TRANSFER
    TRANSFER -->|x86 调用 x86| N32["x86 ntdll!NtContinue"]
    TRANSFER -->|AMD64 调用 x86| A64["AMD64 调用方<br/>wow64_x64.S"]
    A64 --> X86["x86 调用落点<br/>wow64_x86.S"]
    X86 --> N32
    TRANSFER -->|x86 调用 AMD64| A32["x86 调用方<br/>wow64_x86.S"]
    A32 --> X64["AMD64 调用落点<br/>wow64_x64.S"]
    X64 --> N64["x64 ntdll!NtContinue"]
    TRANSFER -->|AMD64 调用 AMD64| N64
    N32 -->|成功| C32["x86 HOST 或 GUEST 续行"]
    N64 -->|成功| C64["AMD64 HOST 或 GUEST 续行"]
    N32 -->|实际失败| RESTORE["恢复来源环境"]
    N64 -->|实际失败| RESTORE
    RESTORE --> FATAL["common_failure_fatal"]
```

目标 CS 决定选用哪个 `NtContinue`。只有调用函数与该入口位数不同时才需要[函数调用交接](#22-实际函数调用边界)。例如，AMD64 HOST 切出后，GUEST 转到 x86 再触发受管 NX，HOST 仍恢复 AMD64 捕获点，同一 Uc 接收 x86 来源的有效组。x86 入口之后的[系统转换](windows/wow64.md#恢复现场与-callback-边界)归 Windows/Wine。固定 Wine 的返回帧边界见[第 4.4 节](#44-历史实现的使用范围与-winuc-恢复职责)。

环境安装前准备目标现场、入口及实际调用帧。安装开始后只进行必要的字段操作和本次恢复调用。若调用函数与恢复函数位数不同，由调用方负责该次函数交接。成功时控制流直接到达目标续行。若 `NtContinue` 实际返回，context 先恢复来源环境，再按[致命终止](modules/L1-common/trace.md#致命终止)处理。

目标在 HOST 中执行仿真时，Suspend 先调用原系统入口，失败直接返回原结果。成功后保存目标的 HOST 现场和环境，由对应模式的 context 实现安装同一 Uc 表示的 GUEST 现场和环境，目标仍保持挂起。Resume 先从本次保存的槽恢复 HOST 现场及原环境，再调用原系统入口。采集、安装和恢复使用目标线程的现场接口，覆盖硬件调试寄存器。整个流程遵守[样本侧的同步边界](#32-分模式的-host-槽与实际续行)，不调用当前线程的 `NtContinue`。

## 11. 模块与接口归属

### 11.1 源码与头文件

`src/backend/runtime/wow64/` 归 L2 runtime。PE32 产品已编入内存、region、ntdll 初始化、双向 ABI 调用、已配对线程的 AMD64 往返、故障投递和普通 NT 日志。下表同时描述首次接入及 NT handler 的设计职责。独立 PE32+ 后端使用其本机构建。

| 文件 | 编译或使用方 | 负责的内容 |
|---|---|---|
| `wow64.h` | PE32 | 声明 TLS 中的对齐存储及 PE32 实际调用的初始化、现场和内存接口 |
| `wow64_x64.h` | AMD64 | 定义 AMD64 独立现场、NX 输入和 NT 登记类型，声明专用单元间的原生函数 |
| `wow64_ntdll.c` | AMD64 | 定位本进程 x64 ntdll、解析实际导出、绑定系统入口并登记专用代码的展开信息 |
| `wow64_api.c` | AMD64 | 持有 AMD64 普通 NT 地址索引及签名引用，按实际 ABI 取得值和格式化结果 |
| `wow64_context.c` | AMD64 | 管理 AMD64 SDK 存储、TEB64 保存值、现场转换、AMD64 NX VEH 和本模式恢复 |
| `wow64_exception.c` | AMD64 | 生成实际 AMD64 异常记录并沿原生 ABI 调用系统投递入口 |
| `wow64_memory.c` | AMD64 | 高地址查询和访存、VM 操作、原子操作及公开 UC 访问的局部异常处理 |
| `wow64_region.h` | AMD64 | 声明双表元数据接口，按值交付范围及属性 |
| `wow64_region.c` | AMD64 | 持有高表、读者计数、叶锁和回收链，通过 `region_*` 接口操作低表，与 `memory/region.c` 分别使用 `memory/region_table.h` 的表内算法 |
| `wow64_handler.c` | AMD64 | 实现受监控 NT 函数的普通及 syscall 入口、同一 API 的干预主体、原函数调用与归档收尾 |
| `wow64_common.c` | AMD64 | 实现专用代码使用的共享分配与释放、格式化、日志输出和致命诊断 |
| `wow64_x86.S` | x86 | x86 → x64 的发起与返回收尾、x64 → x86 的目标模式落点，含 `wow64_continue` 的 x86 调用点 |
| `wow64_x64.S` | AMD64 | x64 → x86 的发起与返回收尾、x86 → x64 的目标模式落点，另含 AMD64 异常 landing、异常与访存汇编调用点及展开声明 |

[双向 ABI 交接代码](#双向-abi-交接代码)仅服务不同位数函数之间的调用。异常 landing 由系统分派后的续行进入，handler 直接读取当前原生帧。两类入口都不经 ABI 桥转发。

头文件按实际调用方交付声明。PE32 调用方通过 `wow64.h` 使用上下文及内存接口，通过 `wow64_api.h` 使用普通 NT 日志接口。AMD64 实现通过 `wow64_x64.h` 使用本 ABI 的系统类型。仅在一个源文件使用的符号留在该文件，当前 AMD64 NX VEH 由 `wow64_context.c` 持有。

[第 5.2 节的签名图](#52-目标签名和签名图布局)由[独立生成目标](guide.md#独立生成-amd64-日志图)写入 x86 构建目录下的 `wow64/sigdb.c` 和 `wow64/sigdb_exports.h`。PE32 构建将其编译为 AMD64 对象，供 `wow64_api.c` 使用。生成文件与手写源码分开，PE32+ 构建使用独立的本机构建输入。

### 11.2 与既有模块的分工

PE32 的 `runtime.h` 定义唯一的 `runtime_host_tls_t`。`context/context.c` 组织配对与解除，现场存储由相应位数的实现持有和归还。`api/api.c` 在进程初始化时调用 `wow64_api_initialize`，`api/call.c` 维护统一的调用记录顺序。

| 所有者 | WoW64 扩展职责 | 与现有接口的关系 |
|---|---|---|
| loader | 沿 `loader_backend_init` 组织进程期初始化，由 `loader_run` 启动样本 | 装载和启动分开，两种模式沿用同一[样本启动顺序](#样本启动顺序) |
| PE32 thread | 持有后端静态 TLS，管理线程自有栈、日志及 Uc 登记 | `runtime_thread_open` 取得线程资源，`runtime_thread_entry` 复用或创建 Uc，`runtime_thread_detach` 负责退出回收 |
| PE32 context | 原 x86 现场及线程配对 | `context_env_close` 负责锁内摘链、锁外组织各方回收，最后清空线程定位槽 |
| WoW64 context / exception | AMD64 现场、异常记录、NX 输入和故障投递 | 与 x86 交回同一 Uc，按输入来源选择导入路径 |
| API / call | 按位数分别持有定义、索引和签名图 | 原 x86 定义保持不变，PE32 call 统一观察返回，原登记方解释签名 |
| WoW64 专用 handler | 实现受监控 NT 函数及其 AMD64 依赖 | 同一函数的普通入口与 syscall 入口共用业务主体，保持原有干预语义 |
| Unicorn / execute | 维护实际 CS 描述符、译码、寄存器和公开 context | SDK 导出与 Get/Set 直接转换同一 Uc，NX 交回沿用静态 TLS 单次输入 |
| memory / region / cache | 高地址访存、原子操作、region 读写与缓存同步 | 32 位与 64 位表独立发布和回收，缓存失效由原完成点发布 |
| common / trace / 归档 | 跨 ABI 资源取得与归还、日志和文件输出 | 专用 AMD64 代码借用原有状态，系统调用目标只取自初始化解析的 x64 ntdll |
| WoW64 构建 | 专用 AMD64 OBJ、固定 ABI 调用点、重定位及展开信息 | PE32 持有线程记录和 Uc，AMD64 专用对象按本机布局编译，PE32+ 后端独立构建 |

## 12. 初始化与模块协作

**进程初始化**接入现有[初始化顺序](modules/L3-loader/init.md#初始化顺序)。在本项目支持的 WoW64 环境中，系统已加载 x64 ntdll。初始化直接定位该映像，解析全部所需函数，再登记展开信息、注册 x64 VEH 和关联 AMD64 NT 签名。无需探测模块是否可用、另行装载或设置 x86 降级路径。x86 的异常处理、API 与 syscall 监控仍按原流程工作。进程初始化完成前不执行样本。

```mermaid
sequenceDiagram
    participant L as PE32 loader_backend_init
    participant W as WoW64 专用代码
    participant N as 本进程 x64 ntdll
    participant C as context / exception
    participant A as PE32 API / call
    L->>L: common、trace、平台与 32 位 region 表初始化
    L->>W: wow64_ntdll_init，定位已加载的 x64 ntdll
    W->>W: 解析并绑定所需的 x64 函数
    W->>N: 登记专用 AMD64 代码的展开信息
    W->>W: 初始化独立的 64 位 region 表
    W->>W: 取得 AMD64 SDK 布局参数
    L->>C: context_init，沿用 x86 SDK 布局
    C->>C: 保留原 HOST 主动接入流程及 x86 VEH 登记
    C->>W: 登记 WoW64 专用 AMD64 VEH
    W->>N: RtlAddVectoredExceptionHandler
    L->>C: runtime_exception_init，保留 x86 未处理异常通知
    L->>L: 完成原有系统、时间、硬件及进程初始化
    L->>A: api_init，保留 x86 模块、handler 与签名
    A->>W: wow64_api_init
    W->>W: 按普通地址和服务号分别关联 AMD64 签名及 handler
    W-->>A: AMD64 独立索引可供查询
    A-->>L: 初始化返回，进入原 Uc 构造流程
```

**线程初始化**沿用[后端静态 TLS](#33-teb-视图与环境消费)。进程级入口、展开信息、异常登记和监控索引供所有线程使用，线程接入时不再解析或登记。后端 `DLL_THREAD_ATTACH` 不承担线程环境初始化。

| 线程进入方式 | 环境处理 |
|---|---|
| HOST 主动接入 | 保留原 x86 构造和首次切出前的准备，首次 NX 复用已有环境 |
| 受管 NX 且本线程环境尚未初始化 | 对应模式的 VEH 保存输入，[离开 VEH 后](#104-输入保存交回和结果消费)沿 PE32 线程管理流程按 GUEST 来源初始化一次 |
| 受管 NX 且环境已初始化 | 沿用原环境，根据实际续行和 Uc 的持有情况继续接入或恢复 |
| 普通 ABI 交接或改变 CS | 保持同一线程记录、TLS 和 Uc，按实际模式使用对应现场 |
| 关闭 Uc | 撤销缓存登记、清空 Uc 槽并回收待返回记录，保留配对及线程自有资源 |
| 已配对线程退出 | 结束消费者，回收剩余记录和线程自有资源。随后在身份索引锁内摘链，锁外回收现场存储、身份句柄和记录，最后清空定位槽 |

布局查询、展开登记和 VEH 注册调用若实际返回错误，由调用方按[已有诊断边界](modules/L1-common/trace.md#致命终止)处理。线程环境分配与 SDK 初始化的失败由 context 在 VEH 外按同一边界处理。VEH 内不分配资源，环境安装期间不执行初始化。

## 13. 实际回归范围

独立 AMD64 目标 [`test_wow64_region`](guide.md#windows-与-wine-功能回归)只验证双表元数据的登记、分段查询与快照可见性。地址是测试输入的数值，覆盖范围不含进程中的实际高地址映射、跨位数接入或混合执行。

以下为完整扩展的回归目标，分别在原生 Windows WoW64、固定修补 Wine 新 WoW64、原生 x64 后端运行。固定 Wine 以项目补丁和实际构建源码为依据，保留原 x64 后端的独立回归。

| 场景 | 实际观察的结果 |
|---|---|
| 同一 Uc 反复跨模式 | CS、译码及寻址随实际转移改变，寄存器和样本调用关系连续 |
| 原生回调和 handler | 系统异常回调及 handler 直接使用原生寄存器和栈帧，不增加参数中转。同位数函数直接调用 |
| 独立布局 | x86 保持原有接口与对象宽度，AMD64 现场、NX 输入、索引和签名由对应的 AMD64 单元解释 |
| x86 → x64 → x86 的 HOST 访存与缓存调用 | 两次调用各由调用方交接，缓存函数返回 AMD64 访存调用点，访存函数再返回原 x86 调用点，参数、对齐、寄存器和返回值符合各自原型 |
| 两套上下文与 TLS 系统槽 | 只有 HOST↔GUEST 保存恢复线程现场；普通函数、helper、handler 及 x86↔x64 ABI 调用不写两端保存槽 |
| 进程初始化 | 定位 x64 ntdll、解析所需函数后再登记展开信息、AMD64 VEH 和 NT 签名，后续线程共享结果 |
| 样本启动 | 两种模式下 `init=True` 都先依次执行 TLS callback，DLL 再执行 DllMain，成功后才调用显式目标。省略目标时不重复调用 DllMain |
| 首次受管 NX | x86、AMD64 分别由本模式 VEH 保存来源，均由 PE32 线程管理在 VEH 外接入，HOST 已主动接入的线程复用已有环境 |
| 线程环境复用 | 后续 NX、Uc 关闭后再次接入及 GUEST 模式变化均保留原配对环境 |
| NX 来源期限 | 在系统来源失效前保存至静态 TLS，线程初始化保留本次输入，HOST 只导入有效组 |
| 目标 CS 与当前线程恢复 | HOST 和 GUEST 的 x86 目标经 32 位 `NtContinue` 恢复，AMD64 目标经 64 位入口恢复，各自到达真实 PC/SP |
| 普通 HOST 切出 | 两种 GUEST 目标共用 AMD64 HOST 捕获点。GUEST 中途换模式后触发 NX，恢复本次捕获的 HOST 续行，Uc 接收实际来源 |
| 活跃 HOST 续行 | 主执行循环使用本次捕获的 AMD64 续行。PE32 的 x86 首次入口、局部同步调用及暂停采集使用各自的实际现场格式 |
| 样本 32 位 TLS | 同一线程从 x86 进入 AMD64 再返回时，样本始终访问原 PE32 TLS 数据块，期间的写入在返回后仍可见 |
| HOST 实际续行 | GUEST 使用原生高寄存器后，恢复 HOST 自己的系统续行值，HOST 的后续普通 Windows 调用正常 |
| 双 TEB 视图 | 各按实际字段宽度保存、安装和仿真改道；GUEST 看到自己的栈边界、错误值及 x86 SEH，系统 TLS 根保持系统管理 |
| 停止继续与 Unicorn context | 两种模式、callback 和展开中停止后恢复同一逻辑 CPU |
| 完整寄存器与 x87 | GPR、XMM/YMM 高寄存器及 x87 在实际原生往返后保留所需值；x86 部分输入不覆盖缺席高位 |
| R12–R15 与后端定位 | 样本可自由使用这些寄存器，原生交回仍由 TLS 定位同一 Uc |
| region 可见范围 | AMD64 登记的低地址范围两种模式均可见。`uc.mem_regions()` 在 x86 只返回低地址，在 AMD64 返回两张表的范围。切换模式不删除登记，显式地址读写保持完整宽度 |
| region 跨界与回收 | 跨 4 GiB 的变更分别更新两张表。AMD64 借用 32 位旧表期间，该版本保持有效，64 位表可独立回收 |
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
| Suspend/Get/Set/Resume | 样本安排调用顺序和同步。x86、AMD64 分别从对应槽恢复 HOST 现场和调试组，保留 Get/Set 对 Uc 的修改 |
| 公开 UC 内存接口 | 高地址复制的实际失败在 AMD64 局部边界返回原 UC 结果，保护恢复、已完成前缀、映射及关闭保持原完成点 |
| x86 及原生 x64 后端 | 保留原有完整 API/syscall、反调试、时间、硬件、WMI/DXGI、传感器及日志能力 |
| WoW64 的 AMD64 NT 监控 | WoW64 专用 handler 保持原有干预语义，日志按 AMD64 签名取值，所有 AMD64 系统函数取自同一 x64 ntdll |

本表定义实施后的功能回归，不表示本轮已经实施或运行这些场景。

## 14. 依据和后续归档

- [文档入口](README.md)、[架构](architecture.md)：已有模块、执行要素及状态所有权。
- [context](modules/L2-runtime/context.md)、[execute](modules/L2-runtime/execute.md)、[thread](modules/L2-runtime/thread.md)、[exception](modules/L2-runtime/exception.md) 说明 HOST/GUEST 交接、NX 单次输入、SDK 现场与有效组合并、公开执行、线程生命周期及异常边界。
- [API](modules/L2-runtime/api.md)、[handler](modules/L2-runtime/handler/handler.md)：登记、目标签名、统一调用与日志、业务处理责任。
- [memory](modules/L2-runtime/memory/memory.md)、[region](modules/L2-runtime/memory/region.md)：真实分配、权限完成、执行归属及发布回收。
- [uc_memory](modules/L2-runtime/memory/uc_memory.md)、[access](modules/L2-runtime/memory/access.md)、[atomic](modules/L2-runtime/memory/atomic.md)、[cache](modules/L2-runtime/memory/cache.md)：连续区间查询、TLB 交付、实际访问、公开 UC 内存、原子及代码变更同步。
- [Python 接口](python.md)、[构建与运行](guide.md)：当前脚本使用方式、混合位数仿真及 AMD64 对象承载的构建入口。
- [WoW64 系统参考](windows/wow64.md)、[平台与版本](windows.md#平台与版本依据)：系统转换、实际调用帧及第 4.3 节版本观察的适用范围。
- [Wine 源码获取](../scripts/fetch-wine.sh)、[Wine 构建](../scripts/build-wine.sh)及[项目补丁范围](guide.md#wine-构建与运行)。
- Git `0c643ff:src/backend_del/`、`0c643ff:scripts/pack-native-object.ps1`：第 4.4 节限定的局部寻址、调用、SEH 与 COFF 操作参考；不作为当前执行模型的依据。
- [Microsoft x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[XSTATE 定位](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature)、[动态函数表](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtladdfunctiontable)：实际 ABI、系统扩展现场及展开接口依据。

通过审阅的完整声明和流程最终纳入各所属模块；本文不长期与模块契约并列维护另一套权威定义。
