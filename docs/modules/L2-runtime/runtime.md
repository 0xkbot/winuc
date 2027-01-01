# runtime：执行接口与模块协作

runtime 将 Unicorn 的逻辑 CPU、真实 Windows 调用和线程环境衔接在同一个 Uc 上。loader 提供装载结果与启动现场，runtime 交付实际执行结果。整条跨层路径见[架构执行主线](../../architecture.md#执行主线)。

## 源码声明归属

| 交接 | 接口声明 | 数据或结果的消费者 |
|---|---|---|
| 执行、内层退出、停止与继续 | `execute.h`、Unicorn 补丁的 `uc_priv.h` | [execute](execute.md) 消费 Uc 的退出输入，向 loader 或公开接口交付执行结果 |
| 线程初次接入与退出 | `thread.h` | [thread](thread.md) 建立线程记录、独立栈、固定样本 TLS 视图及唯一 Uc，供 execute、context 和线程 handler 使用 |
| 用户 hook 登记与转发 | `hook.h`、Unicorn 补丁的 `unicorn.h` | [进程级用户 hook](../L0-patches/unicorn/hook.md) 交付脚本登记结果，在线程接入时把当前登记安装到本地 Uc |
| 现场与环境交接 | `context/context.h`、`context/state.h`、`context/environment.h` | [context](context.md) 消费来源现场和目标输入，安装目标续行。HOST 接收实际 GUEST 交回现场 |
| 仿真访问、权限归属和内存变更 | `memory/` 下的 `memory.h`、`uc_memory.h`、`region.h`、`access.h`、`atomic.h`、`cache.h` | [memory](memory/memory.md) 向 Unicorn 交付访问结果与取指归属，变更事件由所属 Uc 的 HOST 执行边界消费 |
| 原生目标与返回观察 | `api/api.h`、`api/registration.h`、`api/signature.h`、`api/call.h` | [api](api.md) 向执行链交付原生入口，消费实际返回现场并把格式化文本交 common |
| 仿真故障与异常通知 | `exception.h` | [exception](exception.md) 向 GUEST 交付系统投递输入，execute 消费已经交回 HOST 的未处理通知 |
| 共用时间与硬件信息 | `time.h`、`handler/hardware/hardware.h` | [time](time.md) 和[硬件画像](handler/hardware/hardware.md)为实际指令、共享页与 handler 提供同源数据 |
| 真实 API 干预与 COM 方法入口 | [各 handler 所属声明](handler/handler.md#实现索引)、`handler/wbem/wbem.h`、`handler/wbem/wbem_int.h`、`handler/dxgi.h` | handler 在实际 ABI 调用帧中执行干预，WMI 与 DXGI 的方法索引供 API 绑定 |

### WoW64 源码与资源入口

PE32 的 WoW64 专用单元位于 `src/backend/runtime/wow64/`。PE32 固定入口与 AMD64 本机声明按 context、memory、exception、API、ntdll 绑定及基础资源的职责交付。硬件画像的 `hardware_topology.c` 和 `hardware_device.c` 按各自 SDK 布局编译，供两种 ABI 消费同一份画像。 [硬件画像](handler/hardware/hardware.md) · [AMD64 对象承载](../../guide.md#amd64-对象承载)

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
/* wow64/common.h，AMD64。本机对象经 x64 ntdll 取得及归还，释放原分配基址。 */
void *wow64_amd64_alloc(uint64_t size);
void wow64_amd64_free(void *allocation);
/* 当前 ABI 帧固定调用 PE32 私有堆。PE32 消费者也可按其既有堆接口归还。 */
void *wow64_call_x86_alloc(uint64_t size);
void wow64_call_x86_free(void *allocation);
/* wow64/ntdll.h。已绑定的 x64 ntdll 映像及直接导出借用至进程退出。 */
void *wow64_amd64_ntdll_export(const char *name);
const BYTE *wow64_amd64_ntdll_image(void);
/* AMD64 展开转发入口借用 x64 ntdll 的 __C_specific_handler。 */
extern void *wow64_amd64_c_specific_handler;
```
