# runtime：执行整体与功能链路

## 定位

runtime 将执行、线程环境、上下文切换、异常、真实内存、region、缓存、API 索引、调用记录及完整 API handler 组织为同一 Uc 的执行链。它依赖 common，向 loader 提供执行与状态访问能力；动态注册的 handler 属于本层，同一 API 的全部干预保持一个完整处理过程。各模块按实际协作范围交付声明，具体归属见下表；完整类型和接口在各自行为文档中连续定义。

异常转换与投递、NX 接管及未处理通知只在各后端的[异常处理范围](exception.md#异常处理范围)内执行：WoW64 为 x86，不处理跨位数异常；原生 x64 后端为 AMD64。下图中的异常与 NX 路径均受此范围约束。

## 源码声明归属

这些头文件划分源码协作范围，完整类型和原型仍随下表对应功能文档维护。TLS 组合布局引用所属模块的真实类型，字段顺序、对象布局及资源期限沿既有契约。

| 源码声明位置 | 所属功能与消费者 |
|---|---|
| `runtime.h` | 统一交付 [execute](execute.md) 的执行与 Unicorn 集成声明、[thread](thread.md) 的真实线程记录、唯一 TLS 组合布局及跨模块执行协作声明 |
| `context/context.h` | [context](context.md) 的 SDK 系统格式、唯一环境引用、切换与原生调用点声明 |
| `memory/memory.h` | [memory](memory/memory.md) 的内存与 region 接口；[cache](memory/cache.md) 的登记布局及 HOST 消费接口、实际访存辅助调用 |
| `api/api.h` | [api](api.md) 的函数项、登记宏、查询及通用格式化入口；签名图与 call 的服务号解析、实际 ABI、统一调用记录、准备和返回观察 |
| `handler/hardware/hardware.h` | [hardware](handler/hardware/hardware.md) 的唯一画像与跨入口数据生成接口；目录内部类型归 hardware_query.c |
| `handler/wbem/wbem.h` / `handler/wbem/wbem_int.h` | [wbem](handler/wbem/wbem.md) 的初始化、方法槽索引，以及 WMI 模块内共享的 schema、计划与对象协作 |
| `handler/dxgi.h` | [dxgi](handler/dxgi.md) 的初始化、方法槽索引与同原型 GetDesc 接口 |

region 的表根、读者计数和叶锁由 region.c 文件私有持有；时间基准由 time.c 文件私有持有。

进程级资源沿 loader 原 `InitOnce` 初始化；公开构造在实际交接前按需取得线程环境及两槽。未接入线程首次认领受管 NX 后，在 SDK 来源借用期内调用同一 prepare 取得环境及系统存储，随即保存来源；身份配对、HOST 栈和唯一 Uc 在 VEH 外建立。DLL 装载通知不预分配环境，线程退出只清理实际配对的本线程资源，见 [thread 的初始化与线程存储](thread.md#进程初始化与线程存储)。


## 主线位置与协作图

```mermaid
flowchart TD
    LOAD["loader：image_pe_init / image_raw_init<br/>装载映像，准备实例与执行输入"] --> EXEC["execute：runtime_init / run / uc_emu_start<br/>uc_emu_start_internal → runtime_execute"]
    THREAD["thread：runtime_thread_open / runtime_thread_register<br/>唯一 Uc、身份索引、独立栈与 TLS 视图"] --> EXEC
    EXEC --> CPU["Unicorn：uc->vm_start 执行当前 Uc CPU"]
    CPU --> ACCESS["memory：uc_memory / runtime_memory_query<br/>页面与访问语义"]
    ACCESS --> READ["region：按值取得执行归属；消费真实 Windows 页状态"]
    READ --> CPU
    CHANGES["loader / 内存 handler / 脚本：真实系统内存操作完成"] --> MEMORY["memory：region 归属、NX 与权限完成"]
    MEMORY --> REGION["region：发布实际范围变化"]
    MEMORY --> CACHE["完成点：runtime_cache_invalidate / runtime_cache_flush<br/>→ 所属 HOST runtime_cache_sync"]
    CACHE --> CPU
    CPU -->|进入原生目标| ADDRESS["api_match：按真实地址定位函数项"]
    CPU -->|系统调用指令| SERVICE["api_match_syscall：按实际 ABI 和服务号定位函数项"]
    ADDRESS --> CALL["call_prepare：统一调用准备<br/>同一 handler、call_state_t / call_pending_t 日志记录"]
    SERVICE --> CALL
    CALL --> CONTEXT["context_transfer：唯一线程上下文切换<br/>安装目标模式及独立环境"]

    CONTEXT --> WIN["GUEST：原 API / 原系统调用 / 同一实际 handler<br/>监控查询不阻止执行；已有 handler 保留既定干预"]
    WIN -->|Windows 实际续行进入受管代码，含返回 / callback| NX["context_veh → NX landing<br/>保存有效输入，由同一 context_transfer 恢复 HOST"]
    NX --> RESULT["context_state：导入现场；实际返回时 call_return 消费统一调用记录"]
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
    WINDOWS["未接入线程首次认领受管 NX<br/>SDK 借用期内 prepare 并保存"] --> ROOT["context_first_landing：VEH 外 runtime_thread_open<br/>取得唯一 Uc 并 runtime_thread_register"]
    ROOT --> EXEC
```

## 协作链

主线的实际调用、域与返回见上图；模块接口及数据交付从下表进入所属主题。

| 协作边界 | 语义与完整契约 |
|---|---|
| 真实线程与逻辑 CPU | Get/SetContext 读写目标唯一 Uc 的 GUEST 逻辑 CPU；Suspend/Resume 操作真实线程，同步及生命周期由样本负责，见[线程职责](handler/thread.md#线程职责) |
| 系统 TLS 与样本寻址 | Windows 维护系统原表和模块块，固定样本表只服务仿真寻址，见[TLS 契约](thread.md#静态-tls-寻址视图) |
| 监控与执行 | 地址/服务号索引只选择观察和干预，未命中仍按原 ABI 执行；日志不参与栈恢复或完成判定，见[API](api.md#调用与返回控制流) |
| 实际访存与仿真故障 | 真实 guard、页保护及原子操作异常沿 Windows；UC 故障先交原 hook，再按[异常契约](exception.md#函数控制流交接图)投递 |
| 时间视图 | 指令、共享页及同层 handler 消费唯一时间基准，见[time](time.md#时间基准与单调视图) |
| 返回与关闭 | 停止、继续及实例资源回收见[execute](execute.md#停止与继续)；映像和整体关闭编排见[loader](../L3-loader/init.md#整体关闭) |

## 模块索引

| 文档 | 完整职责 |
|---|---|
| [execute](execute.md) | 执行交接、停止、继续与实例收尾 |
| [thread](thread.md) | 唯一 Uc、线程身份、独立栈和 TLS 视图 |
| [context](context.md) | 唯一上下文切换、配对非 TLS 环境、CPU/系统现场、NX 交接与原生代码承载 |
| [memory](memory/memory.md) | 分配归属、范围发布与读取、UC 访存、原子操作和缓存同步；范围发布见 [region](memory/region.md)，UC 访存见 [uc_memory](memory/uc_memory.md)，取指与实际访存见 [access](memory/access.md)，原子见 [atomic](memory/atomic.md)，缓存同步见 [cache](memory/cache.md) |
| [api](api.md) | 普通地址与系统调用号两种查找模式的函数项、模块装卸通知、服务号解析及签名图；实际调用 ABI、handler 关联、统一调用准备、日志记录及返回观察 |
| [exception](exception.md) | 仿真故障转换、系统投递及未处理通知 |
| [time](time.md) | 统一时间视图和共享页 |

## 动态 API handler

各 API 的动态干预及完整处理过程见 [handler](handler/handler.md)。
