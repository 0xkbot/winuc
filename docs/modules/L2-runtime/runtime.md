# runtime：执行整体与功能链路

## 定位

runtime 将执行、线程环境、上下文切换、异常、真实内存、region、缓存、API 索引、调用记录及完整 API handler 组织为同一 Uc 的执行链。它依赖 common，向 loader 提供执行与状态访问能力；动态注册的 handler 属于本层，同一 API 的全部干预仍保持一个完整处理过程。模块外公共声明归 `runtime.h`，层内共享声明归 `runtime_int.h`；完整类型和接口在各自实现文档中定义。

执行主线为装载 → 执行 → 访存 → 原生交接 → 回调 → 异常 → 停止继续 → 关闭：loader 完成装载并准备执行输入；execute 运行当前 Uc；memory、region、cache 承担访存与范围发布；api、call、syscall 对承载 ABI 的目标准备 handler 和日志，WoW64 的 AMD64 接口及门直接沿原生路径执行；context 执行唯一的 HOST/GUEST 线程上下文切换；exception 投递故障并通知系统未处理异常；停止后保留现场供继续，关闭由 `runtime_close` 与 loader 承担。主线上的切换只有一个入口 `context_transfer`，HOST 与 GUEST 各自持有独立栈和线程环境（[线程上下文基础](../../architecture.md#线程上下文基础)）。

## 主线位置与协作图

```mermaid
flowchart TD
    LOAD["loader：image_pe_init / image_raw_init<br/>装载映像，准备实例与执行输入"] --> EXEC["execute：runtime_init / run / uc_emu_start<br/>uc_emu_start_internal → runtime_execute"]
    THREAD["thread：runtime_thread_open / runtime_thread_register<br/>唯一 Uc、身份索引、独立栈与 TLS 视图"] --> EXEC
    EXEC --> CPU["Unicorn：uc->vm_start 执行当前 Uc CPU"]
    CPU --> ACCESS["memory：uc_memory / runtime_access_result<br/>页面与访问语义"]
    ACCESS --> READ["region_read：按值取得执行归属；消费真实 Windows 页状态"]
    READ --> CPU
    CHANGES["loader / 内存 handler / 脚本：真实系统内存操作完成"] --> MEMORY["memory：region 归属、NX 与权限完成"]
    MEMORY --> REGION["region：发布实际范围变化"]
    MEMORY --> CACHE["完成点：runtime_cache_invalidate / runtime_cache_flush<br/>→ 所属 HOST runtime_cache_sync"]
    CACHE --> CPU
    CPU -->|进入原生目标| CALL["call_prepare → api_match<br/>查询导出函数项、参数日志与 call 待返回记录"]
    CPU -->|系统门退出| SYS["syscall_prepare：承载 ABI 查索引，WoW64 AMD64 直接执行<br/>call_log_syscall：参数日志与 syscall 待返回记录"]
    CALL --> CONTEXT["context_transfer：唯一线程上下文切换<br/>安装目标模式及独立环境"]
    SYS --> CONTEXT

    CONTEXT --> WIN["Windows：原 API 或已登记的同原型 handler"]
    WIN -->|受管 NX / callback| NX["context_veh → NX landing<br/>保存有效输入，由同一 context_transfer 恢复 HOST"]
    NX --> RESULT["context_state：导入现场；实际返回时 call_return / syscall_return 消费记录"]
    RESULT --> EXEC
    CPU -->|仿真故障未被 hook 消费| EX["exception：runtime_exception_convert 转换为系统记录"]
    EX --> CONTEXT
    WIN -->|系统未处理异常通知| NOTIFY["exception：runtime_unhandled_exception<br/>使用系统给出的故障现场"]
    NOTIFY --> BACK["context_transfer：直接恢复 HOST 续行及独立环境"]
    BACK --> ERROR["原 UC 执行结果：UC_ERR_EXCEPTION<br/>通知 Python，保留 pending 与在途 GUEST 帧"]
    EXEC -->|本次执行停止或完成| STOP["保留 TLS Uc、当前 CPU 与在途 GUEST 帧"]
    STOP -->|继续：emu_start| EXEC
    STOP -->|关闭：runtime_close| CLOSE["runtime_close：释放实例自有资源<br/>→ loader 整体关闭（init.md#整体关闭）"]
    ERROR --> STOP
    WINDOWS["Windows 新线程首次受管 NX"] --> ROOT["context_first_landing：VEH 外 runtime_thread_open<br/>取得唯一 Uc 并 runtime_thread_register"]
    ROOT --> EXEC
```

## 协作链

execute 维护本次 HOST 执行续行，thread 定位该真实线程唯一 Uc。HOST 与 GUEST 各自使用独立栈和环境；唯一上下文切换按目标实际现场恢复执行模式，不要求两端 ABI 相同。WoW64 HOST 保留原 x86 调用链，本端可经天堂之门进入 x64 模式且保持 HOST 归属；GUEST x64 交回原 HOST 续行时不经过 GUEST x86 中间续行。context_state 只做实际消费者需要的系统现场格式转换，context_veh 只接收所属契约明确的 NX 交接。

跨线程控制区分真实目标和其逻辑 CPU：Suspend handler 先调用原 Windows 入口，成功后采集目标真实 HOST CONTEXT，保存到线程身份记录，再安装 Uc 表示的 GUEST 现场及环境；Resume 从该记录恢复 HOST CONTEXT 及既有 HOST 环境，再调用原入口。暂停交接覆盖硬件调试组，非 CPU 环境复用既有 context 字段，不维护另一套挂起计数或调度。Windows 实际恢复后，目标继续 HOST 中的后端和 Unicorn 执行。Get/SetContext handler 读写目标唯一 Uc 的 GUEST 逻辑 CPU，Resume 保留这些修改；调用时机、同步及上下文使用由样本负责，见[线程职责](handler/thread.md#线程职责)。

Windows 维护真实系统 TLS 原表、模块索引、数据块初始化、扩容及回收。thread 只为主 EXE 建立每线程一次的固定样本寻址表，供仿真槽 0 和实际模块索引访问同一个系统样本块；context 不更换系统 TLS 根，Uc 关闭保留线程样本表，见 [TLS 契约](thread.md#静态-tls-寻址视图)。

访存由 uc_memory 接入，access 按真实页面和执行归属判断本次结果。memory 在 Windows 操作实际完成后更新 region 并发布缓存变更；region_read 为取指、NX 和查询提供读侧结果，cache 由所属 HOST 在执行边界消费。原子访问归 atomic，必要的 GUEST 辅助访问归 context_probe；两者沿同一环境与异常边界执行。

api 提供两种模式的函数项、签名及入口：普通函数按真实地址查询，直接系统调用按实际 ABI 和服务号查询；编号在实际 ntdll 登记时从真实入口解析，两类项复用原有结构。call 在进入真实调用前保存名称、实参值及返回边界，在实际返回现场按返回 PC 匹配后统一打印参数与结果；syscall 使用独立的日志记录，未覆盖服务保持原号执行原生门、不打印 syscall 日志，但保留门返回匹配。停止及系统未处理异常通知保留在途记录。两类 hook 分别消费函数 ABI 和门参数约定，再进入同一 handler 主体；Windows 负责真实调用、callback、异常分派与展开。exception 只补齐仿真故障投递和系统未处理通知所需的转换与交接。

停止、继续与关闭的边界：停止保留 TLS Uc、当前 CPU、GUEST 在途帧与 pending，继续从当前 PC 与栈经同一执行入口恢复；关闭由 execute 的 `runtime_close` 释放实例自有资源，loader 负责整体关闭编排（[执行入口与宿主续行](execute.md#执行入口与宿主续行)、[停止与继续](execute.md#停止与继续)、[实例关闭](execute.md#实例关闭)）。

| 协作链 | 权威数据与实际消费者 |
|---|---|
| time → 指令、共享页与同层 handler | 共用唯一时间基准及单调视图；时间与画像合成直接在同层协作，API 的参数、干预和原调用归完整 handler |
| execute → loader | 返回原 UC 结果并保留停止现场；映像初始化、RVA 和整体关闭仍由 loader 编排（[init](../L3-loader/init.md#整体关闭)） |

## 模块索引

| 文档 | 完整职责 |
|---|---|
| [execute](execute.md) | 执行交接、停止、继续与实例收尾 |
| [thread](thread.md) | 唯一 Uc、线程身份、独立栈和 TLS 视图 |
| [context](context/context.md) | 唯一上下文切换、配对非 TLS 环境、CPU/系统现场、NX 交接、GUEST 辅助访问与原生代码承载；原生代码承载见 [context_carrier](context/context_carrier.md) |
| [memory](memory/memory.md) | 分配归属、范围发布与读取、UC 访存、原子操作和缓存同步；范围发布见 [region](memory/region.md)，UC 访存见 [uc_memory](memory/uc_memory.md)，取指与访问结果见 [access](memory/access.md)，原子见 [atomic](memory/atomic.md)，缓存同步见 [cache](memory/cache.md) |
| [api](api/api.md) | 普通地址及系统调用号两种模式的函数项、模块装卸通知与签名图；普通日志见 [call](api/call.md)，服务入口编号解析、真实系统门及 syscall 日志见 [syscall](api/syscall.md) |
| [exception](exception.md) | 仿真故障转换、系统投递及未处理通知 |
| [time](time.md) | 统一时间视图和共享页 |

## 动态 API handler

各 API 的动态干预及完整处理过程见 [handler](handler/handler.md)。
