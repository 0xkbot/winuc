# 真实地址、内存归属与仿真访存

本文从同一真实地址空间出发，定义 region 归属和执行权限、脚本内存适配、元数据发布，以及仿真读写、GUEST 探测和原子操作。内存 API 的同原型策略归 [memory handler](../handlers.md#内存-api-与写入归档)，翻译块的失效与重新译码归[代码与缓存](translation.md)。

`runtime/memory.c` 负责 `runtime_mem_*`、TLB 页权限及代码一致性适配；`memory/` 负责真实内存保护、脚本 reservation、region 和内存 API 策略。前者使用 Unicorn 实例及缓存接口，后者唯一持有内存归属与策略状态。

guest 地址与范围长度不随后端 PE 位数收窄：地址使用 `gaddr_t`，范围长度使用 `uint64_t`。构造时的表容量与宿主缓冲区长度使用 `size_t`，已发布表的记录数使用[固定 64 位字段](#region-状态与发布)。Windows API 的原型保持所属 ABI；API 返回的地址与长度在消费其实际结果时扩展为内部范围，不能经宿主指针类型截断。

[归属与权限](#归属与登记) · [脚本内存](#接管内存接口) · [发布与回收](#region-状态与发布) · [仿真访存](#真实地址访存模型) · [原子操作](#原子-rmw)

## 访存总览

**地址：**guest 地址即本进程真实地址，不建立引擎私有 RAM；接管实例的内存接口直接作用于真实内存并按 X 权限登记 region（见 [region 接管内存接口](#接管内存接口)），原生 API 因此可以直接使用同一 guest 地址，无需地址翻译；该地址是否可访问仍由 Windows 决定。

**归属与权限：**region 拥有 guest 归属及 X；Windows 提供提交、R/W、guard 与普通模块行为。取指只按 region 判定（[取指归属判定](#取指归属判定)）：命中且 `current_x` 为真时仿真；命中但 `current_x` 为假时不执行该页，按 guest 取指 AV 投递（`ExceptionInformation[0] = 8`）；未命中即普通模块，交 dispatch 进入原生域，不查询模块、不新增登记。

**访存：**仿真读写与取指字节按[真实地址访存模型](#真实地址访存模型)访问真实页：普通页直通，KUSER_SHARED_DATA 与本线程 TEB 环境字段改道，其余页经 GUEST 探测由 Windows 决定结果；原生代码直接访问真实页。

**静态 TLS：**受管主 EXE 的仿真指令读取本线程 TEB 中的静态 TLS 表指针时，按 [runtime 静态 TLS 寻址视图](runtime.md#静态-tls-寻址视图)取得当前线程的 GUEST 表。真实 TEB、原生 API 和 Windows loader 保持系统原表。公开 `uc.mem_read` / `uc.mem_write` 仍访问指定地址的实际进程内存，不经仿真 TEB 字节改道；直接读取真实 TEB 的 TLS 指针得到系统原表地址，读取已取得的 GUEST 表地址则得到后端实际分配的指针表。系统 TLS 数据块本身仍是真实共享地址，仿真和原生代码对同一数据块的读写不另复制。

**共享页：**guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [time_shared_read](../handlers.md#时间接口)，按时间视图及画像字段返回，其余字节为真实页内容，见 [时间与共享页](../handlers.md#时间与共享页)；该页只读，仿真写入经探测得到 Windows 的 AV。

## 归属与登记

guest 指按下表装载、映射与改权明确登记的样本地址范围；其余内存统称为**普通模块**，采用原生执行。guest 没有当前 X 权限就不能执行。X 相关变化由对应同原型 HOOK 与 UC 接口发布；样本显式写 API 的请求和结果保留行为日志，但不据此推导执行归属。取指时只消费 region，不再查询其它归属来源。

这里的“普通模块”是执行归属类别，不表示该地址一定属于一个 PE 模块。X 表示执行权限；region 保存样本可见的 X，真实页的执行权限则可能已被后端撤掉，用来触发 NX 接管。

| 登记来源 | 时点 | 去 X |
|---|---|---|
| 样本映像 | [UC_CTL_WIN_INIT](loader.md#装载) 在依赖前准备 NX，依赖与 TLS 登记成功后发布 region | 依赖初始化前撤 X，发布前不接管目标取指 |
| 样本分配或映射的内存 | 分配 HOOK 成功后；映射 HOOK 成功后经 [memory_add_mapped](../handlers.md#映射)（SEC_IMAGE 与普通视图） | 是，按 [CFG 有效调用目标](../handlers.md#cfg-有效调用目标) |
| 不在 region 内的本进程页被样本改为带 X | Protect HOOK 原调用成功后（[memory_track_code](#接口与块结构)） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |
| 脚本经原接口映射的内存 | `uc_mem_map` 成功后（[接管内存接口](#接管内存接口)） | 是，按 [CFG 有效调用目标](../handlers.md#cfg-有效调用目标) |
| 不在 region 内的页被脚本经 `uc_mem_protect` 标为带 X | Protect 成功后（memory_track_code） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |

普通模块映像页在实际 Protect(X) 纳入 region 后保留宿主 X：仿真控制流进入这些页时由仿真器执行，原生代码调用时仍原生执行。后端不备份这些页的权限或内容。WriteProcessMemory / NtWriteVirtualMemory 的样本请求与真实结果保留行为日志，原参数交 Windows；写入本身不发布 region，完成量不由后端替换、读取或复制。既有 region 的代码修改由实际字节一致性消费；其余映像或宿主 X 页保持普通执行归属，可通过 UC 改权或实际 Protect(X) 明确纳入。跨进程写入仍交 Windows，原调用返回后按 [memory 跨进程写入归档](../handlers.md#跨进程写入归档) 保存满足条件的请求数据；Windows 内部写入仍由 Windows 处理。

下文所说的去 X、建立或维持 NX，都只用于我方执行接管干预。样本自身的 guard、不可访问保护及其异常仍沿 Windows 原请求和原处理路径执行，不因地址已受管而改写或修补。handler 按实际 API 结果更新 region；只有我方干预本身无法建立或收束时，才进入内部致命路径。

## 取指归属判定

```mermaid
flowchart TD
    fetch[仿真取指] --> hit{region 命中？}
    hit -->|是| executable{current_x 为真？}
    executable -->|是| exec[按页面语义读取当前页指令字节]
    executable -->|否| fault[报告 guest 取指 AV，ExceptionInformation 第 0 项为 8<br/>不登记、不执行该页，交 env 投递]
    hit -->|否：普通模块| native[交 dispatch 按原目标进入原生域<br/>能否执行由 Windows 决定]
    exec --> cache[按代码一致性核对翻译与当前字节，再执行指令]
```

判定点在读取指令字节处（原 Unicorn 报告 `UC_ERR_FETCH_UNMAPPED` 的位置）。Unicorn 2.1.4 的 `translator_loop` 与 `disas_insn` 先以 `uc_addr_is_exit` 判断 `until` / exits，命中即停止，不读取指令字节；此前 `tb_gen_code` 取代码页只填 TLB（`accel/tcg/translator.c`、`target/i386/translate.c`、`accel/tcg/cputlb.c`）。因此终点先于归属判定生效。真实返回与展开入口按普通原生目标执行；仿真 store 不触发登记，每次实际访问仍遵循[页面语义](#页面语义)。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](runtime.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

| 本次实际访问的故障 | 上报与处理 |
|---|---|
| guest 取指、读或写不可访问，或所需页状态查询失败 | 由 [GUEST 探测](#真实地址访存模型)取得实际访问结果；AV 字段及跨页故障地址见[访问违例](exception.md#访问违例) |
| 样本一次性 `PAGE_GUARD` 违例 | Windows 先消费 guard，再按 guest 故障现场交接；见[一次性 PAGE_GUARD](exception.md#一次性-page_guard) |
| 真实线程样本栈的 guard 边界 | GUEST 探测交 Windows 增长；失败按 guest 故障现场交接，见[栈增长与栈溢出](exception.md#栈增长与栈溢出) |

跨页、向量、部分完成与故障上报语义归 [异常交接 访问违例](exception.md#访问违例)，不使用后端必要访存的致命路径。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。

## 真实地址访存模型

接管实例没有引擎私有 RAM。访存补丁改写 TLB 填充，使 Unicorn 的软件 MMU 以 guest 地址直接访问本进程真实页。页状态取自 [common_query_guest](common.md#完整-guest-地址与原生-nt-辅助调用) 的查询结果与 region 的 X。TLB 项只缓存下表中的三类状态。

| 页 | TLB 项 | 访问 |
|---|---|---|
| 已提交、无 `PAGE_GUARD`、非 `PAGE_NOACCESS` 的普通页 | 直接项，读写权限取 Windows 当前保护（`PAGE_WRITECOPY` 系列视为可写，写时复制由 Windows 完成），取指另按 [region 取指归属](#取指归属判定) | 生成代码直接读写真实地址 |
| KUSER_SHARED_DATA 页；本线程真实 TEB 中含环境字段的页（x64 TEB；WoW64 的 TEB32 与 TEB64） | 改道项，每次访问进入回调 | KUSER 读交 `time_shared_read`，写按下行探测；TEB 访问中与环境字段重叠的字节读写 `runtime_instance.sample`（TEB32／本机 TEB）或 `sample64`（PE32 的 TEB64）中的对应字段，其余字节读写真实页 |
| 其余页：`PAGE_GUARD`、`PAGE_NOACCESS`、未提交、保留或页状态查询失败 | 不缓存 | 每次访问经 GUEST 探测，由 Windows 决定结果 |

TEB 环境字段偏移按公开符号布局：x64 StackBase `0x8`、StackLimit `0x10`、LastErrorValue `0x68`、LastStatusValue `0x1250`、DeallocationStack `0x1478`、GuaranteedStackBytes `0x1748`。

TEB32 另含 ExceptionList `0x0`，其余字段按相同顺序依次为 `0x4`、`0x8`、`0x34`、`0xBF4`、`0xE0C`、`0xF78`。这些是当前后端环境读写及访存改道共同使用的字段偏移，不将它们扩展为完整 TEB 布局。GuaranteedStackBytes 的交接见[环境切换](runtime.md#环境切换)。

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

实际访存异常保存在 `runtime_memory_exception_t` 中，不另设公开查询接口。投递时取实际 CPU 的故障 PC，保留 Windows 探测产生的异常码及有效参数。CPU 指令事件使用独立的故障事实，转换归 [exception](exception.md#cpu-故障事实与记录转换)；普通 NX 只保存现场及环境。

| 探测结果 | emu 的动作 |
|---|---|
| 完成（含 Windows 完成栈增长、写时复制） | 重新查询页状态并按上表缓存后重试本次访问；探测完成例程取得的即时 `sample` 已含 Windows 更新后的栈界限 |
| `STATUS_GUARD_PAGE_VIOLATION` | Windows 已消费该页 guard；按[一次性 PAGE_GUARD](exception.md#一次性-page_guard) 以本次 guest 指令现场投递 |
| `STATUS_STACK_OVERFLOW` | 按[栈增长与栈溢出](exception.md#栈增长与栈溢出)以本次 guest 指令现场投递 |
| AV 及其它异常码 | 保留探测取得的异常码、实际参数数量和全部有效参数，以本次 guest 指令现场投递；AV 按[访问违例](exception.md#访问违例)处理，其它异常沿用原异常码 |

访存处理契约：访存实际结果先保存在本次调用栈，故障交对应无效内存 hook 消费；修复后重新取得地址、权限和 TLB 状态重试，只有未处理的故障才写入实例唯一异常并退出。已提交但保护阻止访问分类为 PROT，未提交／未映射分类为 UNMAPPED；保留原 Windows 异常记录，不二次探测已消费的 guard。公开调用和内部线程根均将实际故障投递 Windows。样本处理器可修复或修改现场继续；最终未处理异常按[终结帧与返回边界](runtime.md#终结帧与返回边界)处理。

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

`runtime_atomic_cmpxchg_probe` 的同 ABI 分支在本次 HOST 调用帧提供 `observed` 结果槽，以专用参数寄存器传其地址（x64 RSI、x86 ESI；CAS 使用 RAX/RDX/RBX/RCX 或 EAX/EDX/EBX/ECX 操作数）。`.text` 完成入口在首个 C 调用或寄存器重用前写出真实结果：x64 写 RAX/RDX 的 128 位，x86 将 EAX/EDX 合成低 64 位；helper 按实际宽度消费并归一化未使用位。精确探测异常只写 exception，失败不消费 observed，输入 Uc CPU 不被辅助现场覆盖。

PE32 中的 AMD64 分支使用本次调用栈上的 `native_probe_t`。汇编将实际 CAS 结果交给 RDX/R8，原生 C 完成函数写入 `probe.result`；恢复 HOST32 后，调用方才将结果复制至 `observed`。失败时只消费本次 exception，不读取结果槽。

```c
/* 同 ABI 的 .text 薄入口：先写真实 CAS observed，再取得即时 sample 并恢复本次 HOST 续行；不制造 NX。 */
__declspec(noreturn) void context_atomic_probe_return(void);
```

输入与结果仅在本次 helper 调用栈有效。同 ABI 分支将 probe 发布于本线程 `runtime_thread.probe`，返回后摘除；PE32 的 AMD64 分支由本次 `runtime_native_frame_t.probe` 借用，供原生 VEH 精确定位。普通与原子故障共用 `runtime_memory_exception_t`，`uc_err` 分类只供无效内存 hook 选择事件类型；原地址供用户 hook 使用。

hook 未处理后，普通路径与补丁的 `win_atomic_cas` / `win_atomic_failed` 经 `runtime_memory_fault` 将全部有效异常参数写入实例唯一 `exception`，完全退出内层后投递 Windows。产生访存异常的 CAS 不算完成；比较不匹配而正常返回的 CAS 仍按前述规则完成本条指令。代码页原子写复用 Unicorn 的精确 SMC 失效，其他 TB 在各自入口消费实际源字节。
## 接口与块结构

region 的块结构与核心接口如下，内部声明位于 `region.h`。当前表、发布根与读者计数器均由 region 唯一持有，内部布局定义在 `region_int.h`，只供本模块的写者和共享读实现使用。HOST 与 PE32 内嵌 AMD64 读者使用同一份当前状态；runtime 不读取表布局或操作读者计数。

映射范围的 Windows 页面消费与撤 X 归 [memory_add_mapped](../handlers.md#映射)，region 只接收其实际发布结果。

```c
typedef struct region_info {
    gaddr_t base;
    uint64_t size;                 // region 发布的当前块范围，不随 HOST 指针宽度收窄
    bool current_x, allocation_x;   // region 发布当前/登记 X；供取指和查询视图读取
    bool host_x;                    // 样本改过的普通模块映像页：保留宿主 X、不去 X；memory_track_code 写，
                                    // Protect HOOK 读并以原请求直接调用；其余块为 false
} region_info_t;

/* 修改 region 当前块时持独占锁，snapshot 复制时持共享锁；锁内只读写元数据。
 * 分配、guest 访问、系统查询及 Unicorn 操作在锁外。 */
extern SRWLOCK region_lock;
/* 全局版本：每次拓扑发布后、或实际 decommit 后以 release 原子加一；emu 以 acquire 读取并与本实例已同步的值比较，
 * 不等即在继续执行前同步 TLB 与翻译缓存，不需查表即可判断有无变化。 */
extern _Atomic(uint64_t) region_version;
void region_init(void);
// 按值返回；先登记原子读者借用、再加载当前表，复制完结束借用；无锁、不等待、不分配，可在 VEH 调用。
bool region_lookup(gaddr_t p, region_info_t *out);
// Windows 已完成实际操作；当前线程、无项目锁/VEH。
// 只更新既有块的 current_x，保留登记 X；不在 region 内的带 X 缺口由 memory_track_code 登记。
void region_protect(gaddr_t p, uint64_t n, bool x);
// 新范围登记：[p, p+n) 成为 guest，current_x = allocation_x = x，host_x 为 false；覆盖既有交集。
// 调用方：分配 / 映射 HOOK 成功后、uc_mem_map。
void region_add(gaddr_t p, uint64_t n, bool x);
// 真实 release/解除映射后撤销当前范围，使相应执行缓存失效。
void region_remove(gaddr_t p, uint64_t n);
// 真实 decommit 后只推进全局 region_version；不拆片、不发布表，保留归属及当前/登记 X。
void region_decommit(void);
/* 只登记带 X 的缺口；既有块保留。host_x 由 memory 消费 Windows 页面来源后给出。 */
void region_track(gaddr_t p, uint64_t n, bool host_x);
// 列出当前全部块（uc_mem_regions 使用）：*count 为块数，返回私有堆数组，所有权移交调用方，以 common_free 释放。
region_info_t *region_snapshot(size_t *count);
```

表项存在即表示该范围属于 guest；提交、R/W 和 guard 状态仍由 Windows 提供。`current_x` 表示当前 guest 执行权限，`allocation_x` 表示登记时的执行权限，两者分别用于 Protect 与 AllocationProtect 查询视图。decommit 保留归属以及当前和登记时的 X，访问会因 Windows 的实际未提交状态而失败；只有 release 或解除映射才撤销范围。实际系统状态统一通过 [common_query_guest](common.md#系统入口与对象身份) 取得固定 64 位 `MEMORY_BASIC_INFORMATION64` 查询结果，本模块不另设查询接口。

| 操作 | 当前状态与执行缓存 |
|---|---|
| 新范围登记 | 建立归属及当前/登记 X |
| 实际完成写入 | region 不参与；字节变化由 emu 的[代码一致性](translation.md#代码一致性)在执行前发现并重译 |
| Protect | 提交实际当前 X 与范围变化，使受影响执行映射失效 |
| decommit | 不改变拓扑及当前/登记 X，只推进全局版本，使各实例重新取得 Windows 实际页状态 |
| release / 解除映射 | 撤销实际范围的表项和执行映射 |
| 同址重新登记 | 按新范围建立当前状态，不复用已撤销的执行映射 |

`region_version` 是 region 唯一的执行缓存版本。各 Uc 保存自身已同步到的版本值，不保存逐块版本。拓扑更新发布新根后，通过 `atomic_fetch_add_explicit(..., 1, memory_order_release)` 推进版本。decommit 使用同样的原子加一，不复制或拆分当前表，因此两类写入不会覆盖彼此的递增。

承载线程在继续执行前读取该版本，并同步所需缓存。字节变化不推进 `region_version`；runtime 在实际翻译块入口比较当前代码与该块的译码字节，按[代码一致性](translation.md#代码一致性)契约处理。具体缓存同步见 [emu](runtime.md#执行入口与宿主续行)。

### 执行缓存

region 只发布拓扑与权限版本，字节变化由 [runtime 代码一致性](translation.md#代码一致性)处理；FlushInstructionCache 不需要 HOOK。改权成功时，后端按真实范围更新 X 和块边界；普通返回不推进 `region_version`。

### 登记范围推进

`memory_track_code` 在 Protect 成功后执行；请求范围允许混有已登记块与未登记页。

```c
/* memory.h；本线程、无后端锁、非 VEH。系统查询与撤 X 在锁外完成，
 * 实际失败沿原有致命边界处理；不转移资源所有权。 */
bool memory_track_code(gaddr_t p, uint64_t n);
```

Protect 原请求完整成功后，memory_commit_protection 先对完整结果范围调用一次 region_protect，统一提交既有块的 current_x，再按块和缺口执行各自的撤 X 与登记。region_protect 保留 allocation_x / host_x 且不填缺口；逐段处理不重复发布相同请求的既有块。R/W 改变仍通过本次版本推进使 TLB 同步，不能仅以 X 未变省略发布。

分配 HOOK 的仅提交路径同样先对完整实际范围调用一次 region_protect，只更新既有块的 current_x；随后遍历跳过既有块，仅对缺口调用 region_add。含 MEM_RESERVE 的新保留范围仍直接 region_add，现有块的 allocation_x / host_x 不由仅提交路径覆盖。撤 X、CFG 与原调用失败边界见 [分配](../handlers.md#分配)。

返回值只表示本次是否真实执行撤 X。仅登记保留宿主 X 的映像页、跳过已登记块或没有可执行缺口时返回 false；Protect 完成点合并该实际结果决定撤 X 诊断。页面分类、保护策略与 region 发布不由该返回值改变。

```mermaid
flowchart TD
    input[请求范围按系统页覆盖] --> query[锁外查询当前页原生区段<br/>本轮末尾取区段末尾与请求末尾的较小值]
    query --> lookup{当前页已登记？}
    lookup -->|是| keep[保留 current_x、allocation_x、host_x<br/>推进至块末尾或本轮末尾]
    lookup -->|否| gap[逐页定位连续缺口末尾<br/>不越过下一个已登记页或本轮末尾]
    gap --> executable{该原生区段已提交且带 X？}
    executable -->|是| image{MEM_IMAGE？}
    image -->|是| host[登记 current_x / allocation_x / host_x 为 true<br/>保留宿主 X]
    image -->|否| nx[锁外撤 X<br/>登记 current_x / allocation_x 为 true、host_x 为 false]
    executable -->|否| skip[不登记该缺口]
    host --> advance[推进至缺口末尾]
    nx --> advance
    skip --> advance
    keep --> more{到达本轮末尾？}
    advance --> more
    more -->|否| lookup
    more -->|是，仍有请求页| query
    more -->|请求完成| done[返回调用方]
```

[VirtualQuery 的区段规则](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualquery)按连续页的系统状态、同次初始分配及访问保护分组，不采用后端 region 边界。因此，原生区段首地址的登记结果不能代表整个区段。系统查询与撤 X 均在项目锁外执行，实际失败沿既有致命路径处理。`region_lookup` 仍按值返回；调用方不会跨查询、撤 X 或拓扑发布持有表借用。

### 映像构造准备

loader 构造映像使用以下一次性准备接口；不用于普通 API 的事务或回滚。memory 拥有记录布局，loader 仅在本次构造持有其所有权。准备按 Windows 实际区段记录范围及原保护、撤 X，但不修改 region。publish 从原保护取得 X，发布全部记录并消费存储；discard 先恢复本次撤 X 前的保护（恢复 X 带 NO_UPDATE 保留 CFG），再释放记录，不恢复字节。loader 在释放依赖后 discard，最后 FreeLibrary 自己取得的映像引用；外部引用的生命周期继续由 Windows 决定。

```c
typedef struct memory_mapping memory_mapping_t;
/* 本线程、无项目锁、非 VEH；系统查询/撤 X 实际失败沿 common 致命边界。 */
memory_mapping_t *memory_mapping_prepare(gaddr_t base, uint64_t size);
void memory_mapping_publish(memory_mapping_t *mapping); /* 消费所有权 */
void memory_mapping_discard(memory_mapping_t *mapping); /* 消费所有权 */
```

## 接管内存接口

本节记录 WinUc 所使用的底层真实地址适配及当前实现行为。脚本通过 WinUc 的内存方法访问同一进程地址空间，公开方法见 [Python 接口](../python.md#内存寄存器与-cpu-context)；接口设计遵守[项目定位](architecture.md#项目定位)，不由与普通 Uc 的差异推导额外能力要求。

[接管实例](runtime.md#c-控制接口)通过原 Unicorn 接口管理内存，直接作用于真实进程内存，并按请求中的 `UC_PROT_EXEC` 确定 X 权限。脚本经原接口映射或标为可执行的内存即为样本代码，与样本经 HOOK 分配、改权的内存采用同一套登记与去 X 规则。调用方按接口约定传入地址、长度和权限，后端不重复执行 Unicorn 的参数预检；实际分配和改权结果由 Windows 决定。

WinUc 直接使用真实 Windows 地址，不建立独立的 Unicorn 地址映射；`uc_mem_map_ptr`、`uc_mmio_map` 返回 `UC_ERR_ARG`（见 [Python 接口范围](../python.md#接口范围)）。普通实例上的这两个接口保持原语义。调用发生在调用方线程的 HOST 域，可位于用户 hook 内；调用时无项目锁，且不在 VEH 中。region 更新推进全局 `region_version`，各 Uc 在继续执行前按[执行缓存](#执行缓存)同步。

| 接口 | 实际操作 | region | 结果 |
|---|---|---|---|
| `uc_mem_map(addr, size, perms)` | 对新范围按系统分配粒度保留地址，只提交请求页；位于同实例已有保留范围内时直接提交。按原权限提交，仅实际 X 请求成功后撤 X | 成功段登记为 guest，`current_x` 与 `allocation_x` 取 `perms & UC_PROT_EXEC` | 分配失败返回 `UC_ERR_MAP`；已完成段保留；撤 X 失败走内部致命路径 |
| `uc_mem_protect(addr, size, perms)` | 按原请求执行真实 Protect。成功后，与原生 handler 共用 NX／region 处理流程，按既有块、`host_x` 与缺口逐段处理，覆盖完整请求范围 | 更新既有块 current_x，并登记结果带 X 的缺口 | Protect 失败返回 `UC_ERR_ARG`，不提交 region；我方撤 X 失败走内部致命路径 |
| `uc_mem_unmap(addr, size)` | 按 Windows 当前查询区段与请求范围的交集逐段 `MEM_DECOMMIT`；地址保留到所属实例关闭，期间可由同实例重新提交 | 真实完成段 `region_remove` | 失败返回 `UC_ERR_ARG`，不回滚已完成段 |
| `uc_mem_regions` | 不改变 Windows 状态；逐块按 Windows 属性区段与 region 取交集 | R/W 取该段实际可访问性，X 取实际可访问性与 current_x 的交集；guard 和不可访问页与 uc_vmem_* 使用同一访问视图 | 返回分段后的样本视图，不用首页属性代表整块 |
| `uc_vmem_translate`（原接口） | 无地址翻译 | — | 输出等于输入地址 |

### 脚本读写与页面权限

`uc_mem_read` / `uc_mem_write` 按 Windows 当前连续区段读写本进程；这两个脚本接口不受 guest 页保护限制。需要时临时取得读写权限：只读或 COW 文件视图使用 `PAGE_WRITECOPY`，可共享写的视图保持共享写入。

复制外围的真实 `__finally` 恢复本次改权前的实际保护；恢复可执行保护时使用 `PAGE_TARGETS_NO_UPDATE` 保留 CFG 目标信息。普通 API 参数访问不使用该路径。

不发布字节通知或额外代码代次；TB 在执行入口消费实际译码字节与页面执行语义，见[代码一致性](translation.md#代码一致性)。实际未完成返回 `UC_ERR_READ_UNMAPPED` / `UC_ERR_WRITE_UNMAPPED`；已完成前缀保留；我方保护恢复失败进入已有致命边界；内部调用保护两个当前错误值。

`uc_vmem_read` / `uc_vmem_write` 同 `uc_mem_read` / `uc_mem_write`；调用方按约定传入零或单一 READ / WRITE / EXEC，`prot` 按样本视图逐页核对（X 取 region 当前 X，R/W 取 Windows 实际保护，guard 与 `PAGE_NOACCESS` 页不可读）。region 与错误结果同上述读写接口；实际页面权限不满足返回 `UC_ERR_READ_PROT` / `UC_ERR_WRITE_PROT` / `UC_ERR_FETCH_PROT`；不另设 `prot` 参数预检。

脚本读写每个区段直接复制，完整完成后才推进到下一段。读取失败返回错误，调用方不得消费该次读取的输出。脚本写入在每个区段完整复制并归还本次临时保护之后，对该区段调用原生 `NtFlushInstructionCache`，保留脚本修改代码后继续原生执行的能力；实际刷新失败返回 `UC_ERR_WRITE_UNMAPPED`，已写入字节保留。复制失败时不声称精确的部分完成量，不回滚实际写入；先前完整完成的区段继续保留。底层复制仅处理实际访存异常，权限转换及恢复由本接口负责。指令缓存刷新要求见[FlushInstructionCache](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-flushinstructioncache)；Unicorn 翻译缓存继续按[runtime 代码一致性](translation.md#代码一致性)消费实际字节。

### 脚本分配归属

memory 模块是脚本 reservation 记录的唯一持有者。记录包含实际 `base`、`size`、所属 `runtime_instance *owner` 及链表链接，只回答资源归属。Windows 仍持有提交、保护和内容，region 持有样本登记；后端不另存有效页 bitmap 或实例侧副本。`region_lock` 仅保护记录的查询、发布与移除，系统调用、私有堆分配释放及 region 更新均在锁外执行。

```c
struct runtime_instance;
/* 本线程、非 VEH、无后端锁；内部保护两个错误值。每段完成后更新 region。 */
uc_err memory_script_map(struct runtime_instance *owner, gaddr_t address,
                         uint64_t size, uint32_t perms);
/* loader 原始二进制装载：本线程、非 VEH、无后端锁。
 * *base 输入 Windows 分配地址请求，成功后输出实际基址；size 为请求字节数。
 * 按 perms 提交并完成 NX/region 登记；取得的 allocation 归 owner，memory_script_close 释放。
 * 实际 Windows 分配失败返回 UC_ERR_MAP；撤 X 等内部失败沿既有致命边界。 */
uc_err memory_script_allocate(struct runtime_instance *owner, gaddr_t *base,
                              uint64_t size, uint32_t perms);
uc_err memory_script_unmap(gaddr_t address, uint64_t size);
void memory_script_close(struct runtime_instance *owner);
/* 真实 MEM_RELEASE 成功后消费，撤销范围内的唯一归属记录。 */
void memory_script_released(gaddr_t base, uint64_t size);
/* Windows 改权成功后共用：按完整范围提交 NX／region，返回是否撤 X。 */
bool memory_commit_protection(gaddr_t base, uint64_t size, DWORD protection);
```

```mermaid
stateDiagram-v2
    [*] --> 保留: Uc.mem_map 取得真实 reservation，登记 owner
    保留 --> 已提交: 提交请求页，撤 X 并登记 region
    已提交 --> 保留: mem_unmap 撤提交并移除目标 region
    保留 --> 已提交: 同 owner 同址或邻页重新提交
    保留 --> [*]: owner 关闭，按实际 base 整块释放
    已提交 --> [*]: owner 关闭或样本真实 MEM_RELEASE 成功
```

memory_script_allocate 为 loader 的原始二进制提供同一套 reservation、NX 与 region 归属，不另建 loader allocation 列表。它把地址与长度直接交 Windows 保留并提交，按实际基址记录 owner 并将带 X 的页发布为 guest；实际地址请求失败不改用其它地址、不探测备用范围。loader 写入文件字节后仍由该唯一记录持有资源；构造中的后续 IO 失败或实例关闭均调用 memory_script_close 释放。`uc_mem_map` 的地址和权限契约见[接管内存接口](#接管内存接口)。

同一保留范围只属于一个实例，后端不建立跨 owner 的子分配协议；地址冲突由真实 Windows 分配结果处理。`mem_unmap` 后，该保留范围尚未释放，外部分配不能占用，同一 owner 可以重新提交。跨保留范围的脚本请求逐段完成，逐段消费实际结果，不增加事务或回滚。新取得且提交失败的 reservation 在失败出口释放；已经完成的提交段保留。

样本真实调用 `VirtualFree`／`VirtualFreeEx`／`NtFreeVirtualMemory` 并成功完成 `MEM_RELEASE` 时，后端同时撤销对应的脚本归属和 region，之后 owner 关闭不会重复释放。同类 `MEM_DECOMMIT` 不改变 reservation 归属。

实例关闭时，memory 直接释放记录中属于该实例的剩余保留范围，不以事前查询或静默跳过代替资源清理；实际释放失败沿后端内部失败边界处理。依据：[VirtualAlloc 的保留粒度与页提交](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)、[VirtualFree 的撤提交与整块释放](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree)。

## region 状态与发布

```mermaid
flowchart LR
    writer[region_lock 串行拓扑写者] --> topology[范围 / X：顺序复制并拆分当前表<br/>追加时合并相邻等价段]
    topology --> publish[原子发布到 region.c 私有原子根]
    publish --> cache[原子递增全局 region_version]
    cache --> retire[old 加入待回收链]
    retire --> zero{本次发布观察到读者归零？}
    zero -->|是| detach[锁内取出待回收链]
    zero -->|否| keep[保留链，供后续写调用回收]
    detach --> unlock[释放 region_lock]
    unlock --> reclaim[锁外释放取出的旧表]
    keep --> done[释放 region_lock 并返回]
    enter[读者原子加一] --> root[加载当前根并按值读取]
    root --> leave[完成读取后原子减一]
    leave -.-> zero
    decommit[实际 decommit] --> cacheonly[只原子递增全局 region_version]
```

拓扑更新按实际连续范围拆分块并补齐缺口；ADD / PROTECT 至多增加两个端点边界，REMOVE 至多增加一个，TRACK 至多填 N+1 个缺口。容量按这些算法上界在锁外分配，不按每个旧块独立切三段估计。锁内不访问 guest、不运行 Unicorn，也不调用可回调的 API。region 不建立第二份当前块表、页内容副本或写事务。

新表中的所有保留段、交集段和新增缺口都经同一追加动作写入。只有相邻段的 `current_x`、`allocation_x`、`host_x` 全部相同时才合并；缺口或任一 X 值不同都会保留边界。`region_snapshot` 返回合并后的当前块。

`region.c` 唯一定义发布根与原子活动读者计数。所有锁外表读取都按“原子加一 → 加载根 → 读取并复制 → 原子减一”的顺序借用，计数及根操作采用顺序一致原子序列。`region_read.c` 共源编译为两种 ABI 的 `region_lookup`，直接引用本模块的同一发布根和计数器；两种入口无论命中与否都会结束借用。`region_init` 在 VEH 登记前发布初表，不通过 runtime 配置传递根或计数器地址。

`region_update` 与 `region_snapshot` 在锁外读取当前块数、估计分配容量时，也遵守该协议，并在借用结束后才分配。snapshot 的实际复制仍在共享锁内完成。读者不会跨 Unicorn 执行、原生调用或等待持有表指针；VEH 不取项目锁、不等待，也不分配。

```c
/* region_int.h：两种 ABI 共享固定 64 位根地址、计数及回收链地址。 */
typedef uint64_t region_owner_word_t;
typedef struct region_table {
    region_owner_word_t count;
    region_owner_word_t retired_next;
    region_info_t blocks[];
} region_table_t;
/* 仅 region 模块内部可见；region.c 唯一定义，进程期有效，顺序一致原子访问。 */
extern _Atomic(region_owner_word_t) region_current_table;
extern _Atomic(region_owner_word_t) region_readers;
```

写调用把被替换的 old 表加入待回收链。如果本次发布观察到读者归零，写调用就取出整条链，在锁外释放，而不等待被分析暂停的读者。顺序一致原子序列保证：仍能加载 old 表的读者先登记；读者归零后，新读者只加载新根。VEH 读取不等待写者。

`region_lock` 与旧表回收由 region 管理；当前表根私有于 region，不复制每块的 X 或缓存版本。文件、section 的资源和映射寿命仍由 Windows 管理。只有解除映射成功后才提交实际范围变化，关闭这些句柄不会撤销仍存在的 region。

### 两种 ABI 的表访问

两种 ABI 的读者都按同一固定 64 位布局访问根、计数和表块，指针按实际 ABI 取回，不增加窄化校验。权威存储只在 HOST 编译版本定义，原生编译版本的 region_add / protect / remove / decommit / track 只将本次固定宽度实参同步交给相应 HOST 函数，执行真实表发布和回收；不把策略、锁或表复制到另一份实现。锁外返回的只有 region_info_t 值，表指针不越过本次借用。

region_read.c 跨 ABI 使用同一 region_lookup 接口与链接目标，不另存原生查找表。根地址、借用计数及表内 owner 地址与计数使用固定 64 位布局。根、读者计数、表、回收链、叶锁与版本均由同一 HOST 所有者持有，不因共源编译再定义状态。

### 分析暂停期间的元数据

真实线程可以在 region 读侧停住。region 的待回收链持有旧的不可变表；后续写调用观察到活动读者归零后才释放旧表，不等待暂停的读者。分析暂停前取得 `region_lock`，排除在途写者；真实 SuspendThread 完成后释放锁，分析端仍使用同一发布表。该锁只保护 region 元数据，不替代样本的 Windows 对象同步。

memory_add_mapped / memory_track_code 属于 memory.h：前者消费映射后的实际保护并撤 X，后者消费实际可执行缺口并按 MEM_IMAGE 决定 host_x。region 不查询 Windows、不调用 memory；memory 通过 region_track 保留已有块，仅发布新缺口。

