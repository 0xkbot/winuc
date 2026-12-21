# access：取指归属与访问结果

本页是[内存](memory.md)中 `access.c` 的完整契约。

## 取指归属判定

```mermaid
flowchart TD
    fetch[仿真取指] --> hit{region 命中？}
    hit -->|是| executable{current_x 为真？}
    executable -->|是| exec[按页面语义读取当前页指令字节]
    executable -->|否| fault[报告 guest 取指 AV，ExceptionInformation 第 0 项为 8<br/>不登记、不执行该页，交既有环境切换后的系统入口投递]
    hit -->|否：普通模块| native[按当前 Uc CPU 准备原生续行<br/>context_transfer(thread, true, next) 恢复 GUEST 现场及环境<br/>继续真实目标或原 Windows 调用帧]
    exec --> cache[交原 UC 翻译与执行<br/>缓存失效由实际变更触发]
```

判定点在读取指令字节处。Unicorn 在执行前先检查 `until` / exits 并停止，取代码页阶段只填充 TLB，不读取指令字节，因此终点判断先于归属判定生效，见[执行主线](../../../architecture.md#执行主线)。真实返回与展开入口按普通原生目标执行；仿真 store 不触发登记，每次实际访问仍遵循[页面语义](#页面语义)。

非受管取指经 `context_transfer(thread, true, …)` 恢复 GUEST 的实际模式、CPU 现场、独立栈和线程环境，再执行真实 Windows 目标。样本 callback 由 NX 接管后使用同一 Uc 仿真，其原生调用和返回仍恢复 GUEST，沿原 Windows 调用帧继续；交接边界见 [context](../context.md#切换完成边界)。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](../context.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

| 本次实际访问的故障 | 上报与处理 |
|---|---|
| UC 自身判定的仿真故障，例如 region 影子 X 禁止取指 | 先交原 UC hook；未消费时按样本指令现场投递 Windows，见[访问违例](../exception.md#访问违例) |
| Windows 实际保护不允许读写、NOACCESS、未提交或保留 | 在 GUEST 完成本次真实访问，异常先沿 Windows 原分派；系统恢复后直接交付结果，最终未处理且进入标准未处理回调才转换为 UC 错误 |
| 样本一次性 `PAGE_GUARD` 违例 | 本次实际访问在 GUEST 完成；Windows 消费 guard、分派实际异常或增长栈，正常恢复后直接交付访问结果，不再生成 UC 故障；见[一次性 PAGE_GUARD](../exception.md#一次性-page_guard) |
| 真实线程样本栈的 guard 边界 | 本次真实 GUEST 访问由 Windows 增长，正常完成后消费实际读值或已完成写入，见[栈增长与栈溢出](../exception.md#栈增长与栈溢出) |

内部查询或读取失败（包括页状态查询失败）属于后端缺陷，沿来源修复，不作为页面语义结果、不缓存为 guard/NOACCESS 结论，也不转入辅助读写兜底；真实的 guard、NOACCESS、未提交页仍按上表和[访问结果](#访问结果与故障声明)处理。

跨页、向量访问、部分完成与故障上报的具体语义见[异常交接的访问违例](../exception.md#访问违例)。UC 明确产生的故障用样本指令现场投递；GUEST 实际访问保留 Windows 当场捕获的真实现场，不截获后改写为样本 PC。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。

## 访问结果与故障声明

```c
typedef enum runtime_access_result {
    RUNTIME_ACCESS_RETRY,  /* 当前页面视图允许访问，可重新取得 TLB。 */
    RUNTIME_ACCESS_WINDOWS, /* 真实页访问由本次 GUEST 读写交 Windows 完成，不进入 UC 无效访存 hook。 */
    RUNTIME_ACCESS_NATIVE, /* 普通模块取指，进入真实原生调用。 */
    RUNTIME_ACCESS_FAULT,  /* 原 UC 判定的仿真故障；先交原 hook，未处理才形成系统记录。 */
} runtime_access_result_t;
/* Unicorn 访存接线在本承载线程 HOST 调用，无项目锁、非 VEH。
 * access 使用既有 UC_MEM_READ / UC_MEM_WRITE / UC_MEM_FETCH，不再复制访问分类。
 * uc 只借用；error 仅在 RUNTIME_ACCESS_FAULT 下交付原 UC 错误分类，
 * 由原 invalid-memory hook 消费，不表示直接向 Python 返回错误。
 * WINDOWS 在形成 UC 错误分类前选择本次实际 GUEST 访问；系统正常完成即消费结果，不重复读写。
 * RETRY 表示页面视图已允许本次访问，可重新取得 TLB；不建立后端修复循环。
 * 不捕获 GUEST 实际异常作为 FAULT；真实异常由 Windows 原流程处理。 */
runtime_access_result_t runtime_access_result(uc_engine * uc, uint64_t address,
    uc_mem_type access, uc_err * error);
/* invalid-memory hook 未消费后，调用方用同一Uc同步后的样本PC、真实故障地址及原UC访问类别
 * 填写EXCEPTION_RECORD64，再由本入口写入 uc->win_exit（RUNTIME_EXIT_MEMORY_FAULT）并请求退出内层。
 * 跨页时故障地址取失败片段，不能用请求首址覆盖；ExceptionAddress取样本故障PC，
 * 不能取HOST helper或探测指令PC。系统记录由内层退出后的Windows投递消费。
 * uc/record 仅本次借用；记录随 win_exit 持有至 runtime_execute 消费，下一次事实覆盖。
 * 普通仿真 AV 使用首次机会投递；不为记录分配额外对象，不捕获 GUEST 原生异常。 */
void runtime_memory_fault(uc_engine * uc, const EXCEPTION_RECORD64 * record);
```

```c
/* memory.h 的架构集成接口；本线程 HOST、无项目锁、非 VEH，内层本次访存调用帧持有输入与结果。
 * 仅 WINDOWS 分支使用：保存当前 HOST 续行，沿唯一 context_transfer 在 GUEST 做本次真实访问。
 * 正常返回直接交付值或已完成写入，不返回 UC 故障、不中途补做另一遍访问；系统异常沿 Windows 原流程。
 * 借用限于本次真实调用期，不建立页面副本、探测请求、异常包或回切队列。 */
uint64_t runtime_access_read(uc_engine * uc, uint64_t address, unsigned size);
void runtime_access_write(uc_engine * uc, uint64_t address, unsigned size, uint64_t value);
/* memory_int.h 声明，access.c 实现，仅固定汇编调用点使用。actual 为当前真实地址；result 由仍存活的本次 HOST 帧持有；HOST 现场直接定位配对环境的唯一槽。
 * GUEST 按本构建 ABI 做一次 memcpy，系统成功后沿同一切换交回；不捕获、修补或重投递原生异常。 */
__declspec(noreturn) void runtime_access_guest(uintptr_t actual, unsigned size, bool write, uint64_t value,
    uint64_t * result);
/* HOST 保存续行及实际 ABI 参数；固定 GUEST 调用点在环境安装后建立真实调用帧。
 * 源 CPU 仍归同一 Uc，内部访问为实际 ABI 清除安装现场的 TF 和 DF，不修改 Uc 的原标志。 */
static uint64_t access_guest_call(uc_engine * uc, uint64_t address, unsigned size,
    bool write, uint64_t value);
```

结果由本次 UC 访问路径消费；GUEST 原生异常继续交 Windows。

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

UC 自身产生的访问类别和错误分类保持既有类型；Windows 原生访问不进入 invalid-memory hook。只有 UC 故障在原 invalid-memory hook 未处理后，集成调用点才依据本次实际故障生成系统 EXCEPTION_RECORD64；记录的完整系统布局由 SDK 定义，不另设项目异常记录或把 UC 错误塞入系统记录。

hook 要求重试时，重新消费其可能改写的 CPU、地址和页面状态；旧分类及系统记录不跨该次 hook 继续沿用。hook 停止执行时按原 UC 停止语义返回，不补做系统投递。不同结果由实际调用分支表达，不增加 fault 包、记录有效位或修复状态。
