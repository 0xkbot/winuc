# execute：公开执行入口与宿主续行

## 用途

execute 是公开执行入口与宿主续行的权威处。`uc_emu_start` 经原 UC 核心 `uc_emu_start_internal` 进入 `runtime_execute` 的本线程 HOST 执行循环，由其保存并结束本次 HOST 续行、消费内层退出，并在公开执行返回后保留现场供继续。公开实例由 `runtime_init` 准备资源，[实例关闭](#实例关闭)时由 `runtime_close` 释放。线程配对和日志等[线程资源](thread.md#线程登记与回收)跨实例关闭保留。

当前真实线程已持有唯一 Uc（定位见 [thread](thread.md#线程状态与交接接口)）；执行面向 Windows 接管实例，接管实例不支持在 Unicorn 用户 hook 内直接或间接再次调用 `emu_start` 或 `run`（见[架构执行边界](../../architecture.md#执行边界)与[执行入口与宿主续行](#执行入口与宿主续行)）。HOST/GUEST 两套线程上下文的基础见[线程上下文基础](../../architecture.md#线程上下文基础)，两者的切换归 [context](context.md#线程上下文切换)。

Windows 异常投递、NX 及未处理通知遵守[异常处理范围](exception.md#异常处理范围)。PE32 按 GUEST 的逻辑模式投递故障。原生往返按 GUEST 目标模式切出，按实际发生 NX 的模式交回。已发布 PE32 模块 TLS 的线程可从首次 AMD64 NX 接入，未处理通知沿 x86 回调。PE32+ 采用本构建的 AMD64 链。

相关实现文档：[context](context.md)、[thread](thread.md)、[exception](exception.md)、[系统调用](api.md#系统调用门与服务号索引)、[cache](memory/cache.md)。

## 类型与接口

执行与内部协作声明统一归 `runtime.h`，实现归 `src/backend/runtime/execute.c`。

### 执行与资源公共声明

```c
/* 本线程在 HOST 中准备已有 uc 的执行资源，调用时不持项目锁，也不在 VEH 中。
 * 取得实例自有样本栈后，在配对记录的唯一 Uc 槽登记借用引用，再由 runtime_thread_open 准备线程资源。
 * 本线程尚无配对时调用 context_env_open(CONTEXT_ENV_ORIGIN_HOST)：保存 HOST 当前非 TLS 环境，建立 GUEST 必要初值和线程身份记录，保持系统 TLS 原表。
 * 不接收映像路径、RVA、init 或 loader 输出，不运行目标入口、TLS 或 DllMain。
 * 首次真实线程 NX 直接使用 runtime 的线程接入路径，不调用最高层 loader 构造。
 * 自有栈分配失败返回 UC_ERR_NOMEM；其它不可继续的实际内部资源失败沿 common 处理。
 * 公开关闭回收实例资源，线程配对保留到线程退出。 */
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
 * 返回时本实例的后端资源已释放，调用方随后进入原 UC 销毁。
 * 依次撤销已有缓存登记、清空 Uc 槽、调用 call_close、释放脚本 reservation 和本实例取得的样本栈。
 * 首次 NX 的 HOST 栈归 thread TLS，不并入 Uc 栈所有权。
 * 线程日志、配对环境和静态TLS视图继续按线程期限存活；进程期映像事实不随Uc关闭清除。 */
void runtime_close(uc_engine * uc);
```

### GUEST 故障投递薄入口

执行循环先消费本次内层退出，再调用 `runtime_exception_deliver` 投递仿真故障，或调用 `context_switch` 继续普通原生执行。故障投递返回到同一 HOST 循环，循环随后按既有路径导入交回现场或消费系统未处理通知。固定投递入口、原始故障现场与借用期限见 [exception](exception.md#仿真指令故障向-windows-投递)。

### 进程期样本映像事实

模块基址、默认入口与主模块身份恢复等进程期事实的定义、写者、消费者和期限归 loader，见 [init 的装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属) 与 [image 的状态](../L3-loader/image.md#状态)。原 `runtime_image_module`、`runtime_image_path` 即其中的映像事实；runtime 只消费装载交付的寻址事实，不另存副本，进程期映像事实不随 Uc 关闭清除。

### Unicorn CPU 数据接口

架构集成通过本段接口读写同一 Uc 的 CPU 数据，具体实现由 Unicorn 集成补丁（`patches/unicorn-win-integration.patch`）承载。

```c
/* Uc 的 CPU 初始化阶段建立虚拟段缓存、自有 GDT 和 Windows 浮点初态。 */
void uc_win_cpu_attach(uc_engine *uc);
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
/* runtime.h 声明，execute.c 实现。HOST 内层已停，非 VEH，无项目锁。
 * out 必须容纳 id 指定的整个寄存器，只借用到本次调用结束。
 * 线程首次接入、日志和故障转换共用，读取失败在发现处记录寄存器及 UC 错误并沿 common 终止。 */
void runtime_reg_read(uc_engine * uc, int id, void * out);
/* runtime.h 的架构集成接口；hardware_query_cpuid 借用本线程唯一 Uc 调用。
 * 此入口在本线程当前的 HOST 或 GUEST 上下文中只读已建立的型号数据。
 * 调用时不持有项目锁，也不在 VEH 中执行；
 * 不运行CPU、guest或用户hook，也不切换ABI或HOST/GUEST。
 * leaf/sub来自本次CPU指令或处理器查询；regs为调用方四槽，依次写EAX/EBX/ECX/EDX，
 * 只交付型号原始结果，不应用画像。 */
void uc_win_cpuid(uc_engine * uc, unsigned leaf, unsigned sub,
    unsigned * regs);

```

### 型号原始数据

`uc_win_cpuid` 只读取调用方借用的 Uc 型号数据，与执行 CPUID 指令、调用用户 hook 及应用画像分开；HOST/GUEST 均在当前调用帧直接访问，不因 Uc 属于 HOST 后端存储而切换上下文。该接口只交付 CPU 型号原始值；运行时的指令及 API 查询在实际调用点直接消费 hardware_query_cpuid 的统一画像结果，属于同一 runtime 功能整体，不增加指令 hook 或共享页回调协议。

### UC 执行核心内部声明

```c
/* 当前 HOST 调用帧，按原 UC 延迟初始化并安装 RUN 的实际 CS、PC 和 SP。
 * AMD64 从 amd64_args 借用四个机器字写入寄存器。x86 参数已由 loader 写入栈。 */
uc_err uc_win_prepare_run(uc_engine * uc, uintptr_t pc, uintptr_t sp,
    const uintptr_t * amd64_args);

/* Unicorn 私有执行核心：所属 Uc 的本线程、HOST 入场，无项目锁、非 VEH。
 * uc 仅借用；begin/until 是本次执行地址，timeout 为微秒，count 为原 UC 指令限制。
 * 同步执行并可能等待原生调用、callback 或本轮计时线程；正常返回沿原 UC 收尾。
 * 返回原 uc_err；不转移 Uc 所有权，停止后的 CPU 和在途 GUEST 帧仍由实例保留。 */
uc_err uc_emu_start_internal(uc_engine * uc, uint64_t begin, uint64_t until,
    uint64_t timeout, size_t count);
```

### 接管实例的执行计时

非零 `timeout` 沿本次执行的既有计时线程交付。`emu_start` 仍以计时线程进入时取得的单调时钟为起点，RUN 使用目标入场的起点。计时线程以剩余预算作为 Windows 对完成事件的原生等待期限，按 100ns 单位向上取整。到期沿 `uc_emu_stop` 请求停止后续仿真，原生 Windows 调用按其实际续行边界交回控制。

启动方持有完成事件和创建取得的实际线程句柄。正常目标返回、公开停止或错误退出时，原计时收尾点发送完成事件并 join，随后关闭线程句柄和事件。执行的完成与返回仍由所属调用帧决定。实际计时资源失败沿 [common 致命终止](../L1-common/trace.md#致命终止) 记录。RUN 目标时间与工作线程等待见 [启动帧与实际调用点](../L3-loader/init.md#启动帧与实际调用点)。

```mermaid
flowchart LR
    START["本次执行启动计时"] --> EVENT["Uc 持有本次完成事件"]
    START --> THREAD["原线程句柄由计时线程记录持有"]
    EVENT -.-> WAIT["计时线程借用事件，以剩余预算等待"]
    WAIT -->|预算用尽| STOP["请求 uc_emu_stop"]
    END["本次目标返回 / 执行收尾"] -->|发送完成信号| EVENT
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
    A["HOST：runtime_cpu_init → uc_win_cpu_attach<br/>加载平台初始 CS"] --> B["同一 Uc 的段缓存与执行标志"]
    C["仿真远转移或公开 CS 写入<br/>加载虚拟表中的目标描述符"] --> B
    D["uc_context_restore<br/>恢复已保存的段缓存和执行标志"] --> B
    B --> E["按当前 CS 和 PC 选取翻译块<br/>执行对应模式的指令"]
    E -->|远转移| C
    E -->|指令前 hook 恢复快照，取指位置或译码条件变化| D
    E -->|到达 until 或停止| F["返回调用方，保留当前 CPU"]
    F -->|保存后恢复| D
    F -->|emu_start 续行| B
```

CPU 传输类型 `runtime_cpu_segment_t`、`runtime_cpu_state_t` 归 `context.h`，完整定义见 [CPU 现场与平台类型](context.md#cpu-现场与平台类型)。数值传输结构保留 16 组寄存器，x86 系统现场只导入和导出其实际表示的组。Windows 输入只合入实际提供的有效组，具体规则见[现场导出、导入与 HOST 续行捕获](context.md#现场导出导入与-host-续行捕获)。Uc 持有完整虚拟寄存器，公开快照独立保存其副本。

#### 平台初态数据

`runtime_platform_t` 定义在 `src/backend/runtime/context/context.h`，完整类型与初态采集接口见 [CPU 与平台声明](context.md#cpu-与平台声明)。

完整平台初态及其段描述符用于后端平台初始化和 CPU attach。PE32 进程初始化的 AMD64 阶段取得实际 CS 选择子、属性和界限，随后由每个 Uc 的 CPU attach 将其登记在本实例自有 GDT。六个活动段缓存来自本线程实际初态，附加的 AMD64 描述符供后续装载 CS 使用。后续现场捕获按本次 Windows CONTEXT 的有效组读取选择子和描述符。Unicorn 持有本实例段表至 CPU 释放，真实 Windows GDT 与 TEB 由系统持有。公开段寄存器写入按当前 GDTR/LDT 的实际描述符更新段缓存。PE32 的公开寄存器和离线快照在读取超出 x86 HOST 寻址范围的描述符时，使用既有 [AMD64 HOST 复制入口](memory/uc_memory.md#amd64-host-地址访问)。无效描述符、段权限错误及局部处理器捕获的读取异常沿 UC 寄存器接口返回 `UC_ERR_EXCEPTION`。实际复制异常的系统分派遵循该复制入口的边界。仿真指令仍通过原 guest 访存语义加载描述符。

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

本页是公开执行入口与宿主续行的权威处。切换本身（保存来源、安装目标、完成边界）归 [context 的线程上下文切换](context.md#线程上下文切换)；上下文基础、HOST/GUEST 边界与 WoW64 承载规则归[线程上下文基础](../../architecture.md#线程上下文基础)与[核心概念](../../../AGENTS.md#核心概念真实线程上下文与-abi)。本节只列契约要点及 execute 一侧的边界，不复述两端定义。

| 边界 | 执行内容 | 交接规则 |
|---|---|---|
| HOST | Unicorn、Python hooks、后端自身系统调用和本端支持代码 | 切出前捕获本次 HOST 续行 |
| GUEST | 样本 Windows API、handler、实际辅助指令及其异常处理 | 受管取指经 NX 交回 HOST；普通返回使用同一环境切换 |
| 同一端内部 | 初始化、日志、访存及 handler 普通调用 | 函数按本构建 ABI 使用统一内部数据，真实调用帧承担寄存器、栈及返回责任 |
| 当前线程跨 HOST/GUEST | 来源环境保存、目标环境安装、现场恢复 | `context_switch` 从给定的 GUEST 数值现场准备本机安装输入，或在 CPU 参数为空时安装已准备的 HOST 续行。NX 沿[对应平台的恢复落点](context.md#nx-落点)交回 HOST |
| 已暂停线程跨 HOST/GUEST | 挂起期间安装可供实际调度消费的现场和环境 | 使用同一 `context_switch` 的方向及环境边界，目标保持系统挂起 |

HOST/GUEST 各自使用独立的栈和环境。跨端交接的来源点与目标点使用同一实际模式的现场和系统恢复入口。目标现场和环境安装完成后，沿该端真实调用帧继续执行函数调用和返回。syscall 是实际 ABI 不同的特殊函数调用，与普通 API 共用 call 的调用准备、handler、日志记录及 `call_return`。地址或服务号查询只确定监控和干预，不决定执行许可。已绑定的 handler 继续完成既定干预，签名为空只影响观察格式化；无 handler 或监控索引未命中时，以原地址或原服务号、原寄存器与 SP 及原参数区交 Windows 执行，不要求未覆盖服务具备 C 原型。PE32 的 x86 和 AMD64 调用由同一执行循环交付，PE32+ 使用本机构建的 AMD64 路径。

普通函数分支把同一 Uc 和本次 GUEST 数值现场交给 `call_prepare_native`。call 按实际 ABI 和 PC 查询索引，从原调用帧读取返回地址和日志实参，并为已绑定的 handler 更新待安装的 PC。原栈与参数区由实际调用点消费。恢复 HOST 并导入实际现场后调用 `call_return(&tls->call, uc)`，实例关闭和线程退出使用同一记录栈。

系统调用分支把同一 Uc、本次导出的 GUEST CPU 和指令退出事件交给 `call_prepare_syscall`。call 依据实际指令和 GUEST 模式选择监控项、handler 或本次原生入口，使用原参数并按需要更新待安装 PC。原地址许可及撤 X 页上原生执行的续行契约见[指令种类与原参数位置](api.md#指令种类与原参数位置)及[撤 X 指令的原生入口](api.md#撤-x-指令的原生入口)。execute 随后沿同一上下文交接安装 GUEST 现场，系统实际返回后在 GUEST 沿原控制流继续。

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

宿主续行在本次 GUEST 目标准备完成、实际切出 HOST 前，直接捕获到配对环境的[唯一活跃 HOST 现场](context.md#host-现场的唯一存储)。PE32 以 GUEST 目标 CS 选择同位数 HOST 捕获点，由该处的 `NtContinue` 消费 GUEST 现场。同步访存和原子操作沿其实际的局部帧捕获。交回时在与 NX 来源同位数的 HOST 落点恢复原或等效现场，然后沿原调用链继续并清除本次有效组。

## 公开执行与返回

### 真实调用返回与异常

已配对的 PE32 线程取指进入原生目标时，内层先退出，再由[原生往返](context.md#已配对线程的-amd64-原生往返)交给该真实目标。原生代码在 GUEST 内改变模式时，NX 来源决定有效组的读取格式和 HOST 交回落点。若原 HOST 续行位数不同，context 在 VEH 外准备同位数的等效安装现场，再沿原 HOST 调用链续行。脚本继续使用同一 Uc 的 `run` / `emu_start` 和寄存器接口。

AMD64 普通 NT 入口以原调用帧中的返回地址登记观察边界，由同一 Uc 在实际交回后消费返回记录。未消费的 CPU 或内存仿真故障将完整异常记录和故障现场交给 [AMD64 原生投递](context.md#amd64-仿真故障的原生投递)。PE32 受管页中的直接 `syscall` 由同一 Uc 译码。指令 hook 先获得消费机会，其余走 call 的原生调用准备，随后进入 AMD64 GUEST。 [调用与返回控制流](api.md#调用与返回控制流)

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

系统异常输入仅在本次交接借用，公开返回前消费系统已交付的有效 CPU 组并形成[线程通知日志](exception.md#未处理异常通知日志)，不保留系统指针。通知允许 Python 读取、记录或尝试修改 Uc；不保证可靠恢复，不表示 GUEST 调用或 Windows 展开已经完成。处理器和 finally 仍通过 NX 执行，搜索或展开期间的停止遵守[停止与继续](#停止与继续)。

系统机制依据：[Windows 未处理异常与终止](../../windows/termination.md#未处理异常与终止)、[SetUnhandledExceptionFilter](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-setunhandledexceptionfilter)。

### 事件处理

`vm_start` 返回时，HOST 取走本轮 `win_exit.kind` 并将其置为 `NONE`。原 UC 已请求停止或返回错误时，本轮事件在此结束。继续执行时按取走的事件类型准备交接。`NONE` 用当前 PC 查找 region，命中即继续仿真，其余按普通原生目标准备。syscall 从本次事件取得指令和续行信息。CPU 故障先由[异常转换](exception.md#异常转换与初始化接口)更新同一 Uc 的提交 PC，内存故障使用已形成的系统记录。需要切出 HOST 的分支各导出一次 CPU。

恢复 HOST 续行和环境后先消费 loader 的 `emulation_done`，其余路径先把交回现场导入同一 Uc。若有系统未处理通知，交异常模块输出本线程日志，清除事件并通过 UC 错误通道返回。普通交回在导入现场后由 `call_return` 观察本次 PC，再继续仿真。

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

`unicorn-win-integration.patch` 将执行入口和访存接入后端。普通写 hook 请求停止时在写入前退出，实际访问失败时立即退出。

接管实例由 `win_tb_entry` 在进入翻译块时处理停止地址、指令预算和异步退出。翻译块包含 BLOCK 回调时，在回调返回后再次消费该回调产生的退出请求，使 `emu_stop`、改写 PC 或当前块失效在第一条指令执行前生效。

x86 接管的 CODE 和 BLOCK 回调由译码器直接交付当前 TB。MEM 回调沿 JIT 返回地址定位。每个回调返回按[当前指令退出边界](memory/cache.md#仿真停止与重新翻译)消费实际缓存变更、退出请求和当前 TB 状态。

`unicorn-code-hook-size.patch` 在生成 CODE 回调时取得长度参数对应的 TCG 操作，由译码出口直接回填。接管实例在非法或未知编码处报告已消费的字节数。译码因指令超过 15 字节而结束时，长度为 `0`。

### 寄存器倒数循环

接管实例的 x86 TCG 按当前 GUEST 的代码段和译码出的操作宽度识别 32 位及 64 位寄存器倒数。支持从块首开始的 `LEA reg,[reg-1] → TEST reg,reg → JNZ 块首`，以及头块仅含 `DEC reg → JMP`、目标块仅含 `JNZ 头块` 的双块循环。参与识别的指令须按实际译码只执行相应的寄存器、标志和分支操作。双块的查找和失效沿[翻译块缓存](memory/cache.md#倒数循环的双块匹配)。

原 TB 入口和退出请求检查通过后，在首条原指令前将大于 `1` 的同宽计数推进至 `1`。接下来的原指令完成最后一轮、设置实际标志并决定跳转，`DEC` 保留原 CF。入口为 `0` 时原指令执行回绕，本轮之后按回边入口的实际计数处理。32 位写寄存器沿原译码的高半部语义。

覆盖循环内指令或块入口的执行 hook、活动 `count`、循环内的 `until` 或多出口、断点和单步继续逐条执行。跳出循环的落点经原入口处理。`timeout` 使用原真实计时器，异步退出沿原 TB 边界消费，停留位置取实际已执行到的指令边界。RDTSCP 忙等、内存轮询和 Windows 等待沿各自执行路径。

### 指令能力

接管实例上 `RDTSC` / `RDTSCP` 的计数取 [time_tsc](time.md#时间视图公共声明)（`RDTSCP` 的 ECX 沿 Unicorn 原值）。`unicorn-win-vex.patch` 在接管实例的 VEX 译码入口保留 BMI1 / BMI2 编码，其余 VEX 编码走非法指令路径。hook 未处理且属于本后端异常处理范围时，按[事件处理](#事件处理)投递 `STATUS_ILLEGAL_INSTRUCTION`；CPUID 特性交集见 [hardware 的处理器能力](handler/hardware/hardware.md#处理器能力与-cpuid)，原生 API 内部的 AVX 由真实 CPU 执行。

### x64 跳转缓冲区

Unicorn 执行循环以本线程内仍存活的捕获帧的专用跳转返回，不执行 Windows 逐帧展开；构建限定 clang-cl，原因见[编译模式与关键选项](../../guide.md#编译模式与关键选项)。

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

停止只影响当前 Uc，不取消 Windows 调用或 callback，不主动展开或运行额外 finally。再次执行不引用已返回 HOST 帧；新 RUN 不完成或取消旧调用。同步及资源寿命属于样本/脚本，后端不捕获任意 HOST/JIT 暂停点作为 GUEST CPU。

loader 启动帧正常完成时设置原 UC 的 `emulation_done` 并恢复当前 HOST 续行。`runtime_execute` 在导入 NX 输入之前消费完成位并退出循环；此时同一 Uc 已持有目标真实返回时取得的现场，不能用此前 NX 交接的现场覆盖。RUN 的目标限制及计时线程期限见 [启动帧与实际调用点](../L3-loader/init.md#启动帧与实际调用点)。

## 实例状态

每个真实线程的配对记录至多登记一个存活的 Uc。资源由所属模块直接维护，实例资源以 Uc 为标识，不建立统一实例或执行聚合对象。

以下成员直接加入既有 Unicorn `uc_struct`；它们是后端所需的实例成员，不定义另一份实例或执行对象。CPU 当前 SP 与即时环境栈边界继续由原 CPU 和线程环境持有，不以资源释放字段代替这些值。`uc_struct` 的后端成员在本节与 loader 的[装载与启动字段归属](../L3-loader/init.md#装载与启动字段归属)中完整定义；后端线程元数据的完整定义见 [thread 的后端线程 TLS 统一布局](thread.md#后端线程-tls-统一布局)。

```c
/* runtime.h 定义执行交接的事件输入；vm_start 返回时取走本轮 kind 并置 NONE。
 * 系统未处理回调的事件在 GUEST 交回 HOST 后消费，随后把 kind 置 NONE。
 * NONE 表示无退出输入：原 UC 的停止、完成及重入原因由原 UC 返回码表达，不在此结构。
 * SYSCALL 交付指令种类及原指令续行；Uc CPU 的 PC 保留在尚未原生执行的原指令，SP 仍取自 CPU。
 * next_pc 是原指令真实续行：统一调用日志用于观察，已绑定 handler 在自身实际 ABI 帧中消费。
 * 它不驱动原指令执行，不另建公共返回匹配队列；清 kind 不清该次联合体，handler 首次消费后保存在自身帧。
 * 非受管取指不写 win_exit。context 依据是否收到 GUEST CPU 现场确定方向，SP 随目标现场安装。 */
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

同线程再次构造时，`runtime_init` 在原配对记录中登记新 Uc。[调用记录释放](api.md#调用记录释放)后，新实例从空的待返回记录栈开始，继续使用原线程的日志句柄。即使没有再构造 Uc，[线程退出](thread.md#线程登记与回收)时仍须回收已配对线程持有的资源。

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
    INPUT --> CAPTURE["准备完成后在 GUEST 目标模式的 HOST 点捕获唯一续行"]
    FAULT --> CAPTURE
    CAPTURE --> SWITCH["context_switch：HOST → GUEST<br/>安装目标执行模式、现场及独立环境"]
    SWITCH --> GUEST["GUEST：真实目标函数 / 原系统调用 / 异常投递<br/>Windows 维护调用、返回及异常流程"]
    GUEST -->|系统实际返回| NEXT["GUEST：从实际调用点的下一条指令继续"]
    NEXT -->|进入受管代码| BACK
    GUEST -->|Windows callback 进入受管代码| BACK["受管 NX 保存 Windows 已捕获的必要现场<br/>同位数交接安装原或等效 HOST 现场及环境"]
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

`win_exit` 只交付本次实际退出事实；系统未处理输入的复制及借用期归 [exception](exception.md#未处理异常通知)，日志匹配归 [call](api.md#待返回记录与范围)。二者均不决定栈恢复、执行续行或系统调用完成。

### 真实 callback 与域内函数调用

```mermaid
flowchart TD
    API["GUEST：真实 Windows API / handler"] -->|Windows 调用受管 callback| NX["NX 保存实际必要现场<br/>恢复 HOST 续行和环境"]
    NX --> CPU["HOST：导入 Uc，仿真 callback"]
    CPU -->|callback 离开受管代码| RETURN["准备 GUEST 续行与实际系统现场<br/>context_switch 恢复其执行模式及独立环境"]
    RETURN --> API
```

普通数据处理、CPUID、region 发布和归档留在本次上下文，内部使用承载 ABI 的布局，外部调用按真实原型执行，不建立函数编号、参数包或 HOST 服务。callback 返回沿原 Windows 调用帧继续；切换不传函数编号、业务包或完成标记，不增加 leave/post/abandon 协议。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `runtime_init` 自有栈分配失败 | 记录 `RtlCreateUserStack` 的实际状态，返回 `UC_ERR_NOMEM` |
| 其它不可继续的内部资源失败 | 沿 [common 致命终止](../L1-common/trace.md#致命终止)处理，不包装为样本非法或成功 |
| Python `close` 成功 | 返回 `None`，对象随后不可执行；不运行 finally、不修复样本、不回滚对象或真实内存 |
| 现场安装后未到达目标续行 | 恢复来源环境，在发现处写后端诊断日志并终止，见 [context 转移入口](context.md#转移入口声明) |
| 系统未处理异常回调 | 同一环境切换后经原 UC 错误通道返回 `UC_ERR_EXCEPTION`；不表示展开或调用已完成，pending 保留（[真实调用返回与异常](#真实调用返回与异常)） |
| 系统实际终止 | 沿 Windows/Wine 原行为，不承诺返回 Python |
| hook 内重入 `emu_start` / `run` | 不支持；不增加预检、错误码或外层执行状态保存恢复 |
| 线程资源回收 / 无公开调用方意外返回 | 见 [thread 的线程登记与回收](thread.md#线程登记与回收)：向 `runtime-fault.log` 写实际 `uc_err` 和原因后终止 |
