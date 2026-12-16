# runtime 接口：构造、运行与 CPU 状态

[runtime 目录](README.md) · [设计入口](../README.md)

## 定制接口

初始化和完整运行复用 `uc_ctl`，不导出单独的初始化或执行函数。`uc_open` 仍只创建普通实例；Windows Python 中，`UC_ARCH_X86` 的 `Uc` 构造随后接管同一实例，初始模式为与解释器位数对应的 `UC_MODE_32` 或 `UC_MODE_64`。非 Windows Python 保留原 UC 路径，接受但不消费 `path` / `base`，不装载文件，也不尝试启动 Wine。

```c
typedef struct uc_win_info {
    uint64_t image_base, entry, tls_callbacks;
    uint64_t sp, return_address;
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 本线程、无锁/非 VEH；entry 非零时为相对本实例 image_base 的 RVA，until 为 VA；timeout 单位为微秒。
 * args 借用 count 个 uint64_t 参数槽，completed 为 int 输出。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 7),
       entry, args, count, init, until, timeout, &completed);
```

INIT 的三个参数分别为 `const wchar_t *`、`uint64_t`、`uc_win_info *`。path 为 NULL 时只建立接管实例；否则装载样本，不执行初始 TLS、DllMain 或入口。base 为 0 时由 Windows 选址，非 0 时作为 PE 首选基址或 raw 内存地址请求；raw 的实际分配失败直接返回 MAP，实际地址通过 image_base 返回。PE 无入口时 entry=0；非 PE 原始二进制的 image_base 与 entry 都是实际内存基址，TLS 为空。mode 与 Windows Python 位数匹配；CPU 保持 lazy 初始化，可在首次 CPU 操作前设置型号。

INIT 成功才写 info；实际栈创建失败返回 UC_ERR_NOMEM，装载失败返回 UC_ERR_MAP，调用者仍拥有原 uc_open 句柄并通过 uc_close 释放已取得的实例资源。后端全局初始化的致命失败按 common 契约处理。Python 构造失败立即关闭本次实例，不交付对象。

RUN 的七个参数依次为 `uint64_t entry`、`const uint64_t *args`、`size_t count`、`int init`、`uint64_t until`、`uint64_t timeout`、`int *completed`。只使用本实例取得的映像。显式非零 entry 是相对本实例实际 image_base 的 RVA，目标 VA 为 image_base + entry；没有装载映像时基址为零，保留脚本地址调用。本次暂不使用原分析 exits 配置，返回后恢复其启用状态。

runtime 以 NONE / PE / BINARY 闭集区分未装载、PE 映像与原始二进制，装载种类由 loader 成功返回的格式结果确定，实际基址来自同一次 info 输出。BINARY 不解析 PE 头；其内存由 memory 唯一 owner 记录回收，只有 PE 路径使用 loader 的模块身份与 detach。公开 Uc 与 uc_win_info 布局不增加字段。

`init` 默认为 0。原始二进制默认从实际基址执行，args=None 时不传参数，init=True 没有前置动作。PE 映像省略全部参数时只调用 PE 入口，不执行额外 TLS 初始化。每次启用时，先按当前 PE 数组顺序执行全部初始 TLS callback，再为 DLL 执行其 PE 入口（可含 CRT/DllMain）。EXE 的 PE 入口属于随后执行的目标。`init=0` 跳过前置 TLS/DllMain 初始化；目标若是 DLL 的 PE 入口，仍按目标调用执行；不维护初始化一次状态。前置初始化及 DLL 启动入口改写后的自动续行不受本次 RUN 的 until/timeout 限制，但用户 hook 仍可调用 emu_stop；此时返回 completed=0，保留当前自动阶段；尚未开始的显式目标及其 args、until、timeout 安排随本次 RUN 返回取消。

TLS 以 `(image_base, DLL_PROCESS_ATTACH, NULL)` 调用。RUN 自动准备 DLL 入口参数时，以 `(image_base, DLL_PROCESS_ATTACH, context)` 调用其 PE 入口（包含 CRT/DllMain）。context 采用 common 的 Windows CONTEXT 布局，从同一 Uc 的 guest CPU 导出基础状态；它是本次分析调用的独立启动现场，不捕获 HOST 的 C 调用续行。独立 DLL 分析的默认启动入口为已有 `context_return_boundary`，启动参数为当前进程 PEB：x86 / WoW64 分别写入 EAX / EBX，x64 分别写入 RCX / RDX。

调用 DLL 入口前仅保存原启动入口值。入口实际返回时先消费该次真实 BOOL；FALSE 返回 UC_ERR_MAP，不执行改写目标，也不补造系统 loader 的 detach/卸载流程。TRUE 时比较独立 CONTEXT 中的启动入口：未改写则完成本阶段；已改写则先记录一次[启动入口改写事件](../trace/format.md#dll-启动入口改写事件)，再把新入口与该结构中对应的启动参数转换到现有 Uc 根调用帧自动执行。地址归属、普通 Windows API、异常与真实线程退出仍走原分派。自动入口的普通返回结束本阶段，其返回值不再作为 DllMain BOOL 使用；随后才调用显式目标。自动续行不新建线程、不直接调用系统 RtlUserThreadStart，也不把整份 HOST CONTEXT 安装到 Uc。

此检测只适用于 RUN 自动提供 CONTEXT 的 DLL 入口调用，包括省略 init 的 `run()`。显式 args 覆盖 DLL 目标参数时，第三参数由脚本自行安排，不自动推断为 CONTEXT；纯 emu_start 手工调用同样不新增检测。init=True 的前置 DLL 入口仍由后端自动准备参数，显式 args 只属于随后的目标。

独立 CONTEXT 的存储由实例在首次需要时取得，下一次准备 DLL 入口参数时覆盖，uc_close 释放。DllMain 对它的改写保留，不回滚；脚本可在入口 hook 中取得第三参数地址，再用 mem_read 观察，不新增查询接口。自动续行只消费上述启动入口与参数；CONTEXT 中的入口是实际 VA，不经过公开 RUN entry 的 RVA 转换。其余字段不据此扩大 HOST 现场保存或恢复范围。

当前 RUN 的 TLS/DllMain/自动入口阶段及原入口值由实例唯一持有；实际执行帧仅在执行期间借用。暂停时这些数据保留，emu_start 从当前 PC 继续后在 DLL 入口真正返回时完成判定，或继续已进入的自动入口，不重跑已完成的 TLS/DllMain、不重复记录事件；嵌套 emu_start 不消费外层阶段。前置初始化暂停使 RUN 返回后，不保留尚未开始的显式目标、参数槽或停止限制；emu_start 只继续当前初始化与自动续行，完成后停在返回边界，若仍需目标则由脚本另行 run。正常完成或执行错误结束当前自动阶段，新的 RUN 放弃旧阶段并建立新调用，uc_close 释放自有数据；原生在途帧仍遵守实例关闭契约。

entry=None/0 表示使用当前 PE 入口或原始二进制基址；未装载映像时没有默认目标。启用 init 后，DLL 的 PE 入口已经属于初始化，省略 entry 时不再重复调用；显式非零 entry 按本实例实际基址加 RVA 得到随后独立调用的目标，不替换初始化入口。until 与 emu_start 的 begin/end 仍使用 VA。

args 为 NULL 时采用默认参数：目标为 DLL 的 PE 入口时自动传入模块、DLL_PROCESS_ATTACH 和独立 CONTEXT；EXE 的 PE 入口则传 PEB；原始二进制及其它目标无参数。显式提供参数数组（包括空数组）时使用该数组，不猜测函数原型。args 是调用方提供的整数或指针参数槽，Python 将每槽以 uint64_t 保存到本次调用期间有效的数组。x86 按 32 位机器字逐槽入栈，参数布局适用于 cdecl/stdcall；x64 按 Windows x64 ABI 将前四槽写入 RCX/RDX/R8/R9，其余入栈，并准备 shadow space 和对齐栈。字符串、缓冲区和结构体指针由调用方持有至本次目标调用结束；64 位按值参数在 x86 下由调用方按实际栈字拆分。浮点、向量及其它调用约定的手动寄存器/栈控制继续由 emu_start 提供，不从普通 Python 值猜测原型。目标参数在初始化完成后才安装，不会被 TLS/DllMain 覆盖。EXE 入口的 main/WinMain 参数仍由 CRT 处理。

每次 RUN 的目标调用使用本实例初始栈建立新的返回帧；它不是继续暂停调用的入口。until 为零时不限地址，否则在目标执行到该 VA、尚未执行该位置指令时停止。timeout 为零时不限时，否则从目标 uc_emu_start 开始计时，单位为微秒；前置初始化和自动续行不计时。默认 DLL PE 入口作为目标执行时，本次限制只作用于该入口调用，返回后追加的自动续行不继续消耗这份目标限制。脚本随后 emu_start 的停止参数仍按其本次 UC 调用生效。原生 API 阻塞期间保留停止请求，在控制返回后端后消费，不强行中断 Windows 调用。

目标到达本实例返回边界时 completed=1；只有初始化而没有目标时，初始化正常结束也为 1。目标因 until、timeout 或 emu_stop 停止时为 0，保留当前 CPU 和真实 Windows 在途帧。脚本用当前 PC 与 emu_start 继续同一次调用，不重置栈。异常返回原 uc_err，Python hook 异常按原绑定返回。自动阶段停止后可用 emu_start 继续；后续 RUN 则建立新的初始化/目标调用。原生 ExitProcess 等仍直接结束承载进程，不能变成库返回。

平台依据：[DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)、[TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)、[CONTEXT 布局](../common/context.md#系统布局与复制)、[x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170)。系统启动时 DllMain 第三参数的历史观察及本项目独立结构的边界见 [loader](../loader.md#启动-dll-的-context)。

## 接管实例上的接口

Python 脚本通过 Uc 的执行、停止、寄存器、context、内存、hooks 及控制方法使用 UC 能力；需要适配的方法由 Uc 接管，并由底层完成真实内存、缓存、事件和 Windows 续行的衔接。底层复用 Unicorn C 接口，不保留额外定制执行/装载/内存/异常查询函数。各能力的行为按所属模块定义，不由与普通 Uc 的差异推导补齐、裁剪或另设接口的要求。

## Python 绑定

Python 绑定复用原始 `Uc` 类及其架构子类，不提供 `WinUc` 类或兼容别名。构造不执行绑定/DLL 版本匹配预检。

```python
class Uc:
    def __init__(self, arch, mode, cpu=None, *, path=None, base=0): ...
    def run(self, entry=None, args=None, *, init=False, until=None, timeout=None) -> bool: ...
    def close(self): ...
```

Windows Python（sys.platform == 'win32'，包括 Wine 启动的 Windows Python）的 `UC_ARCH_X86` 实例经 uc_open / UC_CTL_WIN_INIT 接管；其它宿主及架构使用原 uc_open 路径。检测依据是运行解释器的实际平台，不检测 Wine 环境变量、发行版或 DLL 符号。path 支持字符串及 PathLike，base 为首选请求。Windows 后端按对应位数 Windows wheel 分发，原始 UC 库和平台分发方式继续用于非 Windows 宿主。

同一对象复用执行、停止、寄存器、context、内存、hooks 及控制方法。Python 不另存 CPU 或页面状态。close 只有在 uc_close 成功后才撤销 finalizer、清空句柄和 callback 引用；失败抛 UcError 并保留对象。

Windows 接管成功后，win_info 按属性提供 image_base、entry、tls_callbacks、sp、return_address；image_base 为实际基址，entry 为 PE 入口或原始二进制首字节的实际 VA；前两个无样本时为 0，tls_callbacks 为构造时按指针宽度读取零结尾 PE 数组所得的实际函数地址元组，无回调时为 ()。sp/return_address 为初始调用帧。它们是初始化输出，不随运行刷新。C 输出只借用构造栈，不长期保存回调数组地址。RUN 则按本次实际 PE 数组调用初始回调，不将该分析用元组作为另一份运行计划。

`run(entry=None, args=None, *, init=False, until=None, timeout=None)` 的 entry=None/0 采用所属映像的默认目标，非零 entry 使用相对实际 image_base 的 RVA；参数及停止范围见[定制接口](#定制接口)。args=None 使用所属入口的默认参数，until=None、timeout=None 均表示不限。正常完成返回 True，按地址、超时或 emu_stop 停止返回 False；执行错误抛 UcError，Python hook 异常按原绑定返回。run 适用于 Windows 接管实例；普通 UC 的原始执行控制由 emu_start 提供。每次 init=True 都执行完整前置初始化，不保存初始化一次状态。

初始化与运行分开；脚本也可直接使用 emu_start 自行安排 TLS、DLL 和任意函数，不被 run 强制接管。Python 不实现系统 handler。真实地址、CONTEXT、异常分派及线程同步按所属模块契约执行。

## TLS 处理器收尾

初始化只登记真实静态 TLS 数据，不执行初始样本 callback。C 接口通过 `uc_win_info.tls_callbacks` 返回回调数组地址。[Python 绑定](#python-绑定)在构造时读取一次数组，脚本遍历 `win_info.tls_callbacks` 中的函数地址，自行调用 `emu_start`。后续线程创建和退出由 Windows loader 触发通知，[TLS 桥](../loader.md#静态-tls-与真实线程通知)读取样本当时的回调数组，按原调用约定执行回调并正常返回。

## 执行、hook 与停止范围

CODE / MEM 类用户 hook 观察由该 Uc 仿真执行的指令与访存。Windows API 和 callback 中实际原生执行的代码及其写入不触发这些 hook；回调进入受管 guest 代码、改由该 Uc 仿真后，仍按普通仿真路径触发 hook。执行缓存由后端内部同步。`until` / `count` / `timeout` 按 Unicorn 原语义：`until` 在仿真到达该地址时停止，`count` 计 Unicorn 执行的指令（原生代码不由 Unicorn 执行，不计入），`timeout` 为本次公开调用起算的计时，原生调用期间照常计时，到期的停止请求按[执行入口](execution.md#执行入口与宿主续行)在控制返回后端后消费；故障、中断与特殊指令事件按[事件处理](execution.md#事件处理)。

## WoW64 CPU 与混合执行

接管实例的创建模式只决定初始调用 ABI，不作为后续指令译码或 CPU 传输的位宽。WoW64 的 x86 初态属于 IA-32e compatibility mode；当前执行方式由同一 Uc CPU 的 CS 描述符及架构标志决定。远跳转、远调用、远返回与 IRET 使用 Unicorn 原有架构语义，模式改变不创建第二个 Uc，也不重置执行限制。普通 `uc_open` 实例保留上游行为。

CPU 是全部寄存器与段缓存的权威所有者。原生交接的固定传输格式包含完整 16 项 GPR、64 位 PC、EFLAGS、ES/CS/SS/DS/FS/GS 段缓存及完整 x87/SSE/AVX 状态；compatibility mode 期间也保留其不可直接寻址的扩展寄存器。该格式只服务当前交接，不成为另一份长期 CPU。Windows 现场未包含的寄存器不能因创建模式为 32 位而清零；现场转换先取得当前 Uc 输入，再合入 Windows 实际提供的组。

```c
/* runtime.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;
    uint32_t limit, flags;
    uint16_t selector;
} runtime_cpu_segment_t;
typedef struct runtime_cpu_state {
    uint64_t gpr[16], pc;
    uint32_t eflags;
    uint8_t fx[512], ymmh[256];
    runtime_cpu_segment_t segment[6];
} runtime_cpu_state_t;
```

`fx` 为 FXSAVE 表示，包含完整 ST0–7、XMM0–15、控制状态、FIP/FDP/FOP；FIP/FDP 的字段形状按本次 CS 的实际执行方式选择。`ymmh` 保留 YMM0–15 的上半部。`uc_win_x86_state_get` 定义整个传输值，`uc_win_x86_state_set` 安装给同一 CPU 并同步段缓存与译码标志；两者仅由持有该 Uc 的线程调用，不在持锁或 VEH 内运行。

```c
/* 当前线程、无项目锁、非 VEH；由 Windows 适配填写本次初态，存储归调用方。 */
typedef struct runtime_x86_platform {
    uint64_t teb32, teb64;
    runtime_cpu_segment_t segment[6];
    runtime_cpu_segment_t code64;
} runtime_x86_platform_t;
void runtime_x86_platform(runtime_x86_platform_t *out);
```

完整平台初态及其段描述符用于后端平台初始化和 CPU attach。后续现场捕获按本次 Windows CONTEXT 的有效组读取实际选择子及描述符；TEB 字段访问只取得当前线程所需的真实 TEB 地址，不重新采集平台段初态，也不新增线程期地址副本。Unicorn 为本实例取得用户段描述符存储，CPU 释放时归还；真实 Windows GDT 与 TEB 仍由系统持有。公开段寄存器写入按当前 GDTR/LDT 的实际描述符更新段缓存，描述符观察读取不需要活动执行帧。失效的描述符、权限或实际读取失败按 UC 寄存器接口返回异常错误，不改变 CPU。

接管实例及其 `uc_context` 的寄存器接口支持完整 x86-64 寄存器集合，同时保留 UC 同名 32/16/8 位别名、batch 与 context 读写。context 保存、恢复直接使用 Unicorn CPU 映像，包含段缓存与当前模式；context 的内部访问能力随 context 自身存活，不借用源 Uc 的生命周期。

`emu_start(begin, ...)` 将完整 begin 写入当前 CPU，停止后在 64 位代码中继续执行时不截断 PC。`uc_query` / `ctl_get_mode` 仍报告创建模式，当前译码方式由 CPU 架构状态表达。

### 自有段描述符表与 context

接管 CPU 自有的用户段描述符表由 Uc 取得并释放。保存的 CPU context 同时拥有这张自有表的字节副本，其自有 GDTR 以 context 模式元数据中的归属位表示，内容不保存 context 缓冲区的裸指针。`context_reg_*` 按当前 context 地址计算副本位置，恢复到 Uc 时指向目标 Uc 自有表。

Python 既有 bytes/pickle 搬移 context 后仍可直接读写和恢复。因此离开原 Uc 生命周期后，`context_reg_*` 仍可独立消费该 context。样本设置的外部 GDTR/LDT 地址仍是 guest 内存地址，CPU context 不复制其内存或生命周期。

普通 Uc 显式恢复含 WinUc 自有 GDT 的 context 时，x86 架构导入仅复制固定 CPU 区，把 GDT 副本取得为目标 Uc 资源并重定位 GDTR；后续架构 restore 负责该资源的导入，关闭 Uc 释放。该动作不设置 `uc->win`、不启用 Windows 访存或 hooks，也不把表映射到普通 Uc 的虚拟内存。

普通 Uc 的 `context_size/save` 仍保持原 CPU-only 路径，已分配的普通 context 容量不因导入改变；其 GDTR 仍按普通内存模型只保存地址。纯普通 Uc 之间恢复保持原 generic 路径。

WinUc 从 CPU-only context 恢复时保留 attach 确定的私有表存储与容量，只安装来源 GDTR；已有 context 的保存容量保持稳定。
