# access.c：取指归属、访问分类与故障事实

对应目标实现：[src/backend/runtime/memory/access.c](../../../../src/backend/runtime/memory/access.c)。正常访问、原生目标与仿真故障按实际结果分别交原调用方消费；UC 错误只服务原 hook，系统记录只在 hook 未处理后形成。辅助访问见 [context_probe.c](../context/context_probe.md)。

## 类型与接口

### 访问分类与故障声明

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
 * 填写EXCEPTION_RECORD64，再由本入口提交记录并请求退出内层。
 * 跨页时故障地址取失败片段，不能用请求首址覆盖；ExceptionAddress取样本故障PC，
 * 不能取HOST helper或探测指令PC。系统记录由内层退出后的Windows投递消费。
 * uc/record 仅本次借用；原 Uc 故障槽持有投递所需记录，下一次事实覆盖。
 * 普通仿真 AV 使用首次机会投递；不为记录分配额外对象，不捕获原生辅助访问异常。 */
void runtime_memory_fault(uc_engine * __ptr64 uc, const EXCEPTION_RECORD64 * __ptr64 record);
```

## 声明、实现与消费者

公共声明归 runtime.h，层内共享声明归 runtime_int.h。

## 访存总览

| 主题 | 权威数据与执行规则 |
|---|---|
| 地址 | guest 地址即本进程真实地址，不建立引擎私有 RAM、无需地址翻译；原生 API 使用同一地址，实际可访问性由 Windows 决定 |
| 登记与权限 | region 持有 guest 归属和 X；Windows 持有提交、R/W、guard 及普通模块行为；脚本内存按 X 登记，见[接管内存接口](uc_memory.md#接管内存接口) |
| 受管取指 | region 命中且 current_x 为真则仿真；为假则投递取指 AV，`ExceptionInformation[0] = 8`，不执行该页 |
| 非受管取指 | 交 dispatch 进入原生域；不查模块、不新增登记，见[取指归属判定](#取指归属判定) |
| 仿真访存 | 普通页直通；KUSER_SHARED_DATA、本线程 TEB 环境字段改道；其余页经 GUEST 探测由 Windows 决定，见[真实地址访存模型](uc_memory.md#真实地址访存模型) |
| 原生访存 | 直接访问真实页 |

**静态 TLS：**HOST/GUEST 的 TLS/FLS 已隔离。受管主 EXE 的仿真 TEB 读取经 [runtime 静态 TLS 寻址视图](../thread.md#静态-tls-寻址视图)访问 GUEST 数据。

| 访问路径 | 数据来源 |
|---|---|
| HOST 内执行的 Unicorn、Python hook 与后端调用 | HOST TLS/FLS 环境；不因此限制 GUEST 内部普通数据操作 |
| GUEST 原生 API / loader | GUEST TLS/FLS 环境 |
| 仿真指令读取 GUEST 静态 TLS | Windows 实际模块索引和 GUEST 原表；与 GUEST 原生调用访问同一 GUEST 数据块 |
| 公开 mem_read / mem_write | 指定 VA 的真实进程内存，不经仿真 TEB 改道；读取真实 TEB 得到当前安装端的字段 |

两端隔离与 GUEST 内部的仿真/原生数据一致分别成立。

**共享页：**guest 仿真读取 KUSER_SHARED_DATA（`0x7FFE0000` 页）经改道调用 [time_shared_read](../time.md#时间视图公共声明)，按时间视图及画像字段返回，其余字节为真实页内容，见 [共享页与 TSC](../time.md#共享页与-tsc)；该页只读，仿真写入经探测得到 Windows 的 AV。

## 归属与登记

guest 指按下表装载、映射与改权明确登记的样本地址范围；其余内存统称为**普通模块**，采用原生执行。guest 没有当前 X 权限就不能执行。X 相关变化由对应同原型 HOOK 与 UC 接口发布；样本显式写 API 的请求和结果保留行为日志，但不据此推导执行归属。取指时只消费 region，不再查询其它归属来源。

这里的“普通模块”是执行归属类别，不表示该地址一定属于一个 PE 模块。X 表示执行权限；region 保存样本可见的 X，真实页的执行权限则可能已被后端撤掉，用来触发 NX 接管。

| 登记来源 | 时点 | 去 X |
|---|---|---|
| 样本映像 | [UC_CTL_WIN_INIT](../../L3-loader/image.md#装载) 在依赖前准备 NX，依赖与 TLS 登记成功后发布 region | 依赖初始化前撤 X，发布前不接管目标取指 |
| 样本分配或映射的内存 | 分配 HOOK 成功后；映射 HOOK 成功后经 [memory_add_mapped](../handler/memory_hook.md#映射)（SEC_IMAGE 与普通视图） | 是，按 [CFG 有效调用目标](../handler/memory_hook.md#cfg-有效调用目标) |
| 不在 region 内的本进程页被样本改为带 X | Protect HOOK 原调用成功后（[memory_track_code](memory.md#真实内存公共声明)） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |
| 脚本分配的内存 | `uc_mem_map`，或 `mem_map_ptr` / `mmio_map` 鸭子方法成功后，按实际基址登记（[接管内存接口](uc_memory.md#接管内存接口)） | 是，按请求的执行权限及 [CFG 有效调用目标](../handler/memory_hook.md#cfg-有效调用目标) |
| 不在 region 内的页被脚本经 `uc_mem_protect` 标为带 X | Protect 成功后（memory_track_code） | 映像页（`MEM_IMAGE`）否，保留宿主 X；其余页是 |

普通模块映像页在实际 Protect(X) 纳入 region 后保留宿主 X：仿真控制流进入这些页时由仿真器执行，原生代码调用时仍原生执行。后端不备份这些页的权限或内容。WriteProcessMemory / NtWriteVirtualMemory 的样本请求与真实结果保留行为日志，原参数交 Windows；写入本身不发布 region，完成量不由后端替换、读取或复制。既有 region 的代码修改由实际写入和权限变更发布缓存失效；其余映像或宿主 X 页保持普通执行归属，可通过 UC 改权或实际 Protect(X) 明确纳入。跨进程写入仍交 Windows，原调用返回后按 [memory 跨进程写入归档](../handler/memory_hook.md#跨进程写入归档) 保存满足条件的请求数据；Windows 内部写入仍由 Windows 处理。

下文所说的去 X、建立或维持 NX，都只用于我方执行接管干预。样本自身的 guard、不可访问保护及其异常仍沿 Windows 原请求和原处理路径执行，不因地址已受管而改写或修补。handler 按实际 API 结果更新 region；只有我方干预本身无法建立或收束时，才进入内部致命路径。

## 取指归属判定

```mermaid
flowchart TD
    fetch[仿真取指] --> hit{region 命中？}
    hit -->|是| executable{current_x 为真？}
    executable -->|是| exec[按页面语义读取当前页指令字节]
    executable -->|否| fault[报告 guest 取指 AV，ExceptionInformation 第 0 项为 8<br/>不登记、不执行该页，交既有环境切换后的系统入口投递]
    hit -->|否：普通模块| native[交 dispatch 按原目标进入原生域<br/>能否执行由 Windows 决定]
    exec --> cache[交原 UC 翻译与执行<br/>缓存失效由实际变更触发]
```

判定点在读取指令字节处（原 Unicorn 报告 `UC_ERR_FETCH_UNMAPPED` 的位置）。Unicorn 2.1.4 的 `translator_loop` 与 `disas_insn` 先以 `uc_addr_is_exit` 判断 `until` / exits，命中即停止，不读取指令字节；此前 `tb_gen_code` 取代码页只填 TLB（`accel/tcg/translator.c`、`target/i386/translate.c`、`accel/tcg/cputlb.c`）。因此终点先于归属判定生效。真实返回与展开入口按普通原生目标执行；仿真 store 不触发登记，每次实际访问仍遵循[页面语义](#页面语义)。

## 页面语义

Windows 的提交、R/W、guard 与 region 的影子 X 共同决定 guest 访问；原生执行 AV 是否被后端认领由[完整归属条件](../context/context_veh.md#nx-交接)决定。带 guard、未提交或仍有宿主 X 的页不满足该条件；不可访问页的仿真访问仍产生实际 guest 故障。后端不因 region 存在或 `current_x` 为 true 而修补样本保护。

| 本次实际访问的故障 | 上报与处理 |
|---|---|
| guest 取指、读或写不可访问，或所需页状态查询失败 | 由 [GUEST 探测](uc_memory.md#真实地址访存模型)取得实际访问结果；AV 字段及跨页故障地址见[访问违例](../exception.md#访问违例) |
| 样本一次性 `PAGE_GUARD` 违例 | Windows 先消费 guard，再按 guest 故障现场交接；见[一次性 PAGE_GUARD](../exception.md#一次性-page_guard) |
| 真实线程样本栈的 guard 边界 | GUEST 探测交 Windows 增长；失败按 guest 故障现场交接，见[栈增长与栈溢出](../exception.md#栈增长与栈溢出) |

跨页、向量访问、部分完成与故障上报的具体语义见[异常交接的访问违例](../exception.md#访问违例)。这些是 guest 指令的实际执行结果，不能因为访问由辅助指令完成，就转为后端资源失败的致命路径。

VirtualQuery(Ex)、NtQueryVirtualMemory 及其它样本内存 API 自身返回失败时保留其原结果；原调用产生的异常由 Windows 与样本处理，不转为上述 AV 或后端 fatal。我方建立或维持 NX 干预实际失败才沿内部致命路径终止。


## 访问结果与故障声明

完整声明见[访问分类与故障声明](#访问分类与故障声明)。结果由本次 UC 访问路径消费；实际辅助访问异常继续交 Windows。

### 访问分类的内部声明

```c
/* HOST访问分类调用；无资源转移，按既有UC语义选择错误类别。 */
static uc_err memory_error(uint64_t address, uc_mem_type access);
```

## UC hook 与系统记录的衔接

UC 的访问类别和错误分类保持既有类型。只有在原 invalid-memory hook 未处理后，集成调用点才依据本次实际故障生成系统 EXCEPTION_RECORD64；记录的完整系统布局由 SDK 定义，不另设项目异常记录或把 UC 错误塞入系统记录。


hook 要求重试时，重新消费其可能改写的 CPU、地址和页面状态；旧分类及系统记录不跨该次 hook 继续沿用。hook 停止执行时按原 UC 停止语义返回，不补做系统投递。不同结果由实际调用分支表达，不增加 fault 包、记录有效位或修复状态。
