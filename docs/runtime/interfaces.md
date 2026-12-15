# runtime 接口：构造、运行与 CPU 状态

[runtime 目录](README.md) · [设计入口](../README.md)

## 定制接口

初始化和完整运行复用 `uc_ctl`，不导出单独的初始化或执行函数。`uc_open` 仍只创建普通实例；Windows Python 中，`UC_ARCH_X86` 的 `Uc` 构造随后接管同一实例，初始模式为与解释器位数对应的 `UC_MODE_32` 或 `UC_MODE_64`。非 Windows Python 保留原 UC 路径，接受但不消费 `path` / `base`，不装载 PE，也不尝试启动 Wine。

```c
typedef struct uc_win_info {
    uint64_t image_base, entry, tls_callbacks;
    uint64_t sp, return_address;
} uc_win_info;
/* uc_open 后、首次 CPU 操作前、本线程、无锁/非 VEH。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_INIT, 3), path, base, &info);
/* 本线程、无锁/非 VEH；entry 为实际 VA，tls 为 int，completed 为 int 输出。 */
uc_ctl(uc, UC_CTL_READ_WRITE(UC_CTL_WIN_RUN, 3), entry, tls, &completed);
```

INIT 的三个参数分别为 `const wchar_t *`、`uint64_t`、`uc_win_info *`。path 为 NULL 时只建立接管实例；否则装载样本，不执行初始 TLS、DllMain 或入口。base 为 0 时由 Windows 选址，非 0 时为首选请求，实际地址通过 image_base 返回。无 PE 入口时 entry=0。mode 与 Windows Python 位数匹配；CPU 保持 lazy 初始化，可在首次 CPU 操作前设置型号。

INIT 成功才写 info；实际栈创建失败返回 UC_ERR_NOMEM，装载失败返回 UC_ERR_MAP，调用者仍拥有原 uc_open 句柄并通过 uc_close 释放已取得的实例资源。后端全局初始化的致命失败按 common 契约处理。Python 构造失败立即关闭本次实例，不交付对象。

RUN 为完整运行，不接受 until、count 或 timeout；本次暂不使用原分析 exits 配置，返回后恢复其启用状态。仅使用当前实例取得的映像，未装载映像的实例可从显式 entry 运行脚本写入的代码，不借用其它实例的 PE/TLS。默认依次调用当前 PE 数组中的全部初始 TLS callbacks，再调用指定入口；tls=0 跳过初始 TLS。

TLS 以 `(image_base, DLL_PROCESS_ATTACH, NULL)` 调用；DLL 入口以 `(image_base, DLL_PROCESS_ATTACH, startup_context)` 调用。x86 自动建立 stdcall 栈，x64 自动建立寄存器参数、对齐栈和 shadow space。

DLL 入口为 PE 入口（可含 CRT），不是另行查找导出 DllMain。EXE 执行 PE 启动入口，首参数为本进程 PEB，由 CRT 取得 main/WinMain 参数；初始栈返回地址为本实例返回边界。

RUN 在同一个公开执行帧中推进各阶段，阶段正常返回及内部缓存退出不返回 Python，不触发阶段间分析暂停。DLL BOOL=FALSE 时结束并返回 UC_ERR_MAP，不补造系统 loader 的 detach/卸载流程；其它实际执行错误返回原 uc_err。正常 DLL 入口返回后恢复启动 CONTEXT；其默认续行是本实例返回边界，入口修改 PC/SP 等字段后执行修改后的续行。EXE 的启动 CONTEXT 指向指定 PE 入口；TLS 完成后恢复它并继续运行。原生 ExitProcess 等仍直接结束承载进程，不能变成库返回。

启动 CONTEXT 的存储由实例在首次 RUN 取得，后续 RUN 重新建立本轮内容，uc_close 释放；通过 common 的系统布局和 CPU 转换建立，不借用 HOST 续行或 Unicorn CPU-only context。它是样本可读写的启动续行输入，不是另一份当前 CPU；恢复之后当前 CPU 仍由 Uc 唯一拥有。分析映像不是系统启动装载，DLL 的默认续行是分析返回边界，不冒充承载 Python 进程的初始线程现场。普通 DLL 返回以完成本轮启动为结束；不额外等待或终止样本线程。

RUN 正常完成置 completed=1；显式 emu_stop 在阶段未完成时取消本轮并置 completed=0，保留当前 CPU、Windows 在途帧和启动 CONTEXT，后续可用 emu_start 手动继续。取消不会自动继续剩余启动阶段，不建立恢复计划。异常或 hook 错误立即退出，不推进下个阶段。再次 RUN 是重新启动调用序列，不是继续取消的调用；同步及在途帧生命周期由调用方遵守实例关闭契约。

平台依据：[DllMain](https://learn.microsoft.com/en-us/windows/win32/dlls/dllmain)、[TLS directory](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-directory)、[x64 ABI](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170)。

启动 DLL 的第三参数指向 CONTEXT 的系统观察及适用边界见 [loader](../loader.md#启动-dll-的-context)；Wine 11.0 的 ntdll loader 的 LdrInitializeThunk/process_attach 传递启动 context，而 call_tls_callbacks 独立传 NULL，见 [Wine 11 loader](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/ntdll/loader.c)。

## 接管实例上的接口

Python 脚本通过 Uc 的执行、停止、寄存器、context、内存、hooks 及控制方法使用 UC 能力；需要适配的方法由 Uc 接管，并由底层完成真实内存、缓存、事件和 Windows 续行的衔接。底层复用 Unicorn C 接口，不保留额外定制执行/装载/内存/异常查询函数。各能力的行为按所属模块定义，不由与普通 Uc 的差异推导补齐、裁剪或另设接口的要求。

## Python 绑定

Python 绑定复用原始 `Uc` 类及其架构子类，不提供 `WinUc` 类或兼容别名。构造不执行绑定/DLL 版本匹配预检。

```python
class Uc:
    def __init__(self, arch, mode, cpu=None, *, path=None, base=0): ...
    def run(self, entry=None, *, tls=True) -> bool: ...
    def close(self): ...
```

Windows Python（sys.platform == 'win32'，包括 Wine 启动的 Windows Python）的 `UC_ARCH_X86` 实例经 uc_open / UC_CTL_WIN_INIT 接管；其它宿主及架构使用原 uc_open 路径。检测依据是运行解释器的实际平台，不检测 Wine 环境变量、发行版或 DLL 符号。path 支持字符串及 PathLike，base 为首选请求。Windows 后端按对应位数 Windows wheel 分发，原始 UC 库和平台分发方式继续用于非 Windows 宿主。

同一对象复用执行、停止、寄存器、context、内存、hooks 及控制方法。Python 不另存 CPU 或页面状态。close 只有在 uc_close 成功后才撤销 finalizer、清空句柄和 callback 引用；失败抛 UcError 并保留对象。

Windows 接管成功后，win_info 按属性提供 image_base、entry、tls_callbacks、sp、return_address；前两个无样本时为 0，tls_callbacks 为构造时按指针宽度读取零结尾 PE 数组所得的实际函数地址元组，无回调时为 ()。sp/return_address 为初始调用帧。它们是初始化输出，不随运行刷新。C 输出只借用构造栈，不长期保存回调数组地址。RUN 则按本次实际 PE 数组调用初始回调，不将该分析用元组作为另一份运行计划。

`run(entry=None, *, tls=True)` 的 entry=None 取 win_info.entry，显式 entry 为实际 VA；tls 默认为 True。正常完成返回 True，主动取消返回 False；执行错误抛 UcError，Python hook 异常按原绑定返回。run 适用于 Windows 接管实例；普通 UC 的原始执行控制由 emu_start 提供。run 没有自动 TLS-once 状态，每次调用均执行参数指定的完整启动序列。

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
