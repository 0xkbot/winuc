# execute：公开执行入口与宿主续行

## 用途

公开 `uc_emu_start` 和 loader 准备的 RUN 经 `uc_emu_start_internal` 使用 `runtime_execute`。它在所属线程的 HOST 上运行唯一 Uc，消费内层退出，并在公开返回后保留 GUEST 现场供继续。实例接入和线程期限归 [thread](thread.md#guest-实例接入与初始化)，现场交接归 [context](context.md#线程上下文切换)。

## 类型与接口

执行与内部协作声明归 `execute.h`，实现归 `src/backend/runtime/execute.c`。

### 执行与资源公共声明

```c
/* 当前线程 HOST 执行段；仅借用 uc，建立并结束本次实际 HOST 续行。
 * 同步运行，可等待Windows；退出结果由原UC执行核心消费，不回收在途GUEST帧。
 * 内层实际退出将本次原生目标、系统门或hook未消费的UC故障交给本HOST循环，
 * 按实际分支直接处理，不转成请求队列；只运行本线程唯一Uc。 */
void runtime_execute(uc_engine * uc);
/* 所属线程 HOST；调用方已保证 Windows/其它线程不再使用该实例资源。
 * 同步释放本实例拥有的资源，不执行 guest 或取消 Windows 调用；具体关闭顺序见实例关闭。
 * 返回时本实例的后端资源已释放，调用方随后进入原 UC 销毁。
 * 依次撤销已有缓存登记、清空 Uc 槽、调用 call_close、释放脚本 reservation 和本实例取得的样本栈。
 * 首次 NX 的 HOST 栈归 thread TLS，不并入 Uc 栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
void runtime_close(uc_engine * uc);
```

### GUEST 故障投递薄入口

`runtime_execute` 消费仿真故障后调用 `runtime_exception_deliver`。投递输入、真实调用帧和借用期限见 [exception](exception.md#仿真指令故障向-windows-投递)。

### 进程期样本映像事实

runtime 消费 loader 发布的进程期样本事实。其中 `handler/process.h` 交付进程查询所需的 `runtime_image_module` 和 `runtime_image_path`，生命周期见 [装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属)和[映像状态](../L3-loader/image.md#状态)。

### Unicorn CPU 数据接口

架构集成通过本段接口读写同一 Uc 的 CPU 数据，具体实现见 [Unicorn x86 CPU 补丁](../../../patches/unicorn/win-integration/qemu/target/i386/unicorn.c.patch)。

```c
/* Uc 的 CPU 初始化阶段建立虚拟段缓存、自有 GDT 和 Windows 浮点初态。 */
void uc_win_cpu_attach(uc_engine *uc, const BYTE *teb);
```

```c
/* HOST/GUEST 当前调用帧、无项目锁、非 VEH；按统一内部接口普通访问已建立 CPU。
 * uc/state 仅本次借用，不执行 Uc、guest 或 hook，不切线程上下文，无分配或等待协议。
 * 跨线程访问由样本维持目标CPU同步及有效期，后端不预检或补同步。
 * CPU传输值：gpr/pc/eflags来自同一Uc；fx为FXSAVE的ST/XMM及控制状态，
 * FIP/FDP按实际CS解释；ymmh仅传递已有AVX上半部，segment[6]提供选择子和展开缓存。
 * get填写调用帧对象；set安装逻辑寄存器、段缓存及译码标志，均不安装硬件现场。
 * 不为返回日志或跨线程数据访问扩大现场采集。 */
void uc_win_cpu_state_get(uc_engine * uc, runtime_cpu_state_t * state);
void uc_win_cpu_state_set(uc_engine * uc, const runtime_cpu_state_t * state);
```

```c
/* execute.h 的架构集成接口；hardware_query_cpuid 借用本线程唯一 Uc 调用。
 * 此入口在本线程当前的 HOST 或 GUEST 上下文中只读已建立的型号数据。
 * 调用时不持有项目锁，也不在 VEH 中执行；
 * 不运行CPU、guest或用户hook，也不切换ABI或HOST/GUEST。
 * leaf/sub来自本次CPU指令或处理器查询；regs为调用方四槽，依次写EAX/EBX/ECX/EDX，
 * 只交付型号原始结果，不应用画像。 */
void uc_win_cpuid(uc_engine * uc, unsigned leaf, unsigned sub,
    unsigned * regs);

```

### 型号原始数据

`uc_win_cpuid` 交付 Uc 型号原始值。需要统一画像的指令和 API 在各自调用点消费 `hardware_query_cpuid`，见 [处理器能力与 CPUID](handler/hardware/hardware.md#处理器能力与-cpuid)。

### UC 执行核心内部声明

```c
/* uc_priv.h 声明，Unicorn 补丁的 cpu-exec.c 实现。当前 HOST 内层执行调用，
 * 设置 uc->exit_request 并通知逻辑 CPU；调用点负责所需的现场同步及离开内层。 */
void uc_win_request_exit(uc_engine *uc);

/* 当前 HOST 调用帧，按原 UC 延迟初始化并安装 RUN 的实际 CS、PC 和 SP。
 * AMD64 从 amd64_args 借用四个机器字写入寄存器。x86 参数已由 loader 写入栈。 */
uc_err uc_win_prepare_run(uc_engine * uc, uintptr_t pc, uintptr_t sp,
    const uintptr_t * amd64_args);

/* Unicorn 私有执行核心：所属 Uc 的本线程、HOST 入场，无项目锁、非 VEH。
 * uc 仅借用；begin 是起始 VA，接管实例的 until 为零时没有单一停止地址。
 * timeout 为微秒，count 为原 UC 指令限制。
 * 同步执行并可能等待原生调用、callback 或本轮计时线程；正常返回沿原 UC 收尾。
 * 返回原 uc_err；不转移 Uc 所有权，停止后的 CPU 和在途 GUEST 帧仍由实例保留。 */
uc_err uc_emu_start_internal(uc_engine * uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count);
```

### 接管实例的执行计时

非零 `timeout` 使用本次执行的计时线程。`emu_start` 以计时线程进入时取得的单调时钟为起点，RUN 以目标入场为起点。Windows 按剩余预算等待完成事件，超时参数按 100 ns 向上取整。到期请求 `uc_emu_stop`，见[停止与继续](#停止与继续)。实际计时资源失败沿 [common](../L1-common/trace.md#致命终止)终止。RUN 的目标与工作线程等待见[启动帧与实际调用点](../L3-loader/init.md#启动帧与实际调用点)。

```mermaid
flowchart LR
    START["本次执行启动计时"] --> EVENT["Uc 持有本次完成事件"]
    START --> THREAD["原线程句柄由计时线程记录持有"]
    EVENT -.-> WAIT["计时线程借用事件，以剩余预算等待"]
    WAIT -->|预算用尽| STOP["请求 uc_emu_stop"]
    END["本次目标返回 / 公开停止 / 错误退出后的计时收尾"] -->|发送完成信号| EVENT
    END --> JOIN["等待实际线程退出"]
    THREAD -.-> JOIN
    JOIN --> RELEASE["关闭线程句柄和完成事件"]
```

### 同一 Uc 的逻辑执行模式

PE32 接管实例以 `UC_MODE_32` 创建，虚拟 CPU 在长模式的 x86 兼容子模式启动。仿真期间，当前 CS 的描述符决定下一段代码按 x86 还是 AMD64 译码。两种模式共用同一逻辑 CPU、虚拟寄存器和仿真执行循环。真实线程在 x86 HOST 执行 Unicorn，需要高地址访问时通过固定原型短暂进入 AMD64 HOST。PE32+ 按原 AMD64 初态启动，普通 Unicorn 实例保留上游行为。

`uc_win_cpu_attach` 在装载平台段缓存前设置虚拟 CPU 的长模式能力及 EFER。x86 → AMD64 和 AMD64 → x86 的转移都在同一逻辑 CPU 上重新装载 CS，再按指令语义继续到目标 PC。Unicorn 复用 `cpu_x86_load_seg_cache` 更新执行标志。当前模式对该逻辑 CPU 的后续执行持续生效，跨越函数、模块和翻译块；翻译块查找及需要区分 GUEST 模式的后端路径都读取该状态。纯仿真的远跳在 Uc 内完成，实际进入原生 GUEST 时才捕获 HOST 续行。

远跳重新装载 CS 和 PC 时沿用同一组通用寄存器。进入 AMD64 后，指令可以访问完整操作数和 R8–R15 等扩展寄存器。新建 Uc 时通用寄存器存储初始化为零，后续指令、寄存器写入和导入现场各按自身语义更新现值。AMD64 远跳入口直接消费这些现值。

PE32 默认 GDT 包含当前线程的实际用户段和 AMD64 HOST 代码段。新 Uc 可通过默认表在 x86 与 AMD64 间仿真远转移，包括首次经 x86 或 AMD64 NX 接入的 Windows 线程。调用方通过公开接口写入 GDTR 后，虚拟 CPU 使用该外部表，包括 4 GiB 以上的表。表地址在寄存器读写和纯 CPU 快照中保持完整宽度，调用方负责表在使用期间的存储。AMD64 模式的受管指令和数据可使用 [HOST 高地址内存路径](memory/uc_memory.md#amd64-host-地址访问)。已配对线程的普通 AMD64 GUEST 调用与受管 NX 交回沿 [AMD64 原生往返](context.md#已配对线程的-amd64-原生往返)。

```mermaid
flowchart TD
    A["HOST：runtime_thread_init_guest → uc_win_cpu_attach<br/>加载平台初始 CS"] --> B["同一 Uc 的段缓存与执行标志"]
    C["仿真远转移或公开 CS 写入<br/>加载虚拟表中的目标描述符"] --> B
    D["uc_context_restore<br/>恢复已保存的段缓存和执行标志"] --> B
    B --> E["按当前 CS 和 PC 选取翻译块<br/>执行对应模式的指令"]
    E -->|远转移| C
    E -->|指令前 hook 恢复快照，取指位置或译码条件变化| D
    E -->|到达 until 或停止| F["返回调用方，保留当前 CPU"]
    F -->|保存后恢复| D
    F -->|emu_start 续行| B
```

CPU 传输类型 `runtime_cpu_segment_t`、`runtime_cpu_state_t` 归 `context/state.h`，完整定义见 [CPU 现场与平台类型](context.md#cpu-现场与平台类型)。数值传输结构保留 16 组寄存器，x86 系统现场只导入和导出其实际表示的组。Windows 输入只合入实际提供的有效组，具体规则见[现场导出、导入与 HOST 续行捕获](context.md#现场导出导入与-host-续行捕获)。Uc 持有完整虚拟寄存器，公开快照独立保存其副本。

#### 平台初态数据

CPU attach 从进程的[初始段模板](context.md#初始段模板与线程绑定)和当前配对线程的实际环境构建本实例段缓存及默认 GDT。PE32 的附加 AMD64 描述符供后续装载 CS 使用。首次 NX 和后续交回按本次 Windows CONTEXT 的有效组读入实际选择子和描述符。Unicorn 持有本实例段表至 CPU 释放，真实 Windows GDT 与 TEB 由系统持有。公开段寄存器写入按当前 GDTR/LDT 的实际描述符更新段缓存。PE32 的公开寄存器和离线快照在读取超出 x86 HOST 寻址范围的描述符时，使用既有 [AMD64 HOST 复制入口](memory/uc_memory.md#amd64-host-地址访问)。无效描述符、段权限错误及局部处理器捕获的读取异常沿 UC 寄存器接口返回 `UC_ERR_EXCEPTION`。实际复制异常的系统分派遵循该复制入口的边界。仿真指令仍通过原 guest 访存语义加载描述符。

Windows/Wine 接管实例在 CPU attach 时一次性设置浮点初态。x87 的 `FCW` 为 `0x027f`，`FSW` 和 `TOP` 为零，八个栈槽都为空。SSE 的 `MXCSR` 为 `0x1f80`。两者屏蔽浮点异常并舍入到最近，x87 使用双精度。公开寄存器写入、快照恢复和后续原生交接沿用该 Uc 的实际浮点状态。Windows 线程首次从受管 NX 接入时，系统交付的有效现场组覆盖对应初值。控制位的系统依据见 [Windows x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention#fpcsr)。

`emu_start(begin, ...)` 写入本次起点，保持当前 CS。恢复快照后以保存的 PC 继续时，译码沿用快照中的模式。新的停止地址按[翻译块边界](memory/cache.md#代码一致性)生效，快照不保存本次执行限制。

### 创建配置与当前模式

公开接口 `uc_query` 的 `UC_QUERY_MODE` 查询和 `uc_ctl_get_mode` 均返回 Uc 的创建配置。[公开内存枚举](memory/uc_memory.md#公开内存枚举)通过下列内部接口取得本次 GUEST 逻辑模式。进入不同代码段不会改写创建配置，快照恢复也不按创建配置重置 CS。

```c
/* HOST 普通帧，只读借用本次传入的 Uc，AMD64 返回 true，x86 返回 false。
 * CPU 尚未初始化时按创建模式判断，不触发初始化。
 * 已初始化时每次读取同一逻辑 CPU 的当前模式，不缓存结果。
 * 不运行 Uc 或 hook，不改变 HOST/GUEST 归属。 */
bool uc_win_guest_is_amd64(uc_engine *uc);
```

### 公开虚拟寄存器与快照

Windows/Wine 接管的 `UC_ARCH_X86` 实例可通过 `uc_reg_*` 读写同一 GUEST 逻辑 CPU 的完整虚拟寄存器。由它保存的 `uc_context` 通过 `uc_context_reg_*` 独立读写快照。两者的单项与批量接口使用相同的寄存器 ID、宽度和别名规则。普通未接管 Unicorn 保留原接口行为。

| 寄存器 | 每项 C 接口传输宽度与含义 |
|---|---|
| RAX–R15、RIP、RFLAGS | 8 字节，两种创建模式均可访问。别名按各自宽度读写 |
| XMM0–15、YMM0–15 | 分别为 16、32 字节，XMM 对应同号 YMM 低 128 位 |
| FP0–7、ST0–7 | 各 10 字节，FP 按 x87 物理槽编号，ST 按栈顶 TOP 的相对位置编号 |
| 段选择子 | 2 字节。选择子写入沿用上文的描述符与段缓存规则 |
| GDTR | `uc_x86_mmr`，两种创建模式均按完整 64 位基址和 16 位实际界限访问 |
| CR、DR、FS_BASE | 原有寄存器按创建模式取宽度，`UC_MODE_32` 为 4 字节，`UC_MODE_64` 为 8 字节 |
| GS_BASE | 8 字节，含 `UC_MODE_32` 接管实例 |

`UC_MODE_32` 下写原有 32 位通用寄存器或 EIP 会清零对应完整寄存器的高 32 位，写 IP 则将 16 位值零扩展到 RIP。写 8、16 位通用寄存器别名只修改所选位。新增的 AMD64 别名沿用 AMD64 的公开寄存器接口语义。这些规则只约束接口写入，仿真指令仍按指令语义执行。FS_BASE 和 GS_BASE 只读写虚拟段基址，不改动真实线程环境。

`uc_context_save` 将完整虚拟寄存器和段缓存复制到新分配或复用的快照。快照写入只修改该副本，`uc_context_restore` 将保存的状态装回目标 Uc。保存、更新、恢复和离线 GDTR 访问遵循[自有段描述符表与 context](#自有段描述符表与-context)的所有权和重定位规则。读写高寄存器不改变当前模式。离线写入 CS 只更新快照的段状态，恢复时才影响目标实例。指令前的 CODE hook 恢复快照时，如果 PC、CS 基址或译码标志发生变化，退出当前翻译块，从已恢复的 CPU 重新取指。即使 PC 相同也要按新模式译码。仅改变普通寄存器时，当前指令直接使用恢复后的值。Python 取值见[查询模式与离线读取寄存器](../../python.md#查询模式与离线读取寄存器)。

### 自有段描述符表与 context

项目的 Windows 构建将 `uc_context` 首址及其 `data` 起点都按 16 字节对齐，满足 `CPUX86State` 的访问要求。离线寄存器接口直接读写快照中的 CPU 数据，无需为每次访问复制整份快照。

`UC_MODE_WIN_MANAGED` 是寄存器访问使用的私有模式位，用于选择 Windows 接管的寄存器访问规则。公开查询继续返回 Uc 创建时的模式。

```c
#define UC_MODE_WIN_MANAGED (1U << 30)
/* 恢复虚拟 CPU 并按快照的段表归属设置 GDTR。 */
uc_err uc_win_context_restore(uc_engine *uc, uc_context *context);
```

C 调用方用 `uc_context_alloc` 取得的快照由 `uc_context_free` 释放。默认只保存 CPU 时，调用方也可自备首址按 16 字节对齐、容量至少为 `uc_context_size(uc)` 字节的缓冲区，直接调用 `uc_context_save`。保存时由 UC 写入架构、模式和数据长度，调用方无需填写私有字段。保存成功后可独立读写快照或用 `uc_context_restore` 恢复，最后由调用方回收自备存储。

纯 CPU 快照的 bytes/pickle 搬移适用于项目版本、构建位数、CPU 架构和创建模式均相同的布局。旧版原始快照不保证兼容。Python 绑定在 pickle 重建时取得并持有对齐存储，随快照释放。私有字段偏移由 C 布局决定，绑定只搬移整份数据。

包含 `UC_CTL_CONTEXT_MEMORY` 的快照持有 UC 内存视图 `fv` 及相关内部资源引用，只能在同一 Uc 上按原有条件保存和恢复，沿用 `uc_context_alloc` 与 `uc_context_free` 管理生命周期。自备缓冲及独立搬移约定仅适用于纯 CPU 快照。UC 内存快照不提供 Windows 进程回滚。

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

execute 提供待交接的 GUEST 寄存器以及仍存活的 HOST 调用帧。[context](context.md#线程上下文切换)负责保存来源、安装目标、处理跨模式现场与恢复落点。当前线程原生往返、同步访存与原子操作分别在实际调用帧交接。已暂停目标的交接入口与调用顺序见[线程控制](handler/thread.md#线程职责)。

## 执行入口与宿主续行

用户 hook 直接或间接启动 `emu_start`、`run` 或同线程另一 Uc 均不支持，待 hook 和本次执行返回后再启动。hook 内 `emu_stop` 提交停止请求。接管实例在单出口模式下以 `until=0` 表示没有地址停止条件。到达 VA 0 时沿实际取指流程继续。启用多出口时按显式地址列表匹配。执行入口沿原 UC 处理 begin、count、timeout、hook 异常和 `uc_err`。原生往返沿原执行循环继续使用本次限制。

GUEST 目标准备完毕后，由实际切出的 HOST 帧捕获续行，保存到[唯一 HOST 现场槽](context.md#host-现场的唯一存储)。Windows 调用受管 callback 时，经 [NX](context.md#nx-交接)恢复 HOST，原循环在同一 Uc 仿真 callback。退出受管代码时切回 GUEST，沿原 Windows 调用帧续行。

## 公开执行与返回

### 真实调用返回与异常

| 交回或退出条件 | HOST 的消费动作 |
|---|---|
| loader 启动帧正常完成 | 目标返回现场已交给 Uc，`runtime_execute` 消费 `emulation_done`，跳过 NX 导入并结束本轮执行 |
| 受管 NX 交回 | 导入实际可用现场，`call_return` 以交回 PC 观察返回后继续仿真，见 [API 调用与返回](api.md#调用与返回控制流) |
| 到达系统未处理回调且具备通知消费者 | 导入故障现场，由 `runtime_exception_log_unhandled` 写线程日志，清除当次事件，原绑定以 `UcError(UC_ERR_EXCEPTION)` 通知 Python。待返回记录与在途 GUEST 帧仍保留。 [通知条件](exception.md#未处理异常通知) |
| 系统实际终止 | 沿 Windows/Wine 原路径，Python 可能收不到返回，[系统分派](exception.md#系统分派与未处理通知) |

### 事件处理

`win_exit` 交付本轮内层退出事实。`vm_start` 返回后，HOST 取出 `kind` 并置为 `NONE`。原 UC 已停止或出错时直接结束本轮。需要原生交接的分支各取得一次 CPU 现场。故障的原 hook 消费规则见[异常主流程](exception.md#函数控制流交接图)。syscall 的指令种类与原续行来自事件载荷，PC 和 SP 来自同一 Uc。

## 函数控制流交接图

### 执行调用与内层退出

```mermaid
flowchart TD
    ENTRY["uc_emu_start 或 loader 准备的 RUN"] --> CORE["uc_emu_start_internal"]
    CORE --> LOOP["HOST：runtime_execute<br/>runtime_cache_sync → uc->vm_start"]
    LOOP --> EXIT["取走 win_exit.kind，置为 NONE"]
    EXIT -->|已停止或有 UC 错误| RETURN["结束本次 HOST 续行有效期<br/>原 UC 收尾，等待已启动的计时线程，返回 uc_err"]
    EXIT -->|NONE 且 PC 仍受管| LOOP
    EXIT -->|NONE 且 PC 离开受管范围| CALL["call_prepare_ordinary"]
    EXIT -->|SYSCALL| SYS["call_prepare_syscall"]
    CALL --> SWITCH["context_switch：安装 GUEST 现场与环境"]
    SYS --> SWITCH
    EXIT -->|CPU_FAULT 或 MEMORY_FAULT| FAULT["CPU 故障先转换并提交 PC，访存沿用已形成记录<br/>runtime_exception_deliver：同一交接进入 GUEST 投递"]
    SWITCH --> GUEST["GUEST：按实际 ABI 执行<br/>Windows 处理真实调用、返回、callback 和异常"]
    FAULT --> GUEST
    GUEST -->|受管 NX、启动帧完成或系统未处理通知交回| BACK["恢复原 HOST 续行"]
    BACK -->|emulation_done| RETURN
    BACK -->|其余返回| IMPORT["将实际交回现场合入同一 Uc"]
    IMPORT -->|UNHANDLED| ERROR["记录通知，清除事件<br/>uc_err 为 UC_ERR_EXCEPTION"]
    ERROR --> RETURN
    IMPORT -->|普通交回| OBSERVE["call_return 观察本次 PC"]
    OBSERVE --> LOOP
```

### 真实 callback 与域内函数调用

GUEST 真实调用进入受管 callback 的往返见[执行入口与宿主续行](#执行入口与宿主续行)。日志、CPUID、region 发布和归档按当前调用环境使用承载 ABI 的内部布局和外部原型。涉及真实 Windows 读写的[访存入口](memory/uc_memory.md#真实地址访存模型)在 GUEST 完成访问，正常完成后交回原内层调用点。系统异常沿[异常处理范围](exception.md#异常处理范围)处理。

## 执行边界

公开执行只控制当前 Uc。其它线程由 Windows 调度，操作同步及资源期限由样本和脚本负责。原生调用阻塞时的停止与再次执行见[停止与继续](#停止与继续)。

### Unicorn 集成补丁

Windows 集成阶段在 [Unicorn 执行核心](../../../patches/unicorn/win-integration/qemu/accel/tcg/cpu-exec.c.patch)和[访存路径](../../../patches/unicorn/win-integration/qemu/accel/tcg/cputlb.c.patch)接入后端。普通写 hook 请求停止时在写入前退出，实际访问失败时立即退出。补丁按上游源文件组织，应用顺序见 [Windows 构建](../../guide.md#windows-构建)。

接管实例由 `win_tb_entry` 在进入翻译块时处理停止地址、指令预算和异步退出。翻译块包含 BLOCK 回调时，在回调返回后再次消费该回调产生的退出请求，使 `emu_stop`、改写 PC 或当前块失效在第一条指令执行前生效。

x86 接管的 CODE 和 BLOCK 回调由译码器直接交付当前 TB。MEM 回调沿 JIT 返回地址定位。每个回调返回按[当前指令退出边界](memory/cache.md#仿真停止与重新翻译)消费实际缓存变更、退出请求和当前 TB 状态。

[CODE hook 长度补丁](../../../patches/unicorn/code-hook-size/qemu/target/i386/translate.c.patch)在生成 CODE 回调时取得长度参数对应的 TCG 操作，由译码出口直接回填。接管实例在非法或未知编码处报告已消费的字节数。译码因指令超过 15 字节而结束时，长度为 `0`。

### 寄存器倒数循环

接管实例的 x86 TCG 按当前 GUEST 的代码段和译码出的操作宽度识别 32 位及 64 位寄存器倒数。支持从块首开始的 `LEA reg,[reg-1] → TEST reg,reg → JNZ 块首`，以及头块仅含 `DEC reg → JMP`、目标块仅含 `JNZ 头块` 的双块循环。参与识别的指令须按实际译码只执行相应的寄存器、标志和分支操作。双块的查找和失效沿[翻译块缓存](memory/cache.md#倒数循环的双块匹配)。

原 TB 入口和退出请求检查通过后，在首条原指令前将大于 `1` 的同宽计数推进至 `1`。接下来的原指令完成最后一轮、设置实际标志并决定跳转，`DEC` 保留原 CF。入口为 `0` 时原指令执行回绕，本轮之后按回边入口的实际计数处理。32 位写寄存器沿原译码的高半部语义。

覆盖循环内指令或块入口的执行 hook、活动 `count`、循环内的 `until` 或多出口、断点和单步继续逐条执行。跳出循环的落点经原入口处理。`timeout` 使用原真实计时器，异步退出沿原 TB 边界消费，停留位置取实际已执行到的指令边界。RDTSCP 忙等、内存轮询和 Windows 等待沿各自执行路径。

### 指令能力

接管实例上 `RDTSC` / `RDTSCP` 的计数取 [runtime_time_tsc](time.md#时间视图公共声明)（`RDTSCP` 的 ECX 沿 Unicorn 原值）。[VEX 译码补丁](../../../patches/unicorn/win-vex/qemu/target/i386/translate.c.patch)在接管实例的 VEX 入口保留 BMI1 / BMI2 编码，其余 VEX 编码走非法指令路径。hook 未处理且属于本后端异常处理范围时，按[事件处理](#事件处理)投递 `STATUS_ILLEGAL_INSTRUCTION`；CPUID 特性交集见 [hardware 的处理器能力](handler/hardware/hardware.md#处理器能力与-cpuid)，原生 API 内部的 AVX 由真实 CPU 执行。

### x64 跳转缓冲区

Unicorn 执行循环以本线程内仍存活的捕获帧的专用跳转返回，不执行 Windows 逐帧展开；构建限定 clang-cl，原因见[编译模式与关键选项](../../guide.md#编译模式与关键选项)。跳转缓冲区沿现有布局保存调用方续行栈、非易失寄存器与浮点控制状态；承载进程按[平台约束](exception.md#平台约束)关闭 CET 用户态影子栈，不保存或恢复 SSP。

## 停止与继续

```mermaid
flowchart TD
    REQUEST["HOST 用户 hook / Python：emu_stop<br/>或原 UC until / count / timeout 条件"] --> NATIVE{"目标仍阻塞在原生调用中？"}
    NATIVE -->|是| WAIT["保留停止请求，待控制返回后端"]
    WAIT --> STOP["HOST：原 UC 消费停止"]
    NATIVE -->|否| STOP
    STOP --> HOLD["保留 Uc CPU、TLS 引用、GUEST 环境和在途栈、pending<br/>其它真实线程按 Windows 调度继续"]
    HOLD --> RETURN["结束本次 HOST 续行有效期<br/>原 UC 收尾，等待本次已启动计时线程，返回 uc_err"]
    RETURN --> AGAIN["再次 emu_start：从当前 PC / 寄存器 / 栈继续<br/>实际切出 GUEST 前捕获新的 HOST 续行"]
    AGAIN --> CONTINUE["普通返回、callback、异常分派与展开沿原 Windows 帧"]
    RETURN --> RUN["新 RUN：按既定参数布置准备新调用<br/>调用方维持旧调用仍使用资源的有效期"]
```

停止位置取实际仿真指令边界。再次执行捕获本次有效的 HOST 续行，新 RUN 的调用方应保留旧调用仍在使用的栈和数据。

## 实例状态

每个真实线程的配对记录至多登记一个存活的 Uc。资源由所属模块直接维护，实例资源以 Uc 为标识，不建立统一实例或执行聚合对象。

以下成员直接加入既有 Unicorn `uc_struct`；它们是后端所需的实例成员，不定义另一份实例或执行对象。CPU 当前 SP 与即时环境栈边界继续由原 CPU 和线程环境持有，不以资源释放字段代替这些值。`uc_struct` 的后端成员在本节与 loader 的[装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属)中完整定义；后端线程元数据的完整定义见 [thread 的后端线程 TLS 统一布局](thread.md#后端线程-tls-统一布局)。

```c
/* WinUc 交给 HOST 的退出事件类别。 */
typedef enum runtime_exit_kind {
    RUNTIME_EXIT_NONE,         /* 无后端退出事件。 */
    RUNTIME_EXIT_SYSCALL,      /* 仿真遇到直接系统调用指令。 */
    RUNTIME_EXIT_CPU_FAULT,    /* 仿真 CPU 异常或软件中断。 */
    RUNTIME_EXIT_MEMORY_FAULT, /* UC hook 未消费的取指或访存故障。 */
    RUNTIME_EXIT_UNHANDLED,    /* Windows 未处理异常回调送达的通知。 */
} runtime_exit_kind_t;

/* 同一 Uc 内交付本次退出事件的数据。 */
typedef struct runtime_exit_input {
    runtime_exit_kind_t kind; /* 选择有效载荷，HOST 取走事件时置 NONE。 */
    union {
        struct {
            runtime_syscall_gate_t gate; /* 原指令类别，决定调用 ABI。 */
            gaddr_t next_pc; /* 原指令后的 GUEST PC，供日志匹配与 handler 续行。 */
        } syscall; /* SYSCALL 的调用准备输入。 */
        runtime_exception_facts_t cpu_fault; /* CPU_FAULT 的架构事实，供转换为 Windows 记录。 */
        EXCEPTION_RECORD64 memory_fault; /* MEMORY_FAULT 待投递，UNHANDLED 供 HOST 报告。 */
    };
} runtime_exit_input_t;

/* uc_struct 内的接管字段。 */
bool win; /* 公开构造或首次线程接入时置为 true。 */
gaddr_t win_stack_allocation_base; /* Uc 自有 GUEST 栈的释放基址，借用系统栈时为 0。 */
runtime_exit_input_t win_exit; /* 本次待交付 HOST 的退出事件。 */
```

`win_stack_allocation_base` 只回答分配归属和释放地址。首次真实线程接入取得的 HOST 栈由 [thread 模块 TLS](thread.md#线程状态与交接接口)直接持有，不写入这个 Uc 字段；Windows 原 GUEST 栈不由后端释放。

配对建立时已发布线程身份记录。公开构造和首次受管线程取得各自的 Uc 后，经 [runtime_thread_register](thread.md#guest-实例接入与初始化) 设置 Windows 接管标志并写入该记录的唯一 Uc 槽。停止、继续、真实 callback 与公开执行返回均不改变槽值；实例销毁前先注销 Uc。记录和身份句柄按线程配对期限保留，不承担系统 TLS 更新，到解除配对才结束有效期。

## 实例关闭

缓存发布者在 cache 叶锁内通过已登记节点消费记录中的 Uc；关闭先摘除缓存节点，再清 Uc 槽，避免仍登记的节点指向已清空槽。两项元数据动作分别在其所属叶锁内完成，不嵌套锁。

公开 Uc 须由构造它的线程在退出前调用 [`uc.close()`](../../python.md#实例关闭)，不能移交其它线程关闭。脚本负责保证关闭时 Windows 调用、callback 和其它线程均已结束对实例资源的使用。线程首次接入时由后端自建的 Uc 随该线程退出，由 [`runtime_thread_detach`](thread.md#线程登记与回收) 销毁。后端不增加预检或取消协议。跨资源关闭顺序与 loader 编排见 [init 的整体关闭](../L3-loader/init.md#整体关闭)。

```mermaid
flowchart TD
    CLOSE["runtime_close：所属线程 HOST"] --> CACHE["已登记时调用 runtime_cache_detach<br/>摘除缓存登记，撤销事件引用"]
    CACHE --> INDEX["runtime_thread_unregister<br/>再清空唯一 Uc 槽，保留配对记录与身份句柄"]
    INDEX --> CALLS["call_close(&tls->call)<br/>释放待返回记录和数组，清空记录栈"]
    CALLS --> MEMORY["memory_script_close(uc)<br/>按 Uc 身份释放自有 reservation"]
    MEMORY --> OWN["释放该 Uc 自有的 GUEST 栈并清除分配基址<br/>uc->win 置为 false"]
    OWN --> THREAD["线程日志、配对记录/身份句柄/HOST 现场、静态 TLS 视图<br/>继续按线程期限存活；系统 TLS 原表及模块块归 Windows"]
    THREAD --> LOADER["交回 loader 整体关闭及原 UC 收尾"]
```

同线程再次构造时，`runtime_thread_register` 在原配对记录中登记新 Uc。[调用记录释放](api.md#调用记录释放)后，新实例从空的待返回记录栈开始，继续使用原线程的日志句柄。即使没有再构造 Uc，[线程退出](thread.md#线程登记与回收)时仍须回收已配对线程持有的资源。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| 公开实例的 GUEST 栈分配失败 | [线程接入](thread.md#guest-实例接入与初始化)记录 `RtlCreateUserStack` 的实际状态，由构造返回 `UC_ERR_NOMEM` |
| 其它不可继续的内部资源失败 | 沿 [common 致命终止](../L1-common/trace.md#致命终止)处理，不包装为样本非法或成功 |
| Python `close` 成功 | 返回 `None`，对象随后不可执行；不运行 finally、不修复样本、不回滚对象或真实内存 |
| 现场安装后未到达目标续行 | 恢复来源环境，在发现处写后端诊断日志并终止，见 [context 转移入口](context.md#转移入口声明) |
| 线程资源回收 / 无公开调用方意外返回 | 见 [thread 的线程登记与回收](thread.md#线程登记与回收)：向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
