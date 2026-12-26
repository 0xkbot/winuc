# init：接管构造、启动与整体关闭

init 是 L3 loader 的控制入口，完成原 Uc 的 Windows 接管构造（`loader_init`）、进程期后端的一次性初始化、同一个真实 GUEST 启动帧中的 RUN 启动（`loader_run`）与整体关闭（`loader_close`）。它解释 path、首选基址、入口 RVA 和初始化请求，把准备好的现场交给 runtime；映像装载归 [image](image.md)。

## 用途

接管沿用已有 InitOnce、控制入口和模块登记函数，不建立另一套执行对象；runtime 的具体 API handler 通过已有注册接口接入，没有相应动态绑定时仍直接调用原 Windows 目标。构造只准备环境和装载映像，不调用样本入口、初始 TLS callback 或 DllMain；普通依赖 DLL 的初始化由 Windows 装载流程完成。

| 接入条件 | 行为 |
|---|---|
| Windows/Wine Windows Python，`UC_ARCH_X86` | 原 `uc_open` 后经 `UC_CTL_WIN_INIT` 接管同一对象；mode 与解释器位数一致 |
| 其它宿主或架构 | 原 UC 路径；不依赖 Wine 环境变量、发行版或 DLL 符号选择后端 |
| 导出边界 | 复用 `uc_open` / `uc_ctl`，不新增公开 C 导出；Python 契约见 [Python 接口](../../python.md) |

| 声明或存储 | 声明与实现 | 用途与消费者 |
|---|---|---|
| `loader_init`、`loader_run`、`loader_close` | `src/backend/loader/loader.h` 声明，`src/backend/loader/init.c` 实现 | 接管构造、RUN 启动与整体关闭；`uc_open` / `UC_CTL_WIN_INIT` / `UC_CTL_WIN_RUN` / `uc_close` 的 Windows 接管分支消费 |
| `loader_once`、`loader_backend_init` | `src/backend/loader/init.c` 文件私有 | 进程期唯一 InitOnce 及其回调，由 `loader_init` 使用 |

## C 控制接口

```c
/* loader_init 成功才填写；未装载映像时各项均为 0。 */
typedef struct uc_win_info {
    uint64_t image_base;    /* Windows 返回的实际基址，后续 RVA 以此为准。 */
    uint64_t entry;         /* PE 入口或 raw 基址的 VA；PE 无入口为 0。 */
    uint64_t tls_callbacks; /* 映像内初始 TLS callback 数组的 VA，Python 构造时复制为元组；
                            * 不长期借用数组，RUN 和真实通知仍读取样本当前数组。 */
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。
 * 参数依次为 const wchar_t *、uint64_t、uc_win_info *。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 可追加 const wchar_t *const * 和 size_t。
 * 借用 count 条 DLL 名或完整 Win32 路径，装载目标前复制。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 5), path, base, &info, modules, count);
/* 本线程、无锁/非 VEH；参数依次为 uint64_t、const uint64_t *、size_t、int、
 * uint64_t、uint64_t、int *；args 借用 count 个 uint64_t 参数槽。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 7),
       entry, args, count, init, until, timeout, &completed);
/* 接管实例的脚本分配，参数依次为 uint64_t *、uint64_t、uint32_t。
 * base 传入首选 VA，成功时写回实际 VA。该入口由 runtime memory 执行。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_ALLOC, 3), &base, size, perms);
```

| 实际调用 ABI | 参数与初始返回帧 |
|---|---|
| x86（32 位构建） | 按本构建的 x86 ABI 调用；32 位机器字入栈 |
| AMD64（64 位构建） | RCX/RDX/R8/R9、栈参数及 shadow space；入口 RSP 为 8 mod 16 |
| 新目标调用 | 沿既定初始栈布置返回地址；暂停继续保留当前 CPU 和栈 |

栈约束见 [Microsoft x64 栈使用](https://learn.microsoft.com/en-us/cpp/build/stack-usage?view=msvc-170)，默认参数与完整调用契约见 [run](../../python.md#run)。

| 实际结果 | C 输出 | Python 行为 |
|---|---|---|
| 目标或初始化正常完成，工作线程等待完成 | completed=1 | True；函数返回值从 CPU/内存读取 |
| 地址、目标执行超时或 emu_stop | completed=0；保留 CPU 与在途帧 | False；以当前 PC 调用 emu_start 继续 |
| 工作线程等待超时 | completed=0；保留已返回的 CPU 现场，设置 UC_QUERY_TIMEOUT 对应状态 | False；可直接读取目标结果，仍存活的线程继续由系统调度 |
| 由后端自动准备参数的 DLL PE 入口返回 FALSE | `UC_ERR_MAP` | UcError |
| 样本执行异常 | hook 未消费则投递 Windows/Wine；到达系统未处理异常回调并交回本次 HOST 续行时为 UC_ERR_EXCEPTION | UcError；系统实际终止时不转换为返回 |
| 调用控制或接口自身失败 | 原 uc_err | UcError；不等同于样本异常 |
| Python hook 自身异常 | 原绑定的异常返回 | 重新抛回脚本 |
| ExitProcess | Windows 结束进程 | 不转换为库调用返回 |

## 接管构造

绑定保留 `monitor_modules` 中的裸 DLL 名，将路径按 Windows 当前目录转为绝对路径，再与目标映像一并提交 INIT。进程初始化先注册通知，随后发布名单并装载目标。名单覆盖静态导入和后续真实的 GUEST 装载。预设 CPU 型号在 INIT 前提交；静态导入需要 GUEST 调用时使用同一 Uc 建立 CPU。名单和通知映射的所有权见 [系统装载通知](../L2-runtime/api.md#系统装载通知)。

```mermaid
flowchart TD
    INIT[UC_CTL_WIN_INIT] --> ONCE[InitOnceExecuteOnce：进程期初始化与通知注册]
    ONCE --> RESOURCE["runtime_thread_register：实例与线程资源"]
    RESOURCE --> MONITOR[复制 DLL 监控名单]
    MONITOR --> PATH{path 是否为空}
    PATH -->|是| DONE[只准备实例]
    PATH -->|否| LOAD[loader_image_init]
    LOAD -->|成功| INFO[交付 info，返回同一 Uc]
    RESOURCE -->|失败：UC_ERR_NOMEM| ERROR[构造不交付 Python 对象<br/>已取得实例沿公开关闭路径回收]
    LOAD -->|装载或依赖执行失败| ERROR
```

```c
/* uc_open 后、首次 CPU 操作前，在当前线程 HOST 中调用；不持项目锁，不在 VEH 中。
 * path == NULL 只准备实例，否则按文件内容选择 PE/raw；base 为 0 由 Windows 选址，
 * 非零只请求首选地址，info.image_base 始终给出实际地址。
 * modules 借用 module_count 个 DLL 名或完整路径，装载目标前复制。
 * 目标自身的初始入口由后续执行接口调用。依赖初始化交 Windows，可以等待实际返回。
 * 设置 CPU 型号须在首次 CPU 操作之前。成功才填写 info。
 * 进程期初始化致命失败沿 common 终止，不经 INIT 返回。 */
uc_err loader_init(uc_engine * uc, const wchar_t * path,
    uint64_t base, uc_win_info * info, const wchar_t *const *modules, size_t module_count);
```

## 后端生命周期

后端的生命周期与进程相同。进程内首次调用 [C 控制接口](#c-控制接口) 的 `UC_CTL_WIN_INIT` 时，后端通过 `InitOnceExecuteOnce` 调用 loader 的唯一初始化回调，完成一次初始化。此后，只有 `UC_CTL_WIN_INIT` 接管的实例与后端自建的内部实例使用 Windows 后端。`uc_open` 打开的实例保持原 Unicorn 行为，不接入后端，也不触发初始化。

后端不提供进程期的整体销毁入口。样本运行后，PEB、已装载模块和真实线程均已改变进程状态，因此一个进程只服务一个样本。进程期后端资源由 Windows 在进程结束时回收；实例资源仍由调用方通过 `uc_close` 释放，已结束线程的资源按 runtime 契约回收。释放实例不结束后端的生命周期。

### 进程期初始化入口

`loader_once` 与 `loader_backend_init` 是 `src/backend/loader/init.c` 的文件私有声明；`loader_init` 在取得实例资源前调用系统 InitOnce 使用它们，普通 `uc_open` 不进入此路径。初始化顺序归本节，不在各 ABI 或 Uc 中复制一次性状态。

```c
/* 承载模块唯一的 InitOnce，供 loader_init 在取得实例资源前完成后端初始化。 */
static INIT_ONCE loader_once = INIT_ONCE_STATIC_INIT;
/* Windows InitOnce 回调：初始化线程 HOST、无项目锁、非 VEH。
 * parameter/context 不交付业务数据，调用点均传 NULL。
 * 按本节初始化顺序取得进程期资源，可同步等待实际系统操作。
 * 成功返回 TRUE；实际初始化失败沿 diagnostic 已定义的通道可用边界终止，
 * 不返回 FALSE 建立重试。 */
static BOOL CALLBACK loader_backend_init(PINIT_ONCE once, PVOID parameter, PVOID *context);
```

`loader_init` 的系统调用为 `InitOnceExecuteOnce(&loader_once, loader_backend_init, NULL, NULL)`。一次性初始化完成后，loader 通过 [runtime_thread_register](../L2-runtime/thread.md#guest-实例接入与初始化)取得实例启动栈并登记 Uc，再按 path 调用 loader_image_init。首次真实线程 NX 由 runtime 自己取得唯一 Uc，并使用同一 CPU 初始化入口。系统接口与回调原型依据 [InitOnceExecuteOnce](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-initonceexecuteonce) 和 [INIT_ONCE_FN](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nc-synchapi-pinit_once_fn)。

### 初始化顺序

```mermaid
flowchart TD
    INIT["首次 UC_CTL_WIN_INIT：InitOnceExecuteOnce"] --> BASE["common_init()<br/>trace_init → common_platform_init"]
    BASE --> REGION["region_init()：PE32 低表或 PE32+ 本机表"]
    REGION --> STATE["context_init()：承载 ABI 的系统现场布局和 VEH"]
    STATE --> EXCEPTION["runtime_exception_init()：承载 ABI 的未处理通知"]
    EXCEPTION --> VIEW["system_init()、统一时间、硬件画像与策略资源"]
    VIEW --> API["api_init()：承载 ABI 的 DLL 通知、模块登记和 WMI / DXGI COM 方法主动获取"]
    API -->|PE32| WOW64["一次固定 ABI 调用：AMD64 进程初始化"]
    WOW64 -->|交付实际 AMD64 CS，返回 x86 HOST| INSTANCE["runtime_thread_register 取得启动栈并登记 Uc，再按 path 调用 loader_image_init"]
    API -->|PE32+| INSTANCE
```

context 建立承载 ABI 的现场布局及 NX 入口。exception 按承载 ABI 登记标准未处理回调。API 静态 handler 和签名按名称登记，运行期 ntdll 登记建立承载 ABI 的服务号索引，WMI 和 DXGI 方法由 api 主动获取。公开构造在线程取得实例 GUEST 栈后，按 [runtime 线程接入契约](../L2-runtime/thread.md#线程资源取得接口)建立或复用配对。

PE32 的 x86 阶段完成后，context 从本线程 TEB32 的系统 TLS 原表取得后端模块块基址，计算 `context.wow64`、`context.nx_cpu` 和 `context.nx_flags` 的模块内字节偏移。x86 HOST 将偏移、XSTATE 掩码和接收实际 AMD64 代码段描述的地址交给固定原型 `wow64_call_amd64_init`。AMD64 HOST 在同一次调用内绑定本进程的 x64 ntdll 并登记承载映像的展开表，随后建立高地址 region 表、绑定异常投递、初始化 AMD64 SDK 现场并登记 AMD64 VEH。内存 handler 的原生依赖和两套 NT 索引也在此帧内取得。调用沿原 x86 帧返回，context 按值持有结果，供 PE32 的 Uc 构造默认 GDT。InitOnce 完成后才取得 Uc 实例资源。 [AMD64 对象承载](../../guide.md#amd64-对象承载) · [NT 索引](../L2-runtime/api.md#pe32-的-amd64-nt-观察)

```c
/* wow64/ntdll.h，PE32 HOST 固定入口。 */
NTSTATUS wow64_call_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code, uint64_t *failed_operation);
/* wow64/ntdll.h，AMD64 HOST。两个输出对象仅借用至返回。 */
NTSTATUS wow64_amd64_init(uint32_t context_offset, uint32_t nx_cpu_offset, uint32_t nx_flags_offset,
    uint64_t xstate, runtime_cpu_segment_t *amd64_code, uint64_t *failed_operation);
```

成功时 `amd64_code` 接收实际 CS 选择子和描述符。AMD64 原生诊断入口建立前，查找 x64 ntdll 或初始诊断入口的实际失败通过 NTSTATUS 和 `failed_operation` 交回，后者是承载映像内静态操作名的地址数值。原 x86 帧记录操作和状态后终止。AMD64 诊断入口可用后，后续失败由原生发现处记录并终止。 [诊断通道](../L1-common/trace.md#致命终止)

初始化依赖由上述调用顺序和系统 InitOnce 的完成边界保证。进程期资源在进程结束时由 Windows 回收；实例和线程资源仍由原取得方按各自期限释放。初始化失败沿 diagnostic 的通道可用边界处理，SetProcessDEPPolicy 的返回值继续按既定契约不作判定。

## RUN 线性启动与 DLL CONTEXT

构造阶段在 HOST 准备映像和资源。RUN 按本构建选择启动代码段和实际调用帧，32 位构建使用 x86 ABI，64 位构建使用 AMD64 ABI。初始 TLS、DLL 入口、自动入口与请求目标均按本构建 ABI 准备参数。停止保留 GUEST 逻辑 CPU 和栈，随后 `emu_start` 保留其当前代码段。

### RUN 内部入口

`loader_run` 在同一个真实 GUEST 启动帧中执行初始化及目标；参数和启动现场的跨暂停关系见[启动帧与实际调用点](#启动帧与实际调用点)。

`loader_run` 建立启动帧后，通过 `uc_win_prepare_run` 完成 Unicorn 延迟初始化并安装入口现场。实际失败沿原 `uc_err` 返回。

```c
/* 当前线程 HOST 调用，不持项目锁，不在 VEH 中；可等待 Windows 调用及 callback。
 * entry == 0 使用默认目标，否则是相对实际 image_base 的 RVA。
 * arguments == NULL 使用默认参数；否则传入 count 个 uint64_t 槽，count == 0 明确不传参。
 * init 为 true 时每次均执行初始 TLS 与 DLL 初始化（Python 默认 true）；false 跳过前置初始化。
 * 没有默认入口且 entry == 0 时执行所请求的初始化，再等待工作线程。
 * until 是请求目标的 VA；timeout 是目标与正常完成后等待共用的微秒预算，0 不限对应维度。
 * RUN 期间停用原分析 exits，执行核心返回后恢复；completed 表示目标或初始化及等待均已完成。
 * 停止、异常和 Python hook 异常按 C 控制接口的结果处理。 */
uc_err loader_run(uc_engine * uc, uint64_t entry,
    const uint64_t * arguments, size_t count, bool init,
    uint64_t until, uint64_t timeout, int * completed);
```

### DLL 启动 CONTEXT

| 调用 / 数据 | 参数或处理 |
|---|---|
| 初始 TLS callback | `(image_base, DLL_PROCESS_ATTACH, NULL)` |
| 自动 DLL 入口 | `(image_base, DLL_PROCESS_ATTACH, context)`；context 来自同一 Uc guest CPU；在本次 GUEST 帧按实际外部 ABI 读取 context_size 取得存储，直接调用 InitializeContext2 / SetXStateFeaturesMask 建立系统布局 |
| context 默认启动入口 / 参数 | 本次 GUEST 启动调用的正常续行 / 当前 PEB；x86 写 EAX/EBX，x64 写 RCX/RDX |
| 执行边界 | 不创建线程、不调用 RtlUserThreadStart、不安装整份 HOST CONTEXT |
| 显式 args / 手动 emu_start | 不推断第三参数为 CONTEXT；init=True 的前置 DLL 入口仍自动准备 |
| until / timeout / hook | until 只约束目标，timeout 由目标和返回前等待共用；前置初始化和自动入口不消耗预算，hook 仍可停止 |

### 线性启动控制流交接图

下图展示 DLL、init=True 且指定目标的调用路径。init=False 跳过前置初始化；DLL 目标若使用自动参数，仍按同一 BOOL/CONTEXT 规则消费返回。

```mermaid
flowchart TD
    RUN["loader_run：沿既有调用布置入场"] --> TLS["依次调用初始 TLS callback"]
    TLS --> DLL["调用 DLL PE 入口"]
    DLL --> BOOL{"DLL 返回 BOOL"}
    BOOL -->|FALSE| FAIL["返回 UC_ERR_MAP<br/>不继续后续调用、不补 detach"]
    BOOL -->|TRUE| AUTO["入口改写时先记录事件，再按实际 VA/参数调用<br/>自动入口普通返回后继续，不解释为 DllMain BOOL"]
    AUTO --> TARGET["调用请求的目标"]
    TARGET --> RETURN["沿实际返回位置完成 GUEST → HOST 切换<br/>原 HOST 调用正常返回"]
```

| 入口选择 | 规则 |
|---|---|
| EXE，entry 省略 | PE 入口 |
| DLL，entry 省略 | 仅执行 init 请求的 DLL 初始化及其可选自动入口，避免重复调用 |
| 显式非零 entry | 相对实际 image_base 的 RVA；DLL 已用于前置初始化时仍另作目标调用 |
| raw | 默认基址，无前置初始化 |
| 无映像 | 显式 entry 提供目标；无目标时由 HOST 直接进入工作线程等待 |

callback 的 HOST/GUEST 往返见 [runtime 执行图](../L2-runtime/execute.md#函数控制流交接图)；分析停止及继续见 [runtime 执行边界](../L2-runtime/execute.md#执行边界)。

## DLL 启动入口改写事件

loader 在 RUN 自动准备 CONTEXT 的 DLL 入口成功返回、消费真实 BOOL 后，发现启动入口字段与调用前不同，即通过 trace_log 在当前线程日志同步记录一次事件，再进入自动续行。x86 / WoW64 的字段名为 EAX，x64 为 RCX。事件只包含所属模块基址、字段名、原入口与新入口；CONTEXT 中的原入口与新入口均为实际 VA，不采用公开 RUN entry 的 RVA 表示。地址采用 0x 十六进制，沿用 tid/t 前缀。格式示例：

```text
[tid=4812 t=48213383001] 异常事件：DllMain 改写启动入口，模块=0x76320000，字段=EAX，原入口=0x78e1bf28，新入口=0x4e10000
```

该事件不依赖 SDK 签名，暂停后继续不重复打印；每次新的 DLL 入口调用可产生自己的事件。它描述样本对启动现场的改写，不投递 Windows exception，不写后端致命故障通道。未改写、DllMain FALSE、手工提供第三参数或纯 emu_start 调用均不补造事件。TLS callback 不产生专用日志。日志设施按既定可用契约使用。

## 主 EXE TLS 寻址发布

主 EXE 装载及 TLS 载体登记成功后，loader 将实际 AddressOfIndex VA 写入 runtime 唯一的 `runtime_main_tls_index_address`。它只发布后续真实线程一次建立固定样本表所需的地址，不发布系统表容量或原根快照；具体声明及期限归 [runtime 线程视图](../L2-runtime/thread.md#静态-tls-寻址视图)。DLL、raw 或无静态 TLS 的构造不覆盖存活主 EXE 的该事实，Uc 关闭不清除它。

## 整体关闭

原 uc_close 的 Windows 接管路径调用 `loader_close`；Python close 仍返回 None 或抛出原 UcError，不增加公开 C 导出。调用方须保证资源已不再被 Windows 调用、callback 或其它线程引用，后端不为该前提增加预检、取消或展开。

```c
/* 本线程在 HOST 中调用，调用时不持项目锁，也不在 VEH 中。
 * 恢复本次 PEB 身份并释放本 Uc 资源，进程期装载资源继续存活。 */
void loader_close(uc_engine * uc);
```

```mermaid
flowchart TD
    CLOSE["原 uc_close → loader_close"] --> ID["loader_image_detach(uc)<br/>恢复本 Uc 实际改写的 PEB 身份，结束恢复责任"]
    ID --> OWN["runtime_close(uc)<br/>按所属资源顺序释放自身取得的资源"]
    OWN --> FREE["原 UC 销毁 Uc；Python close 返回 None"]
```

RUN 的错误不隐式关闭实例；停止与未处理异常通知后的继续关系见[启动帧与实际调用点](#启动帧与实际调用点)。

## 装载与启动字段归属

### 启动帧与实际调用点

```mermaid
flowchart TD
    HOST[HOST：按本 ABI 准备初始调用帧] --> ENTER[loader_guest_start：GUEST 启动帧]
    ENTER --> COPY[首次样本调用前：复制输入数组为本帧机器字<br/>复制期间尚不运行 hook 或 callback]
    COPY -->|调用 DLL 入口时| NESTED[嵌套 loader_dll_start 帧：持有临时 CONTEXT]
    NESTED --> DLL[DllMain 与入口 hook 借用 CONTEXT 第三参数]
    DLL -->|请求目标正常返回| CAPTURE[实际调用返回地址：采集本 ABI 的寄存器和浮点状态<br/>使用当前启动帧的局部存储合入同一 Uc]
    DLL -->|前置入口正常返回| CONSUME
    COPY -->|普通目标| TARGET[实际 ABI 调用]
    TARGET -->|正常返回| CAPTURE
    CAPTURE -->|自动准备参数的 DLL 入口| CONSUME[消费真实 BOOL；成功后读取启动入口及参数<br/>必要时调用改写后的自动入口]
    CAPTURE -->|普通目标| ENDARGS
    CONSUME -->|loader_dll_start 返回| ENDBORROW[CONTEXT 借用结束，继续外层启动帧]
    NESTED -->|该帧被 Windows 展开| UNWIND[CONTEXT 借用结束；继续原展开]
    ENTER -->|停止或未处理异常通知| STOP[保留同一 CPU、仍在途的 GUEST 帧及 pending<br/>包括尚未返回的 DLL 嵌套帧]
    STOP -->|emu_start| CONTINUE[从当前 PC/栈继续，不重做初始化]
    ENTER -->|外层返回或展开| ENDARGS[外层实参数组期限结束]
```

HOST 在建立本次启动帧后，调用 `uc_win_prepare_run` 完成 Unicorn 延迟初始化并安装承载 ABI 的实际 CS、入口 PC、SP 及 AMD64 寄存器参数。段描述只读取实际 CS，x86 参数由启动帧的栈槽交付。其余逻辑 CPU 字段沿当前 Uc 值使用。

`loader_invoke` 在当前 GUEST 栈按本构建 ABI 调用。x86 推入机器字并兼容调用方或被调方收栈。AMD64 准备寄存器、shadow space 及栈参数，汇编帧提供 Windows 展开信息。实际栈增长由 Windows 处理。

请求的目标正常返回时，汇编从实际调用返回地址采集本构建可见的整数、控制、段及浮点状态，然后恢复普通调用帧。原生目标、尾跳到原生 API 的受管目标和直接返回的受管目标使用同一返回地址。基础状态使用系统 CONTEXT 字段。浮点数据使用已对齐的局部存储，按系统启用情况采集 x87/SSE 和 AVX。两份局部输出都由 `loader_call` 的 GUEST 帧取得和消费。它在计时收尾及 DLL BOOL 处理前，将本构建实际采集的组用现有现场转换合入 Uc。PE32 保留实际 x86 现场无法表达的寄存器和高半部。前置 DLL 初始化沿普通 ABI 消费 BOOL。请求的 DLL 目标改写启动入口时，改写后的入口完成本次目标调用，其实际返回同样交付 Uc。声明归 `loader.h`，汇编实现归 `loader_x86.asm` / `loader_x64.asm`。

```c
/* 当前 GUEST 真实调用帧。arguments 借用 count 个本构建机器字至实际返回。
 * capture 为清零的本构建 CONTEXT，floating 为清零、64 字节对齐的 832 字节缓冲。
 * avx 为系统启用的 XSTATE_MASK_AVX 位或零。正常返回后两个缓冲交付实际返回现场。
 * capture 为 NULL 时只按实际 ABI 返回整数结果，floating 和 avx 不消费。
 * 可执行样本及 Windows callback，异常与展开沿 Windows 原调用帧。 */
uintptr_t loader_invoke(uintptr_t target, const uintptr_t *arguments, size_t count,
    CONTEXT *capture, void *floating, uint32_t avx);
/* init.c 私有，持有本次局部现场，合入同一 Uc 后返回本 ABI 的整数返回槽。 */
static uintptr_t loader_call(uc_engine *uc, uintptr_t target,
    const uintptr_t *arguments, size_t count);
/* Unicorn 私有集成接口；在请求目标调用前、实际返回后于 GUEST 普通帧调用。
 * 本次公开控制为 RUN 时，调用前以 until VA / timeout 微秒安装目标限制，
 * 实际返回以 0/0 结束限制，包括唤醒并 join 已启动的计时线程。
 * 新的 emu_start 按其自身参数执行，本接口不以旧 RUN 参数覆盖该次控制。
 * 不执行 Uc、不运行用户 hook；公开停止时仍由原 UC 收尾 join 该次计时线程。 */
void uc_win_run_target(uc_engine * uc, uint64_t until, uint64_t timeout);
/* init.c 文件私有；GUEST 实际启动帧，参数均来自本次栈上的实际 ABI 参数槽。
 * 完成后设置原 UC 的 emulation_done，经当前有效 HOST 续行返回。 */
static void loader_guest_start(uc_engine * uc, uintptr_t target,
    const uint64_t * arguments, size_t count, bool init, uint64_t until, uint64_t timeout);
/* 同一 GUEST 调用帧；自动建立临时 CONTEXT，消费 BOOL 和改写后的启动入口。
 * requested 表示它是本次请求目标，其实际返回后结束 RUN 限制，再消费自动入口。
 * false 仅表示 DLL 实际返回 FALSE；系统异常及展开继续原流程。 */
static bool loader_dll_start(uc_engine * uc, uintptr_t entry, bool requested);
```

在 `loader_call` 的实际调用帧中，浮点输出与本构建的 `CONTEXT capture` 一起使用。汇编把 x87/SSE 交给 `floating.state.LegacyState`，启用 AVX 时从硬件 XSAVE 头的有效位确定是否合入 `ymm_high` 或其初始零值。

```c
struct {
    XSAVE_AREA state;
    BYTE ymm_high[256];
} __attribute__((aligned(64))) floating;
```

启动完成时，实际正常返回的目标现场已由 `loader_call` 合入同一 Uc。该次启动随后设置已有 `uc_struct.emulation_done`，runtime 在同次交回 HOST 后、导入 NX 输入前退出执行循环。原 UC 收尾保持计时线程 join。公开 RUN 通过实际停止请求与返回错误区分完成。 `use_exits` 在本次 HOST RUN 帧保存并在返回或展开时恢复。目标调用前才安装 until 并启动计时线程。请求目标为自动准备参数的 DLL 入口时，在该入口实际返回后先结束限制，再消费其改写的自动入口。自动入口在 RUN 的 until/timeout 限制结束后执行。显式 args 交付给普通目标时，该目标的整数结果仅作为返回现场，DLL 初始化的 BOOL 语义仍归自动准备参数的调用。停止后新的 emu_start 使用自身控制参数，旧 GUEST 启动帧继续实际调用。

`loader_run` 在进入执行核心前将 `win_run` 置 true，并在已有的 `__finally` 中清除，同时恢复 `use_exits`；它只表示当前公开控制的来源，不表示 GUEST 启动帧是否仍在途。`uc_win_run_target` 仅在该控制期间更新本次 `exits` 槽；后续 `emu_start` 中即使旧启动帧才到达目标或返回目标，也不改变该次执行限制。计时线程的存活直接使用原 Windows `qemu_thread_data`。RUN 计时线程和实际目标耗时使用目标入场时的同一单调时钟起点。目标实际返回时采集结束时间，向本次计时线程的完成事件发信号并 join，再继续自动入口或启动收尾。公开停止和错误退出由原 UC 收尾发信号并 join 尚存的计时线程。完成事件只交付本次计时结束，启动帧沿原流程设置 `emulation_done`。

执行核心正常完成、计时线程已结束且 HOST 已恢复执行控制后，`loader_run` 将原微秒预算与目标耗时交给 [runtime 等待工作线程](../L2-runtime/thread.md#运行结束时等待工作线程)。仅初始化或无启动动作时，目标耗时为零。等候中的所有线程共用剩余预算。到期仍有未退出的受管工作线程时，设置原 `timed_out` 并按超时结果返回，保留已完成的目标返回现场。地址停止、目标执行超时、主动停止和错误沿原执行返回路径。

`runtime_image_module` 与 `runtime_image_path` 是 runtime 与 loader 共享的唯一映像事实：由 loader 在 PE 成功装载后唯一写入，process 策略与 loader 的后续调用直接借用同一存储。

```c
/* loader 在 PE 成功装载后唯一写入；handler 与 loader 直接借用同一份事实，
 * 不复制模块或路径。进程期有效，runtime 实例及线程资源关闭不清除存活映像。 */
extern gaddr_t runtime_image_module;
extern const wchar_t * runtime_image_path;
```

以下字段由 Unicorn 集成补丁直接加入 `uc_struct`，映像判别枚举与该结构一同声明。映像字段由 `loader_init` 在本线程 HOST 写出，`loader_run` 和 `loader_close` 消费。`win_run` 由 `loader_run` 按当前公开 RUN 调用维护。

```c
/* uc_struct 的 Windows 后端直接成员；loader_init 在本线程 HOST 建立，
 * loader_run/close 同步消费，Uc 销毁后失效，不延长进程期映像的所有权。 */
gaddr_t win_image_base; /* INIT 的实际基址；RUN 将显式 entry RVA 换算为 VA。无映像为 0。 */
gaddr_t win_entry; /* INIT 的默认入口 VA；RUN entry=0 时消费。无默认入口为 0。 */
/* 映像判别：loader_init 成功时写，loader_run / loader_close 按它分流；runtime 不读取。 */
typedef enum uc_win_image_kind {
    UC_WIN_IMAGE_NONE,      /* path == NULL，未装载 */
    UC_WIN_IMAGE_PE_EXE,    /* PE 主模块，持有身份恢复责任 */
    UC_WIN_IMAGE_PE_DLL,    /* PE DLL */
    UC_WIN_IMAGE_RAW,       /* 原始二进制 */
} uc_win_image_kind_t;
uc_win_image_kind_t win_image_kind;
/* loader 仅在 EXE 构造实际改写本 ABI 的 PEB 主模块字段时建立以下恢复责任。
 * slot 为实际系统字段地址，original 为改写前值；不保存第二份 owner 或当前 PEB 镜像。
 * loader_image_detach(uc) 按承载 ABI 的系统槽宽度恢复，随后将 slot 置 0 结束责任。
 * DLL、raw 及未改写身份的内部 Uc 的 slot 为 0，无恢复动作。 */
uintptr_t * win_image_identity_slot;
uintptr_t win_image_identity_original;
/* loader_run 写入，uc_win_run_target 同线程读取；
 * 只在本次公开 RUN 调用期间为 true，返回或展开时清除，不随 GUEST 帧跨暂停保留。 */
bool win_run;
/* RUN 私有计时值，单位为纳秒。目标计时开始时存单调时钟起点，
 * 实际返回并 join 后存已用时间；未调用目标时为零。 */
uint64_t win_run_target_ns;
```
