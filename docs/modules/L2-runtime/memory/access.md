# access：实际访存与取指交接

本页是[内存](memory.md)中 `access.c` 的完整契约。

## 取指归属判定

```mermaid
flowchart TD
    STOP{"until / exits 要求停止？"} -->|是| DONE["结束本次执行，不读取下一指令"]
    STOP -->|否| VIEW["HOST：memory_access_query<br/>Windows 连续区间、region 与改道边界"]
    VIEW --> FETCH{"本次取指去向"}
    FETCH -->|EMULATE| EXEC["按原宽度读取指令字节<br/>交原 UC 翻译与执行"]
    FETCH -->|GUARD| ACCESS["唯一 context_switch 安装 GUEST<br/>实际访问及异常交 Windows"]
    FETCH -->|FAULT| HOOK["原 UC 取指权限 hook<br/>重试 / 停止 / 未消费后投递系统"]
    FETCH -->|NATIVE| NATIVE["恢复 GUEST 现场及环境<br/>沿真实目标或原 Windows 调用帧继续"]
```

取代码页阶段只填充 TLB，不读取指令字节；终点判断先于取指归属生效，见[执行主线](../../../architecture.md#执行主线)。真实返回与展开入口按普通原生目标执行，仿真 store 不触发登记。callback 接管和交接完成边界见 [context](../context.md#切换完成边界)。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](../context.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

```mermaid
flowchart TD
    SOURCE{"本次访问来源"} -->|UC 自身故障| HOOK["原 invalid-memory hook"]
    HOOK -->|处理并要求重试| RETRY["沿已有指令续行重新计算尚未提交的访问"]
    HOOK -->|请求停止| STOP["原 UC 停止，不投递"]
    HOOK -->|未处理| UCFAULT["win_memory_failure<br/>写入样本 PC 与实际故障片段地址<br/>退出后由 HOST 循环安排投递"]
    SOURCE -->|guard 或实际执行专用页的读| ACTUAL["按 GUEST CS 选择实际访存入口<br/>唯一 context_switch 安装 GUEST"]
    ACTUAL -->|正常完成| RESULT["交付实际读值或已完成写入<br/>不再次访问、不进入 invalid-memory hook"]
    ACTUAL -->|异常| WINDOWS["Windows 原分派<br/>消费一次性 guard、增长栈、搜索与展开"]
    UCFAULT --> WINDOWS
    WINDOWS -->|系统恢复| RESUME["沿系统选定现场继续<br/>实际访问完成后交付结果"]
    WINDOWS -->|标准未处理回调| NOTICE["同一切换返回 HOST，通知 Python"]
    WINDOWS -->|系统终止| END["原线程 / 进程终止"]
```

一次性 guard 与真实栈边界均由当次 GUEST 访问消费，具体语义见[PAGE_GUARD](../exception.md#一次性-page_guard)及[栈增长](../exception.md#栈增长与栈溢出)。

内部查询或读取失败（包括页状态查询失败）属于后端缺陷，沿来源修复，不作为页面语义结果、不缓存为 guard/NOACCESS 结论，也不转入辅助读写兜底；已知的拒绝访问及 guard 按上图和[区间消费](#区间消费与故障声明)处理。Windows 与固定 Wine 使用相同分流和入口。

跨页、向量访问、部分完成与故障上报的具体语义见[异常交接的访问违例](../exception.md#访问违例)。UC 明确产生的故障用样本指令现场投递；GUEST 实际访问保留 Windows 当场捕获的真实现场，不截获后改写为样本 PC。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。

## 区间消费与故障声明

区间查询类型及接口归 [uc_memory](uc_memory.md#区间访问视图)，本文件实现实际 GUEST 读写及交接。

invalid-memory hook 未消费后，Unicorn 补丁的 `win_memory_failure` 把系统记录直接写入 `uc->win_exit.memory_fault`，设置 `RUNTIME_EXIT_MEMORY_FAULT` 并退出内层。记录包含同步后的样本故障 PC、原 UC 访问类别和实际故障片段地址。外层 `runtime_execute` 消费该记录，按首次机会投递仿真访问违例。 [故障交接](../exception.md#函数控制流交接图)

```c
/* access.h：本线程 HOST、无项目锁、非 VEH；仅实际页面访问路径使用。
 * 经唯一 context_switch 完成当次 GUEST 访问；正常返回交付实际结果，异常沿系统流程。 */
uint64_t memory_access_guest_read(uc_engine * uc, gaddr_t address, unsigned size);
void memory_access_guest_write(uc_engine * uc, gaddr_t address, unsigned size, uint64_t value);
```
### 同属性跨页访问

访存先消费本次 TLB 填充取得的连续区间；处理语义一致的跨页访问保留原地址和宽度。覆盖多个系统区间时，只有 page、rw、fetch、redirect 相同才继续合并。标量数据读写按原操作数顺序解析各段，普通权限故障在提交标量结果之前交原 invalid-memory hook；到达 guard 时，按原起址和宽度执行一次 GUEST 实际读写，由 Windows 处理当次异常及恢复。其余合法区段按实际页面语义访问，改道字段按重叠范围处理。故障记录使用实际失败地址。区间边界不构成标量指令的提交边界。

外层访问按本次尝试的原地址和宽度发出 MEM 通知，内部读取片段沿用外层事件。invalid-memory hook 返回 `true` 时，以当前逻辑现场重新计算未完成的访问地址、写入值和页面视图。停止和显式改写 PC 按原执行边界优先处理。重试沿用本次执行预算和架构续行点，已提交结果沿各自的指令完成边界继续。READ_AFTER 通知对应实际完成的读取，通知后保留该次读值并完成指令结果。区间值只在本次调用中借用，hook 或 GUEST 往返后结束其有效期。代码成员和 watchpoint 仍按实际覆盖的页处理。

GUEST 实际访问正常完成后直接交付读写结果；后续访问及 hook 重试时重新取得当前区间，不复用跨回调的旧视图。取指完成实际读之后仍按当前 region 消费影子 X，必要时交原 UC hook；Windows 异常不转换为 UC 仿真故障。原子操作保持完整 CAS，不能拆成普通访存片段。

### GUEST 实际 ABI 调用点

HOST 按 GUEST 实际 CS、读写方向和正好覆盖的 1、2、4 或 8 字节宽度选择固定入口。入口以寄存器接收真实地址、本次 HOST 调用持有的标量地址和原 GUEST 指令 PC。在 GUEST 栈写入供展开使用的原 PC，保持非易失寄存器；访问指令处的 AMD64 叶帧展开到原 PC 和原 SP。x86 沿 GUEST 的系统异常链分派。实际读取或存储完成后，经本 ABI 的真实调用帧恢复原 HOST 续行，HOST 消费读值或已完成的写入。PE32 的 AMD64 GUEST 使用原 AMD64 CS，并经既有 AMD64 交回恢复原 x86 HOST 调用链。 [AMD64 原生往返](../context.md#已配对线程的-amd64-原生往返)

地址与标量在这次调用内有效。标量由原 HOST 帧持有，写入口读取该值，读入口填写实际读取字节；异常分派和恢复使用系统当场捕获的现场。Windows 与固定 Wine 共用入口和调用顺序。

### UC hook 与系统记录的衔接

UC 访问类别和错误分类沿用既有类型，Windows 记录使用 SDK 的完整 `EXCEPTION_RECORD64`。生成与投递仅在图示的 UC hook 未处理分支发生；hook 重试重新生成本次事实，停止不补投递。
