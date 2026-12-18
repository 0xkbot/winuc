# runtime：执行整体与功能链路

runtime 将执行、线程环境、上下文切换、异常、真实内存、region、缓存、API 索引、调用记录及完整 API handler 组织为同一 Uc 的执行链。它依赖 common，向 loader 提供执行与状态访问能力；动态注册的 handler 属于本层，同一 API 的全部干预仍保持一个完整处理过程。模块外公共声明归 `runtime.h`，层内共享声明归 `runtime_int.h`；完整类型和接口在各自实现文档中定义。

## 功能链路

```mermaid
flowchart TD
    INIT[loader：已有 Uc 与准备好的执行输入] --> EXEC[execute：准备并执行当前 Uc]
    THREAD[thread：唯一 Uc、身份索引、独立栈与 TLS 视图] --> EXEC
    EXEC --> CPU[Unicorn：执行当前 CPU]
    CPU --> ACCESS[uc_memory / access：页面与访问语义]
    ACCESS --> READ[region_read：按值取得执行归属；消费真实 Windows 页状态]
    READ --> CPU
    CHANGES[loader / 内存 handler / 脚本：真实系统内存操作完成] --> MEMORY[memory：归属、NX 与权限完成]
    MEMORY --> REGION[region：发布实际范围变化]
    REGION --> CACHE[cache：发布变更；所属 HOST 同步 TB/TLB]
    CACHE --> CPU
    CPU -->|进入原生目标| CALL[api / call：查询绑定、参数日志与 pending]
    CPU -->|系统门退出| SYS[syscall：准备真实门与续行]
    SYS --> CALL
    CALL --> ABI[确需改变 ABI 时：先在当前端内完成切换]
    ABI --> CONTEXT[context：相同 ABI 下的 HOST/GUEST 交接]
    CONTEXT --> WIN[Windows：原 API 或已登记的同原型 handler]
    WIN -->|受管 NX / callback| NX[context_veh：保存有效输入；必要时先在 GUEST 内切 ABI，再同 ABI 交回 HOST]
    NX --> RESULT[context_state：导入现场；实际返回时 call 消费记录]
    RESULT --> EXEC
    CPU -->|仿真故障未被 hook 消费| EX[exception：转换为系统记录]
    EX --> CONTEXT
    WIN -->|系统未处理异常通知| NOTIFY[exception：使用系统给出的故障现场]
    NOTIFY --> BACK[必要时先在 GUEST 内切 ABI；同 ABI 恢复 HOST 续行]
    BACK --> ERROR[原 UC 执行结果：UC_ERR_EXCEPTION]
```

execute 维护本次 HOST 执行续行，thread 定位该真实线程唯一 Uc。HOST 与 GUEST 各自使用独立栈和环境；WoW64 x86 ↔ x64 先在当前端内完成 ABI 切换，跨端交接只在相同 ABI 下执行。context_state 完成 CPU 与系统现场的必要格式转换，context_veh 只接收所属契约明确的 NX 交接。

访存由 uc_memory 接入，access 按真实页面和执行归属判断本次结果。memory 在 Windows 操作实际完成后更新 region 并发布缓存变更；region_read 为取指、NX 和查询提供读侧结果，cache 由所属 HOST 在执行边界消费。原子访问归 atomic，必要的 GUEST 辅助访问归 context_probe；两者沿同一环境与异常边界执行。

api 提供模块符号、签名及已登记入口。call 在进入真实调用前记录参数和 pending，在实际返回现场消费结果；停止及系统未处理异常通知保留在途记录。syscall 准备系统门并复用同一绑定与日志能力。没有 handler 时直接调用原目标或真实系统门；Windows 负责真实调用、callback、异常分派与展开。exception 只补齐仿真故障投递和系统未处理通知所需的转换与交接。

## 状态与结果的衔接

| 协作链 | 权威数据与实际消费者 |
|---|---|
| thread → execute → context | HOST 后端 TLS 定位唯一 Uc 和配对环境；执行及切换不另建实例或线程根 |
| memory → region → cache | 消费实际系统操作结果，发布执行范围与失效事件；所属 Uc 同步自己的缓存 |
| api → call / syscall → Windows → call | 借用已登记绑定及签名；真实调用帧表达原调用，pending 只服务调用日志 |
| CPU / NX → context_state → Uc | 按实际有效组转换并合入同一 CPU，不保留第二份长期现场 |
| time → 指令、共享页与同层 handler | 共用唯一时间基准及单调视图；时间与画像合成直接在同层协作，API 的参数、干预和原调用归完整 handler |
| execute → loader | 返回原 UC 结果并保留停止现场；映像初始化、RVA 和整体关闭仍由 loader 编排 |

## 实现索引

| 文档 | 内容 |
|---|---|
| [access.md](memory/access.md) | access.c：取指归属、访问分类与故障事实 |
| [api.md](api/api.md) | API 符号索引与同原型 HOOK 绑定 |
| [atomic.md](memory/atomic.md) | atomic.c：真实原子比较交换 |
| [cache.md](memory/cache.md) | cache.c：代码变更发布与所属HOST缓存同步 |
| [call.md](api/call.md) | 调用准备与 API 日志 |
| [context/context.md](context/context.md) | context/context.c：线程环境与现场机制 |
| [context/context_carrier.md](context/context_carrier.md) | context/context_carrier.c：线程环境与现场机制 |
| [context/context_state.md](context/context_state.md) | context/context_state.c：线程环境与现场机制 |
| [context/context_veh.md](context/context_veh.md) | context/context_veh.c：线程环境与现场机制 |
| [context/context_x64.md](context/context_x64.md) | context/context_x64.asm：线程环境与现场机制 |
| [context/context_x86.md](context/context_x86.md) | context/context_x86.asm：线程环境与现场机制 |
| [context_probe.md](context/context_probe.md) | context_probe.c：GUEST实际辅助访问 |
| [exception.md](exception.md) | exception.c：执行协作 |
| [execute.md](execute.md) | 执行交接、停止与线程资源 |
| [memory.md](memory/memory.md) | memory.c：真实分配、归属与权限完成 |
| [region.md](memory/region.md) | region.c：范围写入、发布与回收 |
| [region_read.md](memory/region_read.md) | region_read.c：受管范围的无锁读侧 |
| [syscall.md](api/syscall.md) | 系统调用门与服务号表 |
| [thread.md](thread.md) | thread.c：执行协作 |
| [time.md](time.md) | time.c：统一时间视图与共享页 |
| [uc_memory.md](memory/uc_memory.md) | uc_memory.c：UC内存入口与页面视图 |

## 动态 API handler

[handler](handler/handler.md) 总领 runtime 内的动态 API 处理，与 context、thread、memory、api、call 和 time 直接协作。handler 子目录仅表示层内源码和文档组织，不新增依赖层。它保留各 API 完整处理及具体实现文档；runtime 同名页负责串联执行与结果消费。
