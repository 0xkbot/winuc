# access：实际访存与取指交接

本页是[内存](memory.md)中 `access.c` 的完整契约。

## 取指归属判定

```mermaid
flowchart TD
    STOP{"until / exits 要求停止？"} -->|是| DONE["结束本次执行，不读取下一指令"]
    STOP -->|否| VIEW["HOST：runtime_memory_query<br/>Windows 连续区间、region 与改道边界"]
    VIEW --> FETCH{"本次取指去向"}
    FETCH -->|EMULATE| EXEC["按原宽度读取指令字节<br/>交原 UC 翻译与执行"]
    FETCH -->|WINDOWS| ACCESS["唯一 context_transfer 安装 GUEST<br/>实际访问及异常交 Windows"]
    FETCH -->|FAULT| HOOK["原 UC 取指权限 hook<br/>重试 / 停止 / 未消费后投递系统"]
    FETCH -->|NATIVE| NATIVE["恢复 GUEST 现场及环境<br/>沿真实目标或原 Windows 调用帧继续"]
```

取代码页阶段只填充 TLB，不读取指令字节；终点判断先于取指归属生效，见[执行主线](../../../architecture.md#执行主线)。真实返回与展开入口按普通原生目标执行，仿真 store 不触发登记。callback 接管和交接完成边界见 [context](../context.md#切换完成边界)。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](../context.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

```mermaid
flowchart TD
    SOURCE{"本次访问来源"} -->|UC 自身故障| HOOK["原 invalid-memory hook"]
    HOOK -->|处理并要求重试| RETRY["重新读取 CPU、地址与页面视图"]
    HOOK -->|请求停止| STOP["原 UC 停止，不投递"]
    HOOK -->|未处理| UCFAULT["runtime_memory_fault<br/>样本 PC + 实际故障片段地址<br/>退出内层并投递 Windows"]
    SOURCE -->|保护不允许 / NOACCESS / 未提交 / 保留 / guard| ACTUAL["唯一 context_transfer 安装 GUEST<br/>完成本次真实访问"]
    ACTUAL -->|正常完成| RESULT["交付实际读值或已完成写入<br/>不再次访问、不进入 invalid-memory hook"]
    ACTUAL -->|异常| WINDOWS["Windows 原分派<br/>消费一次性 guard、增长栈、搜索与展开"]
    UCFAULT --> WINDOWS
    WINDOWS -->|系统恢复| RESUME["沿系统选定现场继续<br/>实际访问完成后交付结果"]
    WINDOWS -->|标准未处理回调| NOTICE["同一切换返回 HOST，通知 Python"]
    WINDOWS -->|系统终止| END["原线程 / 进程终止"]
```

一次性 guard 与真实栈边界均由当次 GUEST 访问消费，具体语义见[PAGE_GUARD](../exception.md#一次性-page_guard)及[栈增长](../exception.md#栈增长与栈溢出)。

内部查询或读取失败（包括页状态查询失败）属于后端缺陷，沿来源修复，不作为页面语义结果、不缓存为 guard/NOACCESS 结论，也不转入辅助读写兜底；真实的 guard、NOACCESS、未提交页仍按上图和[区间消费](#区间消费与故障声明)处理。

跨页、向量访问、部分完成与故障上报的具体语义见[异常交接的访问违例](../exception.md#访问违例)。UC 明确产生的故障用样本指令现场投递；GUEST 实际访问保留 Windows 当场捕获的真实现场，不截获后改写为样本 PC。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。

## 区间消费与故障声明

区间查询类型及接口归 [uc_memory](uc_memory.md#区间访问视图)，本文件实现实际 GUEST 读写及交接。

```c
/* invalid-memory hook 未消费后，调用方用同一Uc同步后的样本PC、真实故障地址及原UC访问类别
 * 填写EXCEPTION_RECORD64，再由本入口写入 uc->win_exit（RUNTIME_EXIT_MEMORY_FAULT）并请求退出内层。
 * 跨页时故障地址取失败片段，不能用请求首址覆盖；ExceptionAddress取样本故障PC，
 * 不能取HOST helper或探测指令PC。系统记录由内层退出后的Windows投递消费。
 * uc/record 仅本次借用；记录随 win_exit 持有至 runtime_execute 消费，下一次事实覆盖。
 * 普通仿真 AV 使用首次机会投递；不为记录分配额外对象，不捕获 GUEST 原生异常。 */
void runtime_memory_fault(uc_engine * uc, const EXCEPTION_RECORD64 * record);
```

```c
/* memory.h：本线程 HOST、无项目锁、非 VEH；仅实际页面访问路径使用。
 * 经唯一 context_transfer 完成当次 GUEST 访问；正常返回交付实际结果，异常沿系统流程。 */
uint64_t runtime_access_read(uc_engine * uc, uint64_t address, unsigned size);
void runtime_access_write(uc_engine * uc, uint64_t address, unsigned size, uint64_t value);
/* memory.h 声明，access.c 实现，仅固定汇编调用点使用。actual 为当前真实地址；result 由仍存活的本次 HOST 帧持有；HOST 现场直接定位配对环境的唯一槽。
 * GUEST 按本构建 ABI 做一次 memcpy，系统成功后沿同一切换交回；不捕获、修补或重投递原生异常。 */
__declspec(noreturn) void runtime_access_guest(uintptr_t actual, unsigned size, bool write, uint64_t value,
    uint64_t * result);
/* HOST 保存续行及实际 ABI 参数；固定 GUEST 调用点在环境安装后建立真实调用帧。
 * 源 CPU 仍归同一 Uc，内部访问为实际 ABI 清除安装现场的 TF 和 DF，不修改 Uc 的原标志。 */
static uint64_t access_guest_call(uc_engine * uc, uint64_t address, unsigned size,
    bool write, uint64_t value);
```


### 同属性跨页访问

访存先消费本次 TLB 填充取得的连续区间；同一次访问跨页但处理语义一致时保留原地址和宽度。覆盖多个系统区间时，只有 rw、fetch、redirect 相同才继续合并本次范围；遇到不同语义才分段，分段不扩大实际触碰范围。MEM/READ_AFTER hook 保留原访问范围，内部片段沿 size_recur_mem 避免重复通知。代码成员和 watchpoint 仍按实际覆盖的页处理。

GUEST 实际访问正常完成后直接交付读写结果；后续访问及 hook 重试时重新取得当前区间，不复用跨回调的旧视图。取指完成实际读之后仍按当前 region 消费影子 X，必要时交原 UC hook；Windows 异常不转换为 UC 仿真故障。原子操作保持完整 CAS，不能拆成普通访存片段。

### GUEST 实际 ABI 调用点

```c
/* context.h 的内部汇编入口，context_x86/x64.asm 实现。仅 access_guest_call 安装后到达。
 * arguments 借用 HOST 当前帧的本构建 ABI 实参：AMD64 为五个本机字；
 * x86 为六个本机字（uint64_t value 按低、高两字交付）。
 * origin_pc 是同一 Uc 的原调用位置，入口在 GUEST 写入返回槽，再按真实 ABI 调用 runtime_access_guest。
 * x64 以 RBP 锚定实际动态对齐帧并提供 unwind 信息；x86 使用实际 cdecl 参数位置。
 * 此入口不切换环境、不选择目标，不建立通用调用包、队列或异常重投递协议。 */
__declspec(noreturn) void __fastcall context_access_call(
    const uintptr_t * arguments, uintptr_t origin_pc);
```

### UC hook 与系统记录的衔接

UC 访问类别和错误分类沿用既有类型，Windows 记录使用 SDK 的完整 `EXCEPTION_RECORD64`。生成与投递仅在图示的 UC hook 未处理分支发生；hook 重试重新生成本次事实，停止不补投递。

## WoW64 真实访问与 ABI

HOST 准备沿同一 Uc 读取实际模式所需的 PC/SP（x86 为 EIP/ESP，AMD64 为 RIP/RSP），直接将 SDK 输入写入线程环境唯一 GUEST 槽，不再构造通用 CPU 值副本。HOST 续行仍使用同一环境 HOST 槽及唯一 `context_transfer`。按本次实际模式填写 helper 地址和参数原型，原生 helper 在实际 GUEST 环境完成访存/CAS，再沿原上下文交接恢复 HOST。AMD64 源只编译实际 GUEST helper及同 ABI 原子主体，HOST 的 Unicorn 调用准备仍留在 PE32，原生端不调用 PE32 `uc_reg_read`。

PE32 HOST 的普通直接 CAS 使用具体 `wow64_atomic_cmpxchg` 边界连接原 AMD64 CAS 实现，保持完整地址、16字节操作数和 observed；该操作只承担实际 ABI 与寻址能力，不安装线程上下文。GUEST 的实际 CAS 仍通过既有 GUEST 环境及真实异常边界完成，不用 HOST 复制接口替代。
