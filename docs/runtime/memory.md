# 真实地址访存、探测与原子操作

[runtime 目录](README.md) · [设计入口](../README.md)

## 访存总览

**地址：**guest 地址即本进程真实地址，不建立引擎私有 RAM；接管实例的内存接口直接作用于真实内存并按 X 权限登记 region（见 [region 接管内存接口](../region.md#接管内存接口)），原生 API 因此可以直接使用同一 guest 地址，无需地址翻译；该地址是否可访问仍由 Windows 决定。

**归属与权限：**[region](../region.md) 拥有 guest 归属及 X；Windows 提供提交、R/W、guard 与普通模块行为。取指只按 region 判定（[取指归属判定](../region.md#取指归属判定)）：命中且 `current_x` 为真时仿真；命中但 `current_x` 为假时不执行该页，按 guest 取指 AV 投递（`ExceptionInformation[0] = 8`）；未命中即普通模块，交 dispatch 进入原生域，不查询模块、不新增登记。

**访存：**仿真读写与取指字节按[真实地址访存模型](#真实地址访存模型)访问真实页：普通页直通，KUSER_SHARED_DATA 与本线程 TEB 环境字段改道，其余页经 GUEST 探测由 Windows 决定结果；原生代码直接访问真实页。

**共享页：**guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [time_shared_read](../handlers/time.md#接口)，按时间视图及画像字段返回，其余字节为真实页内容，见 [时间与共享页](../handlers/time.md#时间与共享页)；该页只读，仿真写入经探测得到 Windows 的 AV。

## 真实地址访存模型

接管实例没有引擎私有 RAM。访存补丁改写 TLB 填充，使 Unicorn 的软件 MMU 以 guest 地址直接访问本进程真实页。页状态取自 [common_query_guest](../common/access.md#完整-guest-地址与原生-nt-辅助调用) 的查询结果与 region 的 X。TLB 项只缓存下表中的三类状态。

| 页 | TLB 项 | 访问 |
|---|---|---|
| 已提交、无 `PAGE_GUARD`、非 `PAGE_NOACCESS` 的普通页 | 直接项，读写权限取 Windows 当前保护（`PAGE_WRITECOPY` 系列视为可写，写时复制由 Windows 完成），取指另按 [region 取指归属](../region.md#取指归属判定) | 生成代码直接读写真实地址 |
| KUSER_SHARED_DATA 页；本线程真实 TEB 中含环境字段的页（x64 TEB；WoW64 的 TEB32 与 TEB64） | 改道项，每次访问进入回调 | KUSER 读交 `time_shared_read`，写按下行探测；TEB 访问中与环境字段重叠的字节读写 `runtime_instance.sample`（TEB32／本机 TEB）或 `sample64`（PE32 的 TEB64）中的对应字段，其余字节读写真实页 |
| 其余页：`PAGE_GUARD`、`PAGE_NOACCESS`、未提交、保留或页状态查询失败 | 不缓存 | 每次访问经 GUEST 探测，由 Windows 决定结果 |

TEB 环境字段偏移按公开符号布局：x64 StackBase `0x8`、StackLimit `0x10`、LastErrorValue `0x68`、LastStatusValue `0x1250`、DeallocationStack `0x1478`、GuaranteedStackBytes `0x1748`。

TEB32 另含 ExceptionList `0x0`，其余字段按相同顺序依次为 `0x4`、`0x8`、`0x34`、`0xBF4`、`0xE0C`、`0xF78`。布局依据为 Windows 11 26300 与 Wine 11.0 x64 / 新 WoW64 x86 的 ntdll、kernelbase 对应模块；Wine 的 `RtlGetLastNtStatus`、`RtlSetLastWin32Error`、`GetCurrentThreadStackLimits` 和 `SetThreadStackGuarantee` 分别使用上述错误值、栈基址 / 分配基址和栈保证大小偏移。GuaranteedStackBytes 的交接见[环境切换](execution.md#环境切换)。

后端不保存、安装或改道 x64 TEB.ExceptionList，仿真与原生代码直接读写其真实字节。[x64 异常分派](https://learn.microsoft.com/en-us/cpp/build/exception-handling-x64)使用函数表与展开数据，该字段没有后端交接消费者。上述环境字段只对当前承载线程自身改道；仿真读取其它线程的 TEB 时，访问真实页。

**GUEST 探测（probe）**是在样本 TEB 环境和样本 SP 下执行的一次实际辅助访存，用于取得 Windows 对本次访问的真实结果。发起探测的 helper 是仿真器调用的后端辅助函数。它借用当前 HOST 执行帧，只从同一 Uc CPU 读取本次 SP、EFLAGS 和 CS 段缓存表示的执行模式。PE32 WoW64 的页权限与原子探测按该实际模式选择入口：64 位 guest 走原生 AMD64 探测，32 位 guest 走 x86 探测；目标地址、访问宽度和 TEB 位置不决定入口 ABI。

x86 探测及 PE64 的同 ABI 探测经 `context_enter_guest`，PE32 的 AMD64 探测经 `context_native_enter_probe`，均不携带异常记录。安装使用本次帧中的基础 CONTEXT，仅请求 CONTROL、INTEGER、SEGMENTS；PC 为后端 `.text` 探测例程，整数寄存器取本次操作数，SP 保持 guest SP。

helper 所需选择子取实际平台 ABI，线性访问地址不重新应用一般 guest 数据段；样本 TEB 值仍由转移入口安装，不改变真实 API 交接的 guest 段语义。

探测不导出、安装或导入 guest FP/XSTATE，不建立系统扩展布局，也不写 NX CPU 输入。HOST ABI 续行仍由实际 HOST 帧的基础捕获及 NtContinue 恢复。精确访问异常只取得 EXCEPTION_RECORD 中的异常事实；未被 invalid hook 消费时，后端随后从 Uc 重新取得完整 guest CPU，在原故障指令现场正式投递 Windows。因此辅助现场不成为样本异常处理器的现场来源。完整原生 API、真实 callback、公开返回及正式异常投递继续使用完整 guest 状态。

探测访问指令前不压栈、不建帧；读为单字节读取，写为对该字节 `lock or` 0，取指按读处理。访问完成后，同 ABI 汇编或 AMD64 完成入口写入 `exception.code = 0`。完成入口保存即时 sample，再恢复本次 HOST 现场并返回调用方，不将探测辅助 PC 或寄存器导入 Uc，也不通过执行数据页制造返回异常。

```c
/* runtime.h；仅在当前实际 helper 边界读取，同一 Uc 保有其余全部权威状态。 */
typedef struct runtime_probe_cpu {
    uint64_t sp;
    uint32_t eflags;
    bool code64;
} runtime_probe_cpu_t;
void uc_win_x86_probe_cpu(uc_engine *uc, runtime_probe_cpu_t *out);
```

PE32 的高地址数据访问另以原生 AMD64 例程执行本次 1、2、4 或 8 字节的真实读写；页权限探测在选定的执行模式中仍使用单字节读／`lock or`。原子探测支持 1、2、4、8 与 16 字节，16 字节只执行一次 `lock cmpxchg16b`。PE32 x86 与 PE64 AMD64 的同 ABI 探测使用本次 HOST 栈上的 `runtime_probe_t`；PE32 AMD64 探测使用 `native_probe_t`。

异常、结果、必要 CPU 输入、操作数和精确访问指令身份只在该次调用有效。`context_native_enter_probe(runtime_frame_t *, native_probe_t *)` 在真实 C64 帧内构造基础 CONTEXT，通过现有 native frame 的 probe 借用选择辅助输入，复用 HOST/TEB 安装及恢复。

probe 不拥有正常 CPU 交接的输入、日志范围或 CPU 输出用途。PE64 没有值读写 probe 入口，普通直接访存沿原有路径执行。

若该访问在 Windows 中产生异常（AV、`STATUS_GUARD_PAGE_VIOLATION`、`STATUS_STACK_OVERFLOW` 等），我方 VEH 只在 `ExceptionAddress` 等于本次探测访问指令时认领：同 ABI 路径由本线程 `runtime_thread.probe` 标识本次探测，PE32 AMD64 路径由当前原生执行帧的 `probe` 标识。

VEH 将异常码、真实参数数量与全部有效参数写入 `probe.exception`，再将现场改为对应的探测完成入口并继续执行。完成入口恢复本次 HOST 现场。认领发生在样本 VEH 之前，因此样本处理器看不到探测本身的异常。

```c
/* runtime.h：普通与原子探测共用的内部异常事实；探测返回失败时nparams与information[0..nparams)有效。
 * 参数容量与 Windows EXCEPTION_RECORD 一致。 */
typedef struct runtime_memory_exception {
    uint32_t code, flags, nparams;
    bool second_chance; /* fast-fail 使用第二次机会；普通访存故障为 false。 */
    uint64_t address; /* 访存故障投递时取 guest 故障指令地址，CPU 故障由 runtime_exception_convert 填写 */
    uint64_t information[15];
} runtime_memory_exception_t;
typedef struct runtime_memory_fault {
    runtime_memory_exception_t exception; /* 普通／原子访问的本次故障；先由 hook 消费 */
    uc_err error; /* 实际异常与页状态确定的无效内存 hook 分类 */
} runtime_memory_fault_t;
typedef enum runtime_access {
    RUNTIME_ACCESS_READ,
    RUNTIME_ACCESS_WRITE,
    RUNTIME_ACCESS_FETCH,
} runtime_access_t;
typedef enum runtime_access_result {
    RUNTIME_ACCESS_RETRY,  /* Windows 完成访问，重新取得页面状态 */
    RUNTIME_ACCESS_NATIVE, /* 普通模块取指，已提交原生交接请求 */
    RUNTIME_ACCESS_FAULT,  /* fault 在本次调用栈，尚未提交实例异常 */
} runtime_access_result_t;
runtime_access_result_t runtime_access_result(uc_engine *uc, uint64_t address,
    runtime_access_t access, runtime_memory_fault_t *fault);
/* 无效内存 hook 未处理后才提交实际异常，写入故障退出；调用方完全退出内层后交 Windows。 */
void runtime_memory_fault(uc_engine *uc, const runtime_memory_exception_t *exception);
/* PE32 HOST 无法直接解引用的高地址访问；在实际 GUEST 环境读取／写入一次。
 * 当前承载线程，无项目锁；false 时 fault 为本次真实结果，read 的 value 不可消费。
 * 调用方沿同一无效内存 hook／重试／故障提交边界处理结果。 */
bool runtime_memory_read(uint64_t address, unsigned size, bool fetch,
    uint64_t *value, runtime_memory_fault_t *fault);
bool runtime_memory_write(uint64_t address, unsigned size, uint64_t value,
    runtime_memory_fault_t *fault);

/* runtime_int.h：一次 GUEST 探测的输入与结果；位于发起层的宿主栈，本承载线程写输入、读结果；VEH 写结果。
 * 有效期为本次 context_enter_guest 调用。runtime_thread.probe 在进入前指向它、返回后置 NULL，只由本线程读写。 */
typedef struct runtime_probe {
    uintptr_t address;       /* 本次访问在该页上的首个地址 */
    uint32_t write;           /* 汇编读取DWORD；写为true，读与取指为false */
    runtime_memory_exception_t exception; /* 普通probe以STATUS_PENDING发起、汇编完成时置0；原子probe初始为0，VEH故障时写真实异常事实 */
    const uint8_t *instruction; /* 本次选定的唯一实际访问指令，VEH精确匹配 */
} runtime_probe_t;
/* 本承载线程、已有活动层、无项目锁、非VEH；true为访问完成，false时*out为本次真实异常事实。
 * 输出由调用方拥有，只在本次访存结果消费期间使用；不保存探测辅助指令地址。 */
bool runtime_probe(gaddr_t address, bool write, runtime_memory_exception_t *out);
/* context_native.h / runtime_int.h：PE32借用当前HOST帧；成功定义result，失败定义exception。 */
typedef struct native_probe {
    runtime_memory_exception_t exception;
    uint64_t result[2];
    uint64_t instruction; /* 本次唯一实际访问指令的完整地址 */
    runtime_probe_cpu_t cpu; /* 本次 Uc 的 SP、flags、执行模式 */
    uint64_t entry, address, r8, r9, r10, r11; /* 本次 helper 的 PC 与整数操作数 */
} native_probe_t;
void context_native_enter_probe(runtime_frame_t *frame, native_probe_t *probe);
/* .text中的薄完成入口；原访问已完成或精确VEH已写exception，取即时sample后恢复HOST，不导入辅助CPU。 */
__declspec(noreturn) void context_probe_return(void);
```

两种探测都通过 `exception.code` 表达完成或实际异常，不另存一份 `status`。同 ABI 探测的 x64 / x86 汇编、PE32 AMD64 探测的完成入口按各自结构布局写入该字段。VEH 按 Windows 的真实 `NumberParameters` 复制有效参数，消费者使用同一计数。

[EXCEPTION_RECORD 官方定义](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record)给出 15 项容量，并说明 `EXCEPTION_IN_PAGE_ERROR` 的第三项为底层 NTSTATUS。

实际访存异常保存在 `runtime_memory_exception_t` 中，不另设公开查询接口。投递时取实际 CPU 的故障 PC，保留 Windows 探测产生的异常码及有效参数。CPU 指令事件使用独立的故障事实，转换归 [exception](../exception.md#cpu-故障事实与记录转换)；普通 NX 只保存现场及环境。

| 探测结果 | emu 的动作 |
|---|---|
| 完成（含 Windows 完成栈增长、写时复制） | 重新查询页状态并按上表缓存后重试本次访问；探测完成例程取得的即时 `sample` 已含 Windows 更新后的栈界限 |
| `STATUS_GUARD_PAGE_VIOLATION` | Windows 已消费该页 guard；按[一次性 PAGE_GUARD](../exception.md#一次性-page_guard) 以本次 guest 指令现场投递 |
| `STATUS_STACK_OVERFLOW` | 按[栈增长与栈溢出](../exception.md#栈增长与栈溢出)以本次 guest 指令现场投递 |
| AV 及其它异常码 | 保留探测取得的异常码、实际参数数量和全部有效参数，以本次 guest 指令现场投递；AV 按[访问违例](../exception.md#访问违例)处理，其它异常沿用原异常码 |

访存处理契约：访存实际结果先保存在本次调用栈，故障交对应无效内存 hook 消费；修复后重新取得地址、权限和 TLB 状态重试，只有未处理的故障才写入实例唯一异常并退出。已提交但保护阻止访问分类为 PROT，未提交／未映射分类为 UNMAPPED；保留原 Windows 异常记录，不二次探测已消费的 guard。公开调用和内部线程根均将实际故障投递 Windows。样本处理器可修复或修改现场继续；最终未处理异常按[终结帧与返回边界](execution.md#终结帧与返回边界)处理。

PE32 HOST 的高地址页使用既有 TLB 慢访问标记，完整 guest 地址仍是 TLB 与翻译页键，不转换为宿主指针。实际取指、读与写通过上述 GUEST 访问入口取得值或异常；低地址页继续直接访问真实页。高地址代码页同样使用原 `PageDesc` 和 SMC 失效流程，不建立另一份 guest 内存映像。

```mermaid
flowchart TD
    access[样本访存，取得当前页面与逻辑 X] --> event[消费对应普通访存 hook]
    event --> reload[丢弃 callback 前局部地址与 TLB，重新取得本次访问状态]
    reload --> ready{本次访问可完成？}
    ready -->|是| done[完成访问，结果由当前 Uc 消费]
    ready -->|否| probe[GUEST 精确探测，保存本次 Windows 故障]
    probe --> invalid[对应无效内存 hook]
    invalid -->|修复且继续| reload
    invalid -->|未处理| fault[写实例唯一故障，完全退出内层后投递 Windows]
    invalid -->|stop 或改 PC| control[消费 UC 既有停止或重取指状态]
```

页面权限与改道分类分别由实际消费者取得：TB 内容比较只消费 Windows 页面状态和 region 的逻辑 X，不计算 TEB 改道分类；TLB 填充及原子直接路径选择再取得改道分类。TEB 改道在一次访问内借用当前实例和实际 TEB 地址，逐字节匹配不重复定位线程。

**TLB 失效点**：本承载线程在每次 NX 返回 HOST、处理全局 `region_version` 变化，以及本实例内存操作实际完成后同步 TLB。实际访存 hook 返回后，后端丢弃本次 helper 缓存的地址、权限和 TLB 项，重新取得访问状态，不只等待下一轮 vm_start。

若本线程仿真期间，其它线程以原生代码释放正在访问的页，或将该页改为不可访问，直接 TLB 项仍指向该页。由此产生的宿主访存异常不属于我方认领范围，由 Windows 结束进程；这一边界与原生程序中的同类跨线程竞争一致。

## 原子 RMW

接管实例共享同一个 Windows 真实地址空间。managed 翻译使用并行内存语义，LOCK 与隐式 XCHG 通过真实原子操作完成，不得退化为独立的 load/store。普通 `uc_open` 实例保持原翻译分支。RMW 的 cmpxchg、xchg、算术/位操作及 min/max 使用真实 CAS 的结果，不以非原子读取替代。

guest cmpxchg 直接以原比较值和替换值执行一次真实 CAS，以 observed 取得实际 old，并据比较结果确定 new；比较不匹配也是本条指令的真实完成，不进入提交重试。其余需从旧值计算 new 的操作使用 CAS 循环，old/new 取自最终提交。实际访问故障沿原 invalid hook 和重试边界处理。

```mermaid
flowchart LR
    read[READ hook，stop 可取消] --> view[实际地址、权限与代码页交接]
    view --> cas{普通对齐 R/W 直接页？}
    cas -->|是| host[使用正确宽度的主机 CAS 循环]
    cas -->|否| guest[GUEST 精确 probe 执行真实 CAS]
    guest --> fault{Windows 实际结果}
    fault -->|异常| event[现有访存故障 / 用户无效访存 hook / Windows 投递]
    fault -->|完成| result[一次原子提交的 old/new]
    host --> result
    result --> after[READ_AFTER 报告实际 old]
    after --> write[WRITE 报告实际 new]
    write --> use[本条结果寄存器与标志写回]
    use --> retire{实际退出请求？}
    retire -->|否| next[下一条指令]
    retire -->|是| exit[保留显式 PC 改写，否则 PC 指向下一条；退出当前执行]
```

**WinUc 专属的原子 RMW hook 时点**：READ 仍发生在实际提交前，stop 可取消本次提交。真实原子操作提交后、guest 使用结果前，后端按 READ_AFTER、WRITE 的顺序，各报告一次实际 old 和 new。WRITE 继续使用既有回调原型，令 value=new，不增加 old 参数。

size=16 时仍沿用 int64_t value，只携带 old/new 的低 64 位；CPU 的 CAS 比较与结果始终保留完整 lo/hi，不新增长期快照。CAS 内部重试不重复触发 hook。READ_AFTER/WRITE 中的同地址修改、stop 或嵌套执行都发生在原子操作提交之后，不回滚或重复提交该操作。回调重新读取内存时，可以看到其它真实线程的新写入，因此不保证读值等于事件中的 new。普通 Uc 与 managed 非 RMW 操作保持原 hook 时序。

提交后的 READ_AFTER / WRITE 回调请求停止时，本条指令必须先写回实际结果寄存器与惰性 flags，再在下一条指令执行前退出。停止 PC 指向下一条指令，从该 PC 恢复时不重复提交 RMW。若回调通过原寄存器接口显式改写 PC，并设置了 `quit_request`，退出时优先保留该 PC，不用顺序执行的下一 PC 覆盖它。

这里把已提交的操作连同其结果寄存器和标志写回完成，称为该指令退休（retire）。退休边界读取既有 `cpu_loop_exit_requested`，同时响应当前实际的 stop、timeout 及退出请求，不只检查 hook 的 stop 标记。无论是否安装 CODE hook，执行都沿同一边界退出，不通过 GETPC 恢复到已提交的原子指令。

```c
/* DisasContext设计摘录：仅翻译本条指令期间有效，无共享运行时状态。 */
bool win_atomic_rmw; /* 原子操作生成点置位；insn_start清除；正常指令末尾消费 */
/* helper.h / mem_helper.c：只由managed原子指令在结果与flags写回后生成调用。
 * 有实际退出请求时保留quit_request的PC，否则设置next_eip；清除旧PC同步标记后直接退出。
 * 无项目锁，不重放指令，不恢复当前helper的GETPC。 */
void helper_win_atomic_retire(CPUX86State *env, target_ulong next_eip);
```

对于普通、已提交、可读写且对齐的真实页，后端按主机实际可直接执行的宽度使用主机原子 CAS：PE32 HOST 的直接路径处理低地址的 1/2/4/8 字节操作；64 位 HOST 还直接处理 16 字节操作。其余访问在当前 guest 执行模式的探测入口完成一次真实 CAS；PE32 的 64 位 guest 即使访问低地址也使用 AMD64 入口，32 位 guest 使用 x86 入口。

未对齐、跨页、TEB 环境字段改道，以及 guard、只读或未提交页的访问，由同一承载线程执行 GUEST 探测，交真实处理器和 Windows 决定访问结果与故障。

探测先安装 sample TEB，再在原真实地址执行；它不拼接两次访问，也不以“不支持”为由拒绝有效的 x86 访问。内部 probe 暂时清除 TF，原 Unicorn CPU 的 TF 与指令退休语义保持不变。后端只认领本线程本次选定访问指令的异常身份。

```c
typedef struct runtime_atomic_value {
    uint64_t lo, hi; /* 16字节操作使用两项，小宽度只用lo */
} runtime_atomic_value_t;
/* runtime.h，调用方cputlb；本承载线程、无项目锁、非VEH。直接路径的R/W与对齐由实际TLB语义满足。 */
void runtime_atomic_cmpxchg_direct(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value, runtime_atomic_value_t *observed);
/* 同承载线程进入GUEST执行一次真实CAS；true仅表示访问完成，CAS是否匹配由observed与compare判断。 */
bool runtime_atomic_cmpxchg_probe(uint64_t address, unsigned size,
    const runtime_atomic_value_t *compare, const runtime_atomic_value_t *value,
    runtime_atomic_value_t *observed, runtime_memory_fault_t *fault);
```

`runtime_atomic_cmpxchg_probe` 在本次 HOST 调用帧提供 `observed` 结果槽，以专用参数寄存器传其地址（x64 RSI、x86 ESI；CAS 使用 RAX/RDX/RBX/RCX 或 EAX/EDX/EBX/ECX 操作数）。`.text` 完成入口在首个 C 调用或寄存器重用前写出真实结果：x64 写 RAX/RDX 的 128 位，x86 将 EAX/EDX 合成低 64 位；helper 按实际宽度消费并归一化未使用位。精确探测异常只写 exception，失败不消费 observed，输入 Uc CPU 不被辅助现场覆盖。

```c
/* .text薄入口：先写真实CAS observed，再取得即时sample并NtContinue恢复本次HOST续行；不制造NX。 */
__declspec(noreturn) void context_atomic_probe_return(void);
```

输入与结果仅在本次 helper 调用栈有效；probe 进入前发布于本线程 `runtime_thread.probe`，返回后摘除。普通与原子故障共用 `runtime_memory_exception_t`，`uc_err` 分类只供无效内存 hook 选择事件类型；原地址供用户 hook 使用。

hook 未处理后，普通路径与补丁的 `win_atomic_cas` / `win_atomic_failed` 经 `runtime_memory_fault` 将全部有效异常参数写入实例唯一 `exception`，完全退出内层后投递 Windows。产生访存异常的 CAS 不算完成；比较不匹配而正常返回的 CAS 仍按前述规则完成本条指令。代码页原子写复用 Unicorn 的精确 SMC 失效，其他 TB 在各自入口消费实际源字节。
