# runtime：执行整体与功能链路

## 定位

runtime 将执行、线程环境、上下文切换、异常、真实内存、region、缓存、API 索引、调用记录及完整 API handler 组织为同一 Uc 的执行链。它依赖 common，向 loader 提供执行与状态访问能力；动态注册的 handler 属于本层，同一 API 的全部干预保持一个完整处理过程。各模块按实际协作范围交付声明，具体归属见下表；完整类型和接口在各自行为文档中连续定义。

异常转换与投递、NX 接管及未处理通知沿各后端的[异常处理范围](exception.md#异常处理范围)执行。PE32 按 GUEST 逻辑模式选择 x86 或 AMD64 投递，已配对线程的普通 AMD64 原生往返经 AMD64 NX 交回，未处理通知沿 PE32 的 x86 回调。PE32+ 使用本构建的 AMD64 链。

## 源码声明归属

这些头文件划分源码协作范围，完整类型和原型仍随下表对应功能文档维护。TLS 组合布局引用所属模块的真实类型，字段顺序、对象布局及资源期限沿既有契约。

| 源码声明位置 | 所属功能与消费者 |
|---|---|
| `runtime.h` | 统一交付 [execute](execute.md) 的执行与 Unicorn 集成声明、[thread](thread.md) 的真实线程记录、唯一 TLS 组合布局及跨模块执行协作声明 |
| `context/context.h` | [context](context.md) 的 CPU 格式、环境、切换与原生调用点声明 |
| `memory/memory.h` | [memory](memory/memory.md) 的内存与 region 接口；[cache](memory/cache.md) 的登记布局及 HOST 消费接口、实际访存辅助调用 |
| `api/api.h` | [api](api.md) 的函数项、登记宏、查询及通用格式化入口；签名图与 call 的服务号解析、实际 ABI、统一调用记录、准备和返回观察 |
| `handler/hardware/hardware.h` | [hardware](handler/hardware/hardware.md) 的唯一画像与跨入口数据生成接口；目录内部类型归 hardware_query.c |
| `handler/wbem/wbem.h` / `handler/wbem/wbem_int.h` | [wbem](handler/wbem/wbem.md) 的初始化、方法槽索引，以及 WMI 模块内共享的 schema、计划与对象协作 |
| `handler/dxgi.h` | [dxgi](handler/dxgi.md) 的初始化、方法槽索引与同原型 GetDesc 接口 |

region 的表根、读者计数和叶锁由 region.c 文件私有持有；时间基准由 time.c 文件私有持有。

### WoW64 源码与资源入口

PE32 的 WoW64 专用单元位于 `src/backend/runtime/wow64/`。`runtime.h` 交付 PE32 固定入口，`native.h` 交付 AMD64 单元按本机 ABI 调用的声明。硬件画像的 `hardware_topology.c` 和 `hardware_device.c` 按各自 SDK 布局编译，供两种 ABI 消费同一份画像。 [硬件画像](handler/hardware/hardware.md) · [AMD64 对象承载](../../guide.md#amd64-对象承载)

| `wow64/` 文件 | 所属主题 |
|---|---|
| `ntdll.c` | 已加载 x64 ntdll 的绑定、原生诊断入口、展开表及 [AMD64 初始化](../L3-loader/init.md#初始化顺序) |
| `context/context.c`、`context/context_veh.c` | [AMD64 SDK 现场、TEB64、NX 认领与落点](context.md#nx-交接) |
| `context/context_x86.asm`、`context/context_x64.asm` | [双向 ABI 汇编入口](context.md#双向-abi-交接代码)、上下文落点及原生投递帧 |
| `exception.h`、`exception.c` | [AMD64 异常记录及投递](exception.md#仿真指令故障向-windows-投递) |
| `api/api.h`、`api/api.c` | [AMD64 NT 观察](api.md#pe32-的-amd64-nt-观察)、地址与服务号索引、签名和日志、原生 syscall 入口 |
| `handler/memory_hook.c`、`handler/thread.c` | [内存 NT 干预](handler/memory_hook.md)及[线程 NT 控制](handler/thread.md#pe32-的-amd64-nt-入口) |
| `handler/` 下的 `process.c`、`registry.c`、`system.c`、`time.c`、`device.c`、`volume.c` | [对应策略的 AMD64 NT 入口](handler/api_exports.md#pe32-的-amd64-nt-登记) |
| `memory/memory.c` | [高地址查询、虚拟内存操作、实际复制及局部异常边界](memory/uc_memory.md#amd64-host-地址访问)，以及[直接原子操作](memory/atomic.md#原子值与比较交换声明) |
| `memory/region.h`、`memory/region.c` | [AMD64 高表、低表调用及发布回收](memory/region.md#双表元数据接口) |
| `common.c` | AMD64 自有分配、日志、格式化及[致命诊断](../L1-common/trace.md#致命终止) |

AMD64 原生对象用已绑定的 x64 ntdll 分配和释放。低表版本及交给 PE32 日志消费者的缓冲由 PE32 所有者取得和回收。原生 ntdll 的映像及其直接导出由系统装载器持有。 [表版本所有权](memory/region.md#wow64-产品的表归属) · [日志缓冲的归还](api.md#pe32-的-amd64-nt-观察)

```c
/* wow64/native.h，AMD64。本机对象经 x64 ntdll 取得及归还，释放原分配基址。 */
void *wow64_native_alloc(uint64_t size);
void wow64_native_free(void *allocation);
/* 当前 ABI 帧固定调用 PE32 私有堆。PE32 消费者也可按其既有堆接口归还。 */
void *wow64_x86_alloc(uint64_t size);
void wow64_x86_free(void *allocation);
/* 已绑定的 x64 ntdll 映像及直接导出借用至进程退出。 */
void *wow64_ntdll_export(const char *name);
const BYTE *wow64_ntdll_image(void);
/* AMD64 展开转发入口借用 x64 ntdll 的 __C_specific_handler。 */
extern void *wow64_c_specific_handler;
```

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
    CPU -->|进入原生目标| ADDRESS["call_prepare_native：按实际 ABI 和真实地址定位函数项"]
    CPU -->|系统调用指令| SERVICE["call_prepare_syscall：按实际 ABI 和服务号定位函数项"]
    ADDRESS --> CALL["同一调用准备与 handler<br/>共用 call_state_t / call_pending_t 日志记录"]
    SERVICE --> CALL
    CALL --> CONTEXT["context_switch：唯一线程上下文切换<br/>安装目标模式及独立环境"]

    CONTEXT --> WIN["GUEST：原 API / 原系统调用 / 同一实际 handler<br/>监控查询不阻止执行；已有 handler 保留既定干预"]
    WIN -->|Windows 实际续行进入受管代码，含返回 / callback| NX["context_veh → NX landing<br/>保存有效输入，由同一 context_switch 恢复 HOST"]
    NX --> RESULT["context_state：导入现场；实际返回时 call_return 消费统一调用记录"]
    RESULT --> EXEC
    CPU -->|仿真故障未被 hook 消费| EX["exception：runtime_exception_convert 转换为系统记录"]
    EX --> CONTEXT
    WIN -->|系统未处理异常通知| NOTIFY["exception：runtime_unhandled_exception<br/>使用系统给出的故障现场"]
    NOTIFY --> BACK["context_switch：直接恢复 HOST 续行及独立环境"]
    BACK --> ERROR["原 UC 执行结果：UC_ERR_EXCEPTION<br/>通知 Python，保留 pending 与在途 GUEST 帧"]
    EXEC -->|本次执行停止或完成| STOP["保留 TLS Uc、当前 CPU 与在途 GUEST 帧"]
    STOP -->|继续：emu_start| EXEC
    STOP -->|公开关闭| CLOSE["loader_close：恢复本实例主模块身份<br/>runtime_close 释放实例资源后由原 UC 销毁"]
    ERROR --> STOP
    WINDOWS["Windows 新线程首次受管 NX"] --> ROOT["context_first_landing：VEH 外 runtime_thread_open<br/>取得唯一 Uc 并 runtime_thread_register"]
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
