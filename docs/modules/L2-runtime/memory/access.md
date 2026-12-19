# access：取指归属与访问结果

本页是[内存](memory.md)中 `access.c` 的完整契约。

## 取指归属判定

```mermaid
flowchart TD
    fetch[仿真取指] --> hit{region 命中？}
    hit -->|是| executable{current_x 为真？}
    executable -->|是| exec[按页面语义读取当前页指令字节]
    executable -->|否| fault[报告 guest 取指 AV，ExceptionInformation 第 0 项为 8<br/>不登记、不执行该页，交既有环境切换后的系统入口投递]
    hit -->|否：普通模块| native[当前 Uc CPU 的 SP 落在哪一端栈范围：GUEST 栈 → context_transfer(true) 继续原 Windows 调用帧；<br/>HOST 栈（HOST 环境下的样本回调返回）→ 已在 HOST 环境，直接原生继续]
    exec --> cache[交原 UC 翻译与执行<br/>缓存失效由实际变更触发]
```

判定点在读取指令字节处。Unicorn 在执行前先检查 `until` / exits 并停止，取代码页阶段只填充 TLB，不读取指令字节，因此终点判断先于归属判定生效，见[执行主线](../../../architecture.md#执行主线)。真实返回与展开入口按普通原生目标执行；仿真 store 不触发登记，每次实际访问仍遵循[页面语义](#页面语义)。

非受管取指的续行属于当前栈所属的自然环境：SP 落在 GUEST 栈时经 `context_transfer(true, …)` 进入 GUEST 执行真实 Windows 目标；SP 落在 HOST 栈时说明是 HOST 环境下的 Windows 调用回调样本返回，当前已是 HOST，直接原生继续，不切换。栈边界取自 `context_thread_env_t` 保存的当前栈视图（[context](../context/context.md#切换完成边界)）；不另存来源端标记。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](../context/context.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

| 本次实际访问的故障 | 上报与处理 |
|---|---|
| guest 取指、读或写不可访问 | 由 [GUEST 探测](uc_memory.md#真实地址访存模型)取得实际访问结果；AV 字段及跨页故障地址见[访问违例](../exception.md#访问违例) |
| 样本一次性 `PAGE_GUARD` 违例 | Windows 先消费 guard，再按 guest 故障现场交接；见[一次性 PAGE_GUARD](../exception.md#一次性-page_guard) |
| 真实线程样本栈的 guard 边界 | GUEST 探测交 Windows 增长；失败按 guest 故障现场交接，见[栈增长与栈溢出](../exception.md#栈增长与栈溢出) |

内部查询或读取失败（包括页状态查询失败）属于后端缺陷，沿来源修复，不作为页面语义结果、不缓存为 guard/NOACCESS 结论，也不交探测兜底；真实的 guard、NOACCESS、未提交页仍按上表和[访问结果](#访问结果与故障声明)处理。

跨页、向量访问、部分完成与故障上报的具体语义见[异常交接的访问违例](../exception.md#访问违例)。这些是 guest 指令的实际执行结果，不能因为访问由辅助指令完成，就转为后端资源失败的致命路径。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。

## 访问结果与故障声明

```c
typedef enum runtime_access_result {
    RUNTIME_ACCESS_RETRY,  /* 本次实际访问正常完成；重新取得系统已变化的页状态。 */
    RUNTIME_ACCESS_NATIVE, /* 普通模块取指，进入真实原生调用。 */
    RUNTIME_ACCESS_FAULT,  /* 原 UC 判定的仿真故障；先交原 hook，未处理才形成系统记录。 */
} runtime_access_result_t;
/* Unicorn 访存接线在本承载线程 HOST 调用，无项目锁、非 VEH。
 * access 使用既有 UC_MEM_READ / UC_MEM_WRITE / UC_MEM_FETCH，不再复制访问分类。
 * uc 只借用；error 仅在 RUNTIME_ACCESS_FAULT 下交付原 UC 错误分类，
 * 由原 invalid-memory hook 消费，不表示直接向 Python 返回错误。
 * RETRY 只表示本次实际访问已经正常完成、可重新取得页面状态；不建立后端修复循环。
 * 不捕获 GUEST 实际异常作为 FAULT；真实异常由 Windows 原流程处理。 */
runtime_access_result_t runtime_access_result(uc_engine * __ptr64 uc, uint64_t address,
    uc_mem_type access, uc_err * __ptr64 error);
/* invalid-memory hook 未消费后，调用方用同一Uc同步后的样本PC、真实故障地址及原UC访问类别
 * 填写EXCEPTION_RECORD64，再由本入口写入 uc->win_exit（RUNTIME_EXIT_MEMORY_FAULT）并请求退出内层。
 * 跨页时故障地址取失败片段，不能用请求首址覆盖；ExceptionAddress取样本故障PC，
 * 不能取HOST helper或探测指令PC。系统记录由内层退出后的Windows投递消费。
 * uc/record 仅本次借用；记录随 win_exit 持有至 runtime_execute 消费，下一次事实覆盖。
 * 普通仿真 AV 使用首次机会投递；不为记录分配额外对象，不捕获原生辅助访问异常。 */
void runtime_memory_fault(uc_engine * __ptr64 uc, const EXCEPTION_RECORD64 * __ptr64 record);
```

结果由本次 UC 访问路径消费；实际辅助访问异常继续交 Windows。

### 访问分类的内部声明

```c
/* HOST访问分类调用；无资源转移，按既有UC语义选择错误类别。 */
static uc_err memory_error(uint64_t address, uc_mem_type access);
```

### UC hook 与系统记录的衔接

UC 的访问类别和错误分类保持既有类型。只有在原 invalid-memory hook 未处理后，集成调用点才依据本次实际故障生成系统 EXCEPTION_RECORD64；记录的完整系统布局由 SDK 定义，不另设项目异常记录或把 UC 错误塞入系统记录。

hook 要求重试时，重新消费其可能改写的 CPU、地址和页面状态；旧分类及系统记录不跨该次 hook 继续沿用。hook 停止执行时按原 UC 停止语义返回，不补做系统投递。不同结果由实际调用分支表达，不增加 fault 包、记录有效位或修复状态。
