# 线程上下文与现场交接

context 统一定义 HOST/GUEST 的唯一线程上下文切换、必要 CPU/系统现场转换、NX 交接及真实辅助访问。WoW64 HOST 保持 x86；跨端直接安装目标模式、独立栈和环境，不增加独立 ABI 转换层。本页维护 `context.c`、`context_state.c`、`context_veh.c` 和 `context_probe.c` 的完整契约；`context_carrier.c` 的内容在 [context_carrier](context_carrier.md) 中维护。

## 用途

| 目标实现 | 本模块内的职责 |
|---|---|
| context/context_state.c | Uc CPU、系统现场格式及平台初态 |
| context/context.c | 配对环境、真实 TLS 更新接线、HOST 续行与唯一 context_transfer |
| context/context_veh.c | 保存 NX 必要输入，VEH 外恢复 HOST |
| context/context_probe.c | GUEST 实际辅助访问及原生结果 |
| context/context_carrier.c | PE32 内 AMD64 代码与真实展开信息的承载 |

context 是跨端交接中现场与线程环境的承接处：跨端只经 `context_transfer` 这一个入口，CPU 现场、系统布局、TEB/TLS 保存值、HOST 续行、NX 输入与辅助访存指令都在本篇定义。当前真实线程已建立配对的 HOST/GUEST 后端环境（尚无配对时由[首次线程接入](../thread.md#首次线程接入与资源回收)在 VEH 外建立），系统布局与入口在 guest 执行前由 `context_init` 准备完成。

本页与 [execute](../execute.md#唯一环境切换契约) 的边界：execute 定义公开执行入口、宿主续行由哪个真实调用帧持有、停止继续与实例资源期限；context 定义切换顺序、现场存储与安装、完成边界及线程环境字段。上下文基础见[线程上下文基础](../../../architecture.md#线程上下文基础)；后端 TLS 定位见 [thread](../thread.md#后端-tls-定位)。

导航：[配对环境](#配对环境建立与回收) · [TLS 更新接线](#系统-tls-更新接线) · [线程上下文切换](#线程上下文切换) · [CPU 与平台声明](#cpu-与平台声明) · [NX 交接](#nx-交接) · [GUEST 辅助访问](#guest-辅助访问) · [WoW64 原生 AMD64 适配契约](context_carrier.md#wow64-原生-amd64-适配契约) · [状态、所有权与期限](#状态所有权与期限) · [失败边界](#失败边界)

### 子文档索引

| 子文档 | 源文件 | 内容 |
|---|---|---|
| 本页 | `context.c`、`context_state.c`、`context_veh.c`、`context_probe.c` | 转移入口声明、线程环境保存值、线程上下文切换、CPU 与系统现场、NX 交接、GUEST 辅助访问、状态与失败边界 |
| [context_carrier](context_carrier.md) | `context_carrier.c` | WoW64 原生 AMD64 适配、共源编译与 PE32 内代码承载 |

## 类型与接口

### 转移入口声明

```c
/* 当前真实线程；无项目锁，非 VEH。to_guest=true 进入 GUEST，false 进入 HOST。
 * HOST 续行来自实际 HOST 帧，只恢复其 ABI 非易失寄存器、PC/SP 和浮点控制；
 * WoW64 HOST 只需要 x86 续行，不采集或保存完整 x64 HOST 状态。
 * GUEST 安装现场从唯一 Uc 导出，包含实际需要的整数、段、x87/SSE/AVX 组；
 * NX 原输入在临时落点改写前保存，TF 随 GUEST 恢复，Dr0–Dr7 只留虚拟 CPU。
 * 两端栈、TLS、LastError/LastStatusValue 与实际 x86 SEH 链分别保存安装；
 * 不保存 PEB、激活上下文或 CRT errno 镜像，Windows 转换工作栈沿本端真实帧。
 * API pending 只关联日志，不参与切换；DLL 启动 CONTEXT 由本次 GUEST 启动帧持有。
 * next 是目标实际 ABI 的系统 CONTEXT，调用方持有，借用至安装消费完成。
 * 来源现场由其实际生产者保存，本函数只采集来源 TEB 字段、安装目标 TEB 字段及 next。
 * next 按目标线程上下文的真实系统布局消费，不按调用者当前 ABI 重解释。
 * 同一次安装恢复目标执行模式、独立栈和环境，不要求来源与目标 ABI 相同。
 * 按本页 TLS 同步规则取得系统 TLS 锁及 PEB 锁，采集来源、安装目标后逆序释放，随后安装 CPU；
 * 不持后端数据叶锁进入，不跨目标续行持系统锁；取得系统锁可能等待。
 * 不分配资源、不补齐模块、不访问 Uc，不解释业务参数，不调用业务函数。
 * 安装成功不沿本次 C 调用返回；安装实际返回时恢复来源环境，按 common 致命边界终止。 */
__declspec(noreturn) void context_transfer(bool to_guest, const struct _CONTEXT * __ptr64 next);
```

### 配对环境建立与回收

Windows 每个真实线程只有一套实际安装的系统环境。context 为 HOST/GUEST 保存独立 TLS；当前端以真实 TEB 为权威，隐藏端以 HOST 后端块中的保存字段为权威。系统可以替换当前向量，切出必须采集实际根，不能把之前保存的地址当作当前值。

静态 TLS 布局由样本 PE 固定：PE32 使用其 4 字节表项与对应 TEB 字段，PE64 使用其 8 字节表项。样本切入 AMD64 不新增一套静态 TLS，也不按当前 CS 选择另一张静态表。内部地址统一为 64 位，系统表项仍按固定外部布局读写；每个退休向量不保存位数标记。

建立时，`origin` 指定哪端采用 Windows 原环境；另一端按系统当前有效 TLS 登记及模板建立独立块，遵守该系统实际模板范围、清零、对齐和分配前缀，不克隆来源端已经运行的 TLS 数据。两端共用系统模块 index，不复制索引分配器。合成端动态 TLS 内联槽清零、扩展槽置空，由实际系统 API 按需分配扩展表。`origin` 只在本次建立调用中消费，不存为长期状态。

静态向量和模块块使用系统能够继续替换、释放的分配方式：Windows 使用实际 TLS 堆及其布局，Wine 使用对应进程堆布局；common 私有堆只取得后端元数据。动态更新在[真实系统更新点](#系统-tls-更新接线)补齐隐藏端，不在 `context_transfer` 中按 origin 扫描或延迟补建。

后端自有状态不使用 FLS；FLS 不纳入 HOST/GUEST 隔离，不保存、安装或改道系统 FLS 根，也不接管其回调和存储释放。FLS API 与生命周期沿 Windows 原流程执行，系统语义见 [Windows FLS 参考](../../../windows.md#动态-tls-与-fls-的系统存储)。

"是否已配对"只看 `common_host_tls_slot` 是否为 0（[common TLS 定位声明](../../L1-common/core.md#tls-定位声明)），不另设标志。

```c
/* context_env_open 的本次输入，不在配对状态中保存。 */
typedef enum context_env_origin {
    CONTEXT_ENV_ORIGIN_HOST,   /* Windows 原生环境属 HOST：初始化线程与公开构造线程 */
    CONTEXT_ENV_ORIGIN_GUEST,  /* Windows 原生环境属 GUEST：首个受管 NX 的真实线程 */
} context_env_origin_t;

/* runtime_int.h；唯一链头在 runtime_host_tls_t.context_tls_retired_vectors。
 * 隐藏端扩容后由更新接线加入；线程回收释放节点与对应旧向量。
 * 只拥有向量存储，不拥有其中仍由新表引用的模块数据块。
 * 节点来自 common 私有堆，allocation 按样本固定布局交对应系统 TLS 分配器释放。 */
typedef struct context_tls_retired_vector {
    _Alignas(8) struct context_tls_retired_vector * __ptr64 next;
    gaddr_t allocation; /* 旧向量的实际分配基址，不是调整后的 entries 地址 */
} context_tls_retired_vector_t;
/* context.c；当前真实线程、VEH 外、无项目锁；仅在 common_host_tls_slot 为 0 时调用。
 * 按 TLS 锁→PEB 锁同步建立；来源端采用原值，另一端按当前有效系统登记和模板初始化。
 * 动态槽清零、扩展槽置空；两端 common_host_tls_slot 均指向唯一 HOST 后端块。
 * 发布线程记录的 host_tls/teb 及配对关系；不取得另一份 Uc。
 * 实际分配失败释放本次取得的资源，沿 common 致命边界，不发布部分配对。 */
void context_env_open(context_env_origin_t origin);
/* context.c；本线程 DLL_THREAD_DETACH 调用（thread 的 runtime_thread_detach），VEH 外、无项目锁。
 * 调用前结束 Uc、日志、别名表及自有栈的实际消费者。
 * 按 TLS 锁→PEB 锁撤销配对及线程记录，释放隐藏端模块块、向量、动态扩展表和退休向量；
 * 不释放动态槽值指向的对象。清除定位借用，HOST 块属于隐藏端时最后释放。
 * 保持当前安装端不变，交 Windows 后续通知及唯一一次系统 TLS 释放；不恢复 origin。
 * 摘链记录所持身份句柄与后端元数据在系统锁、身份叶锁外释放。 */
void context_env_close(void);
```

| 触发 | 调用方 | origin |
|---|---|---|
| 后端初始化线程 | InitOnce 中 runtime 基础初始化（早于 `runtime_exception_init`） | `CONTEXT_ENV_ORIGIN_HOST` |
| 其它线程公开构造 | `runtime_init`（`common_host_tls_slot` 为 0 时） | `CONTEXT_ENV_ORIGIN_HOST` |
| 首次受管 NX | `context_first_landing` → `runtime_thread_open` | `CONTEXT_ENV_ORIGIN_GUEST` |
| 线程退出 | 后端镜像 DllMain 的 `DLL_THREAD_DETACH` → `runtime_thread_detach` 末尾 | 现状回收 |

```mermaid
flowchart TD
    OPEN["context_env_open(origin)"] --> LOCK["TLS 锁 → PEB 锁"]
    LOCK --> BUILD["保留来源端真实 TLS<br/>按有效系统登记建立另一端独立块"]
    BUILD --> PUBLISH["写双端定位槽及线程记录<br/>逆序释放系统锁"]
    CLOSE["DLL_THREAD_DETACH<br/>实际消费者已结束"] --> UNPAIR["TLS 锁 → PEB 锁<br/>撤销配对，清定位借用"]
    UNPAIR --> HIDDEN["释放隐藏端及后端退休向量<br/>不释放槽值所指对象"]
    HIDDEN --> SYSTEM["保留当前根，逆序释放锁<br/>Windows 继续通知及最终释放"]
```

### 系统 TLS 更新接线

本节定义目标系统接线，归 `context.c`；Windows 私有入口及缓冲布局须按实际平台绑定，不能把单个版本的 RVA 或缓冲声明当作通用接口。系统机制及版本依据见 [TLS 更新与回收](../../../windows.md#静态-tls-更新与回收边界)。接线必须覆盖 HOST 原生调用、GUEST 和系统加载工作线程；仅在 GUEST API 分发中增加 handler 不能承担这个范围。普通入口和直接 syscall 复用同一处理主体，原请求只执行一次，不复制策略。

| 动作 | 系统原流程 | context 补齐的动作 |
|---|---|---|
| 新模块、槽复用 | 更新各真实线程当时安装的槽，释放替换出的旧块 | 在同次更新的同步边界内替换已配对线程隐藏端同槽，按新模板初始化，释放隐藏端旧块 |
| 当前端扩容 | 替换真实 TEB 根，按系统原机制回收旧向量 | 扩容隐藏端；旧隐藏向量进入本线程退休链，只保留表存储 |
| 未配对线程 | 系统按原方式初始化和更新 | 不建立后端环境；首次配对再按当前有效登记建立另一端 |
| 卸载 | 沿系统原生命周期；旧槽可以保留到下一次复用 | 同样保留旧槽；下一次真实更新复用 index 时替换，不按基址、非空槽或世代推测 |
| 动态清槽 | `ThreadZeroTlsCell` 清理各真实 TEB 的对应槽 | 在同一清槽边界内清理所有配对线程保存的对应内联值或扩展表项，不释放值所指对象 |

Windows 静态更新在实际 `ProcessTlsInformation` 路径完成时补齐隐藏端；Wine 在已持 `loader_section` 的真实 TLS 分配和复用路径补齐。系统成功替换的当前块、当前旧向量继续由原调用方释放或延迟回收，后端不将它们加入自有退休链。每条已经生效的更新均须消费；整体调用返回失败不能抹去此前已经发生的部分更新，原返回结果保持不变。

模块装卸通知继续只负责 api 导出索引，不作为 TLS 更新的原子边界。初始化使用系统当前有效 TLS 登记，而非把表中所有非空旧槽当作仍存活模块；运行期不在每次切换扫描 api 表补齐 TLS，不增加模块世代或待补队列。

### TLS 同步与分配责任

静态向量和模块槽使用真实系统 TLS 锁，动态槽及扩展定位使用系统 PEB 锁。建立、切换和关闭固定按 TLS 锁→PEB 锁取得，逆序释放；Windows loader 接线借用原更新点已经持有的非递归 TLS 锁，不重复取得。动态清槽只使用 PEB 锁，不反向取得 TLS 锁。Wine 静态路径复用实际 `loader_section`，不另建替代 loader 锁。

线程记录的配对发布、移除及 `host_tls` 借用结束同时受上述系统锁保护；身份叶锁只用于节点和 Uc 槽的短暂操作，不跨映像读取、系统调用或现场恢复持有。原生静态更新持 TLS 锁、动态清槽持 PEB 锁期间，可借用既有记录访问配对存储；Uc 是否存活不改变配对期限。它们只取得自身动作需要的根、TEB 或槽，不运行 Uc。

```c
/* context.c 文件私有；context_init 按样本固定目标取得实际平台绑定，之后只读。
 * Windows 分别为实际 TLS 锁地址和 TLS heap 句柄；Wine 为 loader_section 与进程堆。
 * 仅借用系统资源，后端不创建或销毁它们；不按 GUEST 当前执行模式另存一套。 */
static gaddr_t context_tls_lock;
static gaddr_t context_tls_heap;
```

| 存储 | 分配、移交与最终释放 |
|---|---|
| 当前端被系统替换的模块块 | 交原系统路径按对应 TLS 分配器释放，后端不再持有回收责任 |
| 当前端被系统替换的旧向量 | 交系统既有延迟回收，不混入后端退休链 |
| 隐藏端被替换的模块块 | 后端按同一系统 TLS 分配器释放，不保留到 close 再释放一次 |
| 隐藏端被替换的旧向量 | 后端退休链保留至线程回收，只释放向量，不释放仍被当前隐藏表引用的模块块 |
| 线程退出时当前端的模块块和向量 | 保持真实根，交系统唯一一次线程 TLS 释放；不重复维护系统线程计数或延迟表 |
| 线程退出时隐藏端的模块块和向量 | 后端按当前隐藏表逐项释放，再释放向量；HOST 权威块最后释放 |
| 隐藏端动态扩展槽表 | 从实际系统进程堆取得，配对关闭时补充释放；不释放槽值指向对象 |
| 退休链节点 | common 私有堆取得，向量释放后归还 common；不能把节点或 common 块交系统 TLS heap |

进程退出沿系统通知和地址空间回收，不为释放齐全提前拆除仍有消费者的环境；强制终止不补造线程通知或析构。FLS 始终沿前述系统原流程，不进入本节分配和回收表。

### 线程环境保存值声明

#### 非 TLS 线程环境的直接保存值

以下是[线程环境字段](#线程环境字段)中有实际交接消费者的直接存储，归 `runtime_host_tls_t.context` 字段（定义见下）。下标 0 和 1 分别表示本端的 TEB32、TEB64 系统视图；原生 x64 仅消费下标 1，不形成两套内部结构。来源端切出时通过完整 64 位指针读取相应系统字段并保存，切入时按目标真实系统字段宽度安装。配对建立取得初值，状态跨公开停止保留，随线程环境结束；地址字段只借用系统对象，不转移资源所有权。

```c
/* context.c 中 runtime_host_tls_t.context 字段的类型（runtime_int.h 引用，runtime_host_tls_t 定义见 [thread 的后端线程 TLS 统一布局](../thread.md#后端线程-tls-统一布局)）；HOST 承载版本随唯一块定义。
 * 配对环境建立时取得各端初值；来源端切出时采集即时值，目标端切入时读取并安装。
 * context_transfer 消费；数据跨公开停止及 Uc 关闭保留，随本线程环境回收。
 * 根和扩展表同时定位所属端存储，回收责任见 TLS 同步与分配责任；槽内对象仅借用。
 * 字段采集/安装使用系统 TLS/PEB 同步，不持项目叶锁、不分配，不增加空值兜底或可读性预检。 */
typedef struct context_thread_env {
    /* StackBase/Limit 为系统当前边界，DeallocationStack 仅用于该端环境安装，
     * 自有 reservation 的释放地址仍由实际取得方唯一持有。 */
    gaddr_t host_stack_base[2], guest_stack_base[2];
    gaddr_t host_stack_limit[2], guest_stack_limit[2];
    gaddr_t host_deallocation_stack[2], guest_deallocation_stack[2];
    /* 实际系统字段是 ULONG；固定宽度保存其数值，不解释为地址。 */
    uint32_t host_guaranteed_stack[2], guest_guaranteed_stack[2];
    uint32_t host_last_error[2], guest_last_error[2];
    uint32_t host_last_status[2], guest_last_status[2];
    /* 仅真实 x86 SEH 链；不保存或改道 x64 ExceptionList。 */
    gaddr_t host_exception_list, guest_exception_list;
    /* 按样本 PE 固定布局保存一对根，不按当前执行模式增加另一套静态 TLS。
     * 当前端以真实 TEB 为准，切出采集实际值；隐藏端保存值由系统更新接线维护。
     * 仿真主 EXE 别名只借用 GUEST 数据，不安装为任一端系统原表。 */
    gaddr_t host_static_tls_vector;
    gaddr_t guest_static_tls_vector;
    /* 来源端切出逐槽采集实际值，目标端切入写回，不复制值所指对象或动态索引分配状态。 */
    uint64_t host_teb64_tls_slots[64];
    uint64_t guest_teb64_tls_slots[64];
    /* 切出采集本端当前扩展表定位，切入恢复；不复制槽内对象，配对关闭释放隐藏端表。 */
    gaddr_t host_teb64_tls_expansion_slots;
    gaddr_t guest_teb64_tls_expansion_slots;
#if UC_WIN_PE32_HOST
    /* PE32 承载（含内嵌 AMD64 单元）的 TEB32 视图；原生 x64 无此视图。 */
    uint64_t host_teb32_tls_slots[64];
    uint64_t guest_teb32_tls_slots[64];
    gaddr_t host_teb32_tls_expansion_slots;
    gaddr_t guest_teb32_tls_expansion_slots;
#endif
    /* HOST 续行地址槽；本次实际 HOST 帧完成续行捕获后写入，NX landing、实际交回及
     * 标准未处理回调读取；NULL 表示没有可恢复的 HOST 调用帧，只借用不取得所有权。 */
    const void * __ptr64 context_host_continuation;
    /* 单次 NX 输入槽；VEH 按来源有效组填值，HOST 导入同一 Uc 时消费，导入后结束。 */
    runtime_cpu_state_t context_nx_cpu;
    DWORD context_nx_flags;
    uint64_t context_nx_xstate;
} context_thread_env_t;
```

context_transfer 在来源端环境仍安装时采集真实值，再安装目标端保存值；静态 TLS 只有样本固定布局的一对根。原生系统更新在同一同步边界维护隐藏端，不能将 active 字段的旧快照当成真实 TEB。仿真 TEB 的 TLS 指针读取仍经线程 TLS 寻址视图的 `runtime_tls_view.root`（[thread](../thread.md#静态-tls-寻址视图)），不把系统根当作别名根。业务函数不逐次保存恢复 LastError 或 LastStatusValue。字段访问不分配、不运行样本，内部错误不包装为环境读取失败。

#### 系统 TLS 的保存与安装

HOST/GUEST 轮流在实际 TEB 字段中安装各自的环境。静态 TLS vector、动态 TLS 内联槽及扩展槽定位分别保存，不能以一个根地址替代。Microsoft 的 [TEB 声明](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)明确列出 `PVOID TlsSlots[64]` 与独立的 `TlsExpansionSlots`；[TlsSetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlssetvalue)写当前线程槽值，[TlsGetValue](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue)读取同一槽。因此轮换同一 TEB 内联字段时，两端各自的 64 个实际值都是必要环境数据，不是代码核对镜像，也不复制这些值指向的对象。

保存和安装沿同一次上下文交接执行：取得系统 TLS 锁及 PEB 锁，在来源端仍安装时采集即时字段，安装目标端对应字段，逆序释放系统锁，最后以目标系统 CONTEXT 安装目标端 SP/PC。锁内不补模块、不分配、不执行样本；不跨 CPU 续行持锁。从开始安装目标端 TEB 字段，到完成目标 CPU 现场安装之间，只执行释放上述系统锁及[现场恢复所需的指令和系统入口](../thread.md#线程自有-host-栈)，不运行普通业务函数。两端使用各自独立栈和 TLS；静态 TLS 的外部布局固定，模式差异不增加另一套表或保存层。字段定位和宽度按[Windows 布局依据](../../../windows.md#静态-tls-表与所有权)及[线程环境字段](#线程环境字段)处理；官方 TEB 页面不承诺结构跨版本稳定。

首次 NX 的输入来自当时实际安装的 GUEST 环境。在安装 HOST 前保留 GUEST 所需当前值，VEH 外建立配对环境后由最终 HOST 权威字段接手；不把 HOST 已安装后的字段反当作 GUEST 初值。HOST/GUEST 的定位由同一个 `common_host_tls_slot` 指向 HOST 后端块，不替代系统 TLS 保存值，也不将 HOST 系统 vector 安装到 GUEST。已有现场采集、首次接入及切换失败边界不因此新增协议。

## 线程上下文切换

按[线程上下文基础](../../../architecture.md#线程上下文基础)，ABI、异常环境、栈及 TLS 属于各自 HOST/GUEST 上下文。HOST 与 GUEST 是同一真实线程上两套独立线程上下文。后端只提供 context_transfer 这一套环境切换：保存来源端实际需要的现场及线程环境，安装目标端的独立栈、寄存器、线程环境和执行模式。两端不需要先处于相同 ABI；目标现场决定恢复后在哪里、按什么执行模式继续；两端可以具有不同执行模式，不能混用两端栈与环境。

WoW64 HOST 始终执行 x86 后端、Unicorn 和 Python。GUEST 可以处于 x86 或 x64；交回 HOST 时直接恢复原 x86 HOST 续行，不先切到 GUEST x86，不建立临时 HOST64 帧。样本自身的天堂之门指令由 Unicorn 按 CPU 语义执行，不成为后端独立的转换接口。

### 统一内部接口与外部调用边界

内部自有结构、地址与指针采用统一 64 位表示，32 位外部地址进入内部时直接扩展。普通读取直接使用完整指针和 memcpy，不为读取或资源归属转换位数、切换 HOST/GUEST。

| 边界 | 处理内容 |
|---|---|
| HOST 内部与系统调用 | 使用原承载 ABI 和当前代码版本；WoW64 为 x86 |
| GUEST API / handler | 按实际目标地址关联同 ABI handler 和签名，直接使用该版本的真实原型 |
| Windows、CRT、COM 参数 | 按真实外部布局转换字段；原 x86 导入地址不能作为 x64 入口执行 |
| HOST/GUEST 交接 | 在 context_transfer 内保存来源并恢复目标的实际模式、独立栈与环境 |
| 系统 CONTEXT / TEB | 按所属端实际布局处理必要字段，不把两种系统布局扩散为两套内部对象或独立 ABI 转换协议 |

统一内部指针不改变外部 SDK 原型的参数宽度。内部指针不经 uintptr_t 或外部 32 位指针截断；实际外部参数的扩展与传回只发生在该边界，不增加来源标记、窄化预检或指针副本。

### 切换完成边界

```mermaid
flowchart LR
    H["HOST x86：原调用续行与独立环境"] <-->|"context_transfer：一次保存来源并恢复目标"| G["GUEST：实际 x86/x64 现场与独立环境"]
    G --> CALL["按实际地址绑定执行目标或 handler"]
    CALL --> RET["真实调用帧正常返回或 Windows 异常流程"]
```

目标现场及线程环境安装完成、到达目标续行即完成切换。系统恢复所需的模式处理属于此次现场安装，不另暴露 to32/to64 跳转入口、远指针操作数包、业务目标、参数数组、返回槽或完成状态。函数调用帧、参数、对齐、shadow space 和返回值由恢复后的普通调用点处理，函数返回不自动切回另一端。

仿真中取指离开受管范围时，原生续行的目标端由当前 Uc CPU 的 SP 落在哪一端已保存的栈范围（`context_thread_env_t` 的 host/guest `stack_base`/`stack_limit`）决定：落在 GUEST 栈即 `context_transfer(true, …)` 继续原 Windows 调用帧；落在 HOST 栈说明调用方在 HOST 环境下调用样本回调，已在 HOST 环境，直接原生继续，不切换。不另存"callback 来源端"标记。

WoW64 HOST 只保存 x86 续行所需状态。GUEST 的逻辑 CPU 唯一归 Uc；原 Windows 现场只提供实际有效组，交接不另存完整 x64 CPU 镜像。不同系统 CONTEXT 能表达的字段不同，恢复入口必须使用真实布局；这一格式边界不扩大现场范围，也不构成第二套转换逻辑。系统状态的归属不增加后端保存范围：Windows 已持有的异常分派、展开及 WoW64 系统转换状态继续由原系统流程维护；具体保存值由真实交接消费者决定，不建立完整 TEB、异常或系统转换状态的后端镜像。

### 现场存储

| 调用状态 | HOST 续行 | GUEST 栈与 Uc |
|---|---|---|
| 本次调用在途 | 实际 HOST 帧持有续行 CONTEXT，TLS 只借用其地址；切回时恢复同一份现场 | GUEST 的在途调用留在其独立栈上，仿真仍使用同一 Uc CPU |
| 公开停止并返回 | 局部 HOST 现场失效，结束借用 | 保留实际在途帧与 CPU，不取消 callback 或发起展开 |
| 再次 emu_start | 捕获新的 HOST 续行，不引用已返回帧 | 从当前 PC、寄存器与栈继续，不恢复旧快照 |

#### 现场范围

现场保存与恢复范围由实际消费者和 ABI 要求决定，不因选用了某种数据结构或交接协议而扩大。HOST 续行按非易失寄存器、PC/SP 和浮点控制保存；基础捕获接口写入更多字段不扩大保存义务，不为普通 ABI 续行取得全量 AVX 镜像。GUEST 安装和异常现场只选择各自实际需要的支持组，不要求额外保存完整 x64 镜像；NX 输入按原 Windows CONTEXT 的有效组、ContextFlags 与 XSTATE mask 采集，恢复 HOST 后才合入 Uc。未处理异常通知只消费系统交付的有效组，不为通知补采无人使用的全量快照。系统 CONTEXT 能表达的字段差异留在实际安装边界，不等同于第二套转换逻辑。原系统指针只在本次调用借用期内使用，不在交接后保留。ABI 依据：[x64 调用约定](https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention)、[x86 参数传递约定](https://learn.microsoft.com/en-us/cpp/cpp/argument-passing-and-naming-conventions)。

### HOST 续行定位

本次实际 HOST 调用帧拥有续行 CONTEXT 的存储；context 模块只在 `runtime_host_tls_t.context` 保存其借用地址。该字段定义在 runtime_int.h 的 `context_thread_env_t`；GUEST 经 `common_thread_tls()` 与 `offsetof` 借用同一字段，不建立另一份现场或执行对象。

```c
/* runtime_host_tls_t.context.context_host_continuation，context.c 随唯一块取得，地址槽固定 64 位。
 * 本次实际 HOST 帧完成续行捕获后写入，NX landing、实际交回及标准未处理回调读取。
 * NULL 表示没有可恢复的 HOST 调用帧；不取得 CONTEXT 或栈所有权。
 * CONTEXT 按该 HOST 帧的真实 ABI 解释，不能按读取者当前 ABI 重解释。
 * HOST 捕获后在进入 GUEST 前写入，NX landing/实际交回/未处理回调读取；
 * 真实 callback 复用仍存活的续行，不形成续行链。
 * 公开执行返回前置 NULL，结束对该 HOST 局部帧的借用，保留 Uc、GUEST 在途帧和 pending。
 * 再次公开执行捕获新帧并写新地址；首次尚无 HOST 帧时为 NULL。
 * 当前真实线程，无项目锁；只读写借用地址。HOST 直接访问字段，GUEST/AMD64 经 offsetof 访问。 */
```

该槽只定位真实帧，不增加 active、valid、completed 或执行期 Uc 绑定。两端环境数据仍按所属字段和线程期限保存，不因续行结束而释放；context_transfer 的参数和实际安装失败边界继续由[转移入口声明](#转移入口声明)完整定义。

### 转移入口

切换接口选择目标端，保存来源端的即时环境，并安装目标端环境和调用方已准备的系统现场。来源端就是本真实线程上的另一端；两端环境存储由 TLS 直接定位，不再传递一层来源/目标环境包。系统 CONTEXT 中的 SP 用于恢复目标端独立栈，不表示业务函数的参数栈；函数参数、对齐和返回帧由恢复后的普通调用点处理。

初次进入、NX、实际返回、辅助访存及系统未处理通知共用 context_transfer。系统格式与恢复入口的差异留在实际安装边界；目标可以与来源执行模式不同，恢复目标模式和现场的过程见[线程上下文切换](#线程上下文切换)。

普通数据处理不建立 GUEST→HOST 同步服务帧。资源所有者与代码 ABI 只决定数据期限和实际布局；当前 handler 直接完成所需工作，见[数据访问与执行上下文](../../../architecture.md#数据访问与执行上下文)。

### 现场安装与续行原语

切换只接收目标端和调用方已准备的系统 CONTEXT，其中 PC 指定续行，SP 属于目标端自己的独立栈。两端环境值由 TLS 直接持有，GUEST 按[后端 TLS 定位](../thread.md#后端-tls-定位)借用同一份 HOST 后端元数据。来源现场由实际生产者提供；恢复后需要调用函数时，参数和函数调用帧由该处普通调用点准备，不由环境切换入口编排。接口及完整失败边界见 [转移入口声明](#转移入口声明)。

HOST 切出前在实际调用帧捕获续行；恢复时安装同一份现场，随后直接沿原函数流程继续。NX 使用 Windows 已捕获的现场，实际交接处在普通 C helper 覆盖寄存器前取得所需结果；不重复采集 landing，不再发布一层执行对象、端点对象或桥对象。

HOST 续行与 GUEST 现场的保存范围及 ABI 依据见[现场范围](#现场范围)。

系统 CONTEXT 按目标端的真实格式消费，实际恢复入口在同一次 context_transfer 内安装目标模式及 PC/SP，不以调用者当前 ABI 重解释目标记录，也不先运行独立 ABI 转换。Windows 的 WoW64 服务工作栈及返回根仍沿原系统流程，不伪造 TEB 或物理寄存器根，见[WoW64 系统边界](../../../windows.md#跨模式执行与-wow64)。恢复接口与系统布局约束依据见[实际恢复边界](../../../windows.md#恢复执行的实际边界)。

### CONTEXT 访问

WoW64 的初始 CPU 环境由当前真实线程提供：TEB32、TEB64、用户段选择子、段限长与访问属性进入一次性的 `runtime_x86_platform_t`，由 Unicorn 的首次 CPU 初始化消费。平台值不构成第二份执行现场。x86 承载程序中的原生身份采集入口只读取当前原生 TEB 与选择子，返回原调用帧；不调用样本，不改变系统模块。

Uc CPU 是公开寄存器、hook 修改、线程 Get/Set 及实际执行的唯一权威来源。Windows CONTEXT 用于实际安装、HOST 续行和线程 handler 的临时转换。NX 在原系统记录借用期内，将 HOST 实际需要的有效组读入[单次输入槽](#nx-输入的保存与移交)；HOST 恢复后按原有效组事实合入 Uc，导入结束即结束该次输入的有效期，不保存另一份长期 CPU 或原异常记录指针。线程 Set 在本次 handler 内将请求组写入目标 Uc，不保留已发布副本或待应用状态；完整时序见[线程控制](../handler/thread.md#控制流操作时序)。

```mermaid
flowchart LR
    cpu[当前 Uc CPU / 公开寄存器 / hook] --> export[导出到本次调用帧 GUEST CONTEXT]
    nx[Windows 本次 NX 原始 CONTEXT] --> replace[在借用期内按有效组取得输入，再依本章规则合并]
    replace --> cpu
    cpu --> local[Get/Set 调用栈临时 CONTEXT]
    set[线程 Set 的所选组] --> local
    local --> cpu
    export --> transfer[纯上下文切换 / 安装目标续行]
    transfer --> native[GUEST 本地 Windows 执行]
    fault[原始 fault CONTEXT 与异常记录参数] --> raise[GUEST 薄投递入口]
    transfer --> raise
    raise --> native
    capture[本次实际 HOST 帧捕获的 CONTEXT] --> restore[NX 落点经 context_transfer 恢复原 HOST 续行]
    restore --> continuation[恢复本次真实 HOST 调用续行]
```

#### GUEST 交回现场

来源现场由实际生产者提供：NX 保存有效组的完整槽声明、首次移交及有效期归 [NX 输入的保存与移交](#nx-输入的保存与移交)；其它实际交接位置在本次真实调用帧取得必要结果。不新增返回包装、隐藏组参数包或长期 CPU 镜像。

完整 CPU 定义的注释区分 Windows CONTEXT 提供的值与此前实际交接位置已取得的逻辑 guest 值。WoW64 转换过程临时使用的物理寄存器不是逻辑 guest 寄存器来源，不能用来填补 CONTEXT32 未表示的组。`runtime_cpu_state_t` 能表达完整受支持状态，不表示每个生产位置都应采集全部字段；本节不增加额外采集、参数包或来源状态。

```mermaid
flowchart LR
    N["Windows NX 已捕获 CONTEXT"] --> SAVE["原记录借用期内保存实际有效 CPU 组<br/>context_nx_cpu / flags / XSTATE mask"]
    SAVE --> SWITCH["context_transfer：GUEST → HOST<br/>恢复原 HOST 续行"]
    R["GUEST 实际交接位置<br/>取得必要寄存器与 FP/XSTATE"] --> SWITCH
    SWITCH --> CONVERT["HOST：按原有效组消费本次输入<br/>与同一 Uc 的已有 CPU 合并"]
    CONVERT --> U["HOST：合入本线程唯一 Uc<br/>沿真实调用分支继续"]
```

#### 转换与复制

CPU 与系统格式的转换规则在完整 CPU 类型的注释中定义。系统组复制使用 [CopyContext](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-copycontext)，不改变 Unicorn 的原有指令能力。

### 线程环境字段

CPU 寄存器现场直接使用系统 CONTEXT；TEB 描述线程状态，两者不是同一对象。字段分别见 Microsoft [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) 与 [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb)。不建立包裹 CONTEXT 的自有执行结构。系统 CONTEXT 没有提供的、且两端实际不同的 TEB 值（栈边界、LastError/LastStatusValue、x86 SEH 链、系统 TLS vector/槽定位），由本线程 TLS 的 HOST/GUEST 两端直接保存，完整声明见[非 TLS 线程环境的直接保存值](#非-tls-线程环境的直接保存值)与[系统 TLS 的保存与安装](#系统-tls-的保存与安装)。

```mermaid
flowchart LR
    H["HOST 环境"] --> HT["HOST 系统 TLS 数据块"]
    H --> HD["HOST 动态 TLS 槽"]
    G["GUEST 环境"] --> GT["GUEST 系统 TLS 数据块"]
    G --> GD["GUEST 动态 TLS 槽"]
    H <-->|context_transfer：安装目标端环境| G
```

TEB32/TEB64 是本端的系统视图；按实际字段宽度访问，不扩展为两套环境。HOST/GUEST 的系统 TLS 数据块、动态 TLS 已隔离；切换使用所属端状态，不把数据块作为 CPU 现场再复制。不建立激活上下文、系统 CPU area 或整个 TEB 镜像。平台字段偏移、guard 及系统恢复约束见 [memory 真实地址访存模型](../memory/uc_memory.md#真实地址访存模型)与 [exception 平台约束](../exception.md#平台约束)。

GUEST 仿真访问所用的状态、别名表准备及回收集中在[线程 TLS 寻址](../thread.md#静态-tls-寻址视图)，同属 runtime；该机制使用上层直接交付的主 EXE 索引地址。系统环境切换只保存和安装两端自己的系统 TLS 字段，不调用 loader，也不将仿真别名表当作系统原表。

#### 栈视图

| 来源 / 动作 | 栈视图要求 |
|---|---|
| 自有栈初始边界 | 来自实际分配结果；分配归取得方 |
| 栈增长 | Windows 处理；切出采集即时 StackLimit，切入安装，不用初始快照覆盖 |
| 脚本明确修改 guest 栈 | 按实际使用的栈更新对应端视图；不改写其它 ABI 的转换工作栈 |
| 现场安装 | SP 与目标端栈视图对应；保存边界不转移 reservation 所有权 |
| 禁止补救 | 不追加保证空间、不预探测、不跨端补栈；guard/SO 见 [exception](../exception.md#栈增长与栈溢出) |

### 执行帧与交接状态

HOST续行和GUEST安装现场的保存范围在context_transfer声明旁定义；实际CPU及系统记录仍由各自生产者提供。API与系统调用的待返回记录仅关联日志，不参与环境切换；DLL启动记录归实际GUEST调用帧。

### 函数级现场交接图

```mermaid
sequenceDiagram
    participant H as HOST 真实调用帧
    participant T as 本线程配对环境
    participant S as context_transfer
    participant G as GUEST 真实调用帧
    H->>H: 捕获本次 HOST CONTEXT；从 Uc 准备 GUEST 输入
    H->>S: 目标 GUEST，目标 CONTEXT
    S->>T: 保存 HOST 即时 TEB 字段，安装 GUEST 字段
    S->>G: 系统安装目标 CPU / SP / PC
    G->>G: 普通 Windows / handler / ABI 调用
    G->>G: Windows NX 或实际交接处取得来源现场
    G->>S: 目标 HOST，此前捕获的 HOST CONTEXT
    S->>T: 保存 GUEST 即时 TEB 字段，安装 HOST 字段
    S->>H: 系统恢复此前 HOST 续行
    H->>H: 捕获点之后直接继续，消费实际 CPU / 函数结果
```

图中每次切换均安装目标端自己的 SP、寄存器、执行模式和环境。恢复后的实参、对齐、shadow space 与返回帧由普通调用点处理，不属于 context_transfer 参数。HOST 恢复真实帧已捕获的原续行；切换不读取业务函数包、不持有通用函数结果，也不因异常、访存或日志建立专用路线。

### 辅助访存与故障投递

| 动作 | 所在环境、输入与完成边界 |
|---|---|
| 辅助访存 | GUEST 执行所需整数指令；参数为实际地址、操作数、SP、flags、ABI；正常结果由原调用消费，原生异常交系统 |
| 辅助现场 | 不安装/导入 guest FP/XSTATE，不把辅助 PC 当作样本 PC，不新增线程上下文；完整边界见 [memory](../memory/uc_memory.md#真实地址访存模型) |
| 故障记录转换 | HOST 准备实际 NtRaiseException 的 fault CONTEXT 和 EXCEPTION_RECORD，由真实调用持有 |
| Windows 投递与分派 | 经同一环境切换进入 GUEST 后，由真实调用帧向系统投递。参数布局归 [exception](../exception.md#仿真指令故障向-windows-投递)；context 不另存异常存储包，也不定义专用完成协议 |

### 共源状态与 Windows 布局访问

| 内容 | ABI 与归属规则 |
|---|---|
| CONTEXT、TEB、系统参数、返回值 | 按实际 ABI 访问；共源代码只保留必要布局差异 |
| 目标恢复后的普通调用 | 按实际绑定及目标 ABI 传参、调用和返回，不经过独立位数转换接口，不借用已结束的帧 |
| 跨 HOST/GUEST | 唯一切换恢复目标模式、独立栈和线程环境，见[切换边界](#线程上下文切换) |

## CPU 与系统现场

本节的 `context_state.c` 定义 CPU 现场与平台类型、系统 CONTEXT 布局与复制、x87 系统格式转换，以及 `context_init` 与 `runtime_x86_platform` 接口。Uc CPU 是唯一权威 CPU 现场，这些类型只在本次调用帧或环境模块单次输入槽中借用至交接完成；系统布局差异只在实际外部调用边界解释。文中 C32/C64 指所属端内部使用 x86 C ABI / Windows AMD64 ABI 的代码（见[架构术语](../../../architecture.md#术语)）。

### 现场布局声明

```c
/* context_init 唯一写入以下外部布局事实；common 不保存副本。
 * size 由 InitializeContext2 计算，调用方据此取得系统对齐布局，不推算 CONTEXT_EX 偏移。
 * flags 选 CONTROL/INTEGER/SEGMENTS/XSTATE；AMD64 加 FLOATING_POINT，
 * x86 加 EXTENDED_REGISTERS。Get/Set 存储初始化还需可容纳 FLOATING_POINT/DEBUG_REGISTERS，
 * 最终安装只保留实际消费者请求的组，不扩大现场保存范围。
 * xstate = GetEnabledXStateFeatures() & (XSTATE_MASK_LEGACY | XSTATE_MASK_AVX)。 */
/* HOST 承载版本唯一定义；下标 0=x86、1=AMD64，内嵌代码只借用。
 * 外部布局事实按实际调用 ABI 消费，原生 x64 仅使用下标 1。 */
extern uint64_t g_context_size[2];
extern DWORD g_context_flags[2];
extern uint64_t g_context_xstate;
/* runtime_int.h；loader 的进程期初始化在 guest 执行前调用。
 * 初始化线程 HOST、无项目锁、非 VEH；先建立本 ABI 布局，
 * WoW64 再准备所需 AMD64 布局及既有环境入口，之后才可分配现场和执行 guest。
 * native_ntdll 是 common_init 交付的系统映像借用，仅本次入口解析消费，不复制模块基址状态。
 * 取得实际平台 TLS 锁及分配器，接入真实静态更新与动态清槽；随后建立初始化线程配对和记录。
 * 系统入口与私有缓冲布局按实际平台绑定，不能以通用声明代替该边界。
 * 可同步进入系统布局和入口准备流程，不交付业务对象；状态由 context 唯一持有。
 * trace 已建立，实际失败在发现处经后端诊断日志记录并终止。 */
void context_init(gaddr_t native_ntdll);
```

### CPU 与平台声明

#### CPU 现场与平台类型

```c
/* runtime.h；段顺序为 ES、CS、SS、DS、FS、GS。
 * flags 使用 x86 描述符高 DWORD 的架构位，base 已展开为完整线性基址。 */
typedef struct runtime_cpu_segment {
    uint64_t base;          /* 平台采集或 CPU 导出填写；导入用于完整线性寻址。 */
    uint32_t limit, flags;  /* 实际段描述符的界限与属性；转换和译码消费。 */
    uint16_t selector;      /* 当前 CPU / CONTEXT 的选择子；安装时消费。 */
} runtime_cpu_segment_t;
/* Uc 导出或 Windows 现场转换填写，接收端导入/安装消费。
 * Windows 输入只读取实际有效组，原系统指针不跨 landing 保存；实际交接结果必须先于 helper 覆盖取得。
 * 原硬件 FP 输入为 FXSAVE[0,512)、XSAVE header[512,576)、AVX 上半部[576,832)；
 * 直接合入 fx/ymmh，不先创建扩展 CONTEXT 副本。AVX 以系统启用及原header的有效mask为准。
 * CONTEXT32 来源只提供其整数/FP有效组与 YMM0–7；R12–R15 保留 Uc 输入。
 * R8–R11、XMM8–15、YMM8–15 只有此前真实 AMD64 生产位置已保存且消费者确需时才合入；
 * C64 输入消费其实际有效组与 YMM0–15，并保持真实 CS。
 * 未处理异常通知使用系统给出的故障 CONTEXT，不采落点现场，不宣称已展开或已完成调用。
 * CPU导出写本次安装CONTEXT，XSTATE由系统定位；线程Set按请求组保留其余现有值。
 * Windows CopyContext/RtlCopyContext负责系统组复制；CPU的x87 tag及FNSAVE/FXSAVE由下方语义算法转换。
 * x86仅Set浮点组保留SSE/AVX；x64 FLOATING_POINT包含MXCSR，不扩展为全量保存义务。
 * 存储由实际调用帧或环境模块的 context_nx_cpu 单次输入槽持有，
 * 不取得 CPU 或系统栈所有权；NX 槽还必须按原 flags/XSTATE 有效组消费。 */
typedef struct runtime_cpu_state {
    uint64_t gpr[16];                 /* 本次逻辑整数寄存器；C32 缺席组按 context 的有效组规则合并。 */
    uint64_t pc;                      /* 实际续行或故障 PC，不截断高位。 */
    uint32_t eflags;                  /* 保留样本原 TF；NX 先采集此值，再清改写安装记录的 TF。
                                      * 回 GUEST 时合入已接受的现场修改并经 NtContinue 安装；HOST 不使用单步。 */
    uint8_t fx[512];                  /* 本次 x87/SSE 的 FXSAVE 表示。 */
    uint8_t ymmh[256];                /* 受支持 YMM 上半部，有效性沿实际生产者。 */
    runtime_cpu_segment_t segment[6]; /* ES/CS/SS/DS/FS/GS 的本次描述符缓存。 */
} runtime_cpu_state_t;

```

```c
/* 实际Windows线程初态，用于CPU attach；不作为长期执行现场。 */
typedef struct runtime_x86_platform {
    uint64_t teb32, teb64;            /* 当前实际线程TEB地址，CPU初态与线程环境安装消费。 */
    runtime_cpu_segment_t segment[6]; /* 本次读取的实际段初态，CPU attach 消费。 */
    runtime_cpu_segment_t code64;     /* 实际 AMD64 代码段，目标系统现场与 CPU 初态消费。 */
} runtime_x86_platform_t;

```

#### 平台初态接口

```c
/* 完整填写out初态，无分配/项目锁。
 * 不执行 guest、不建立等待协议；普通系统访问异常沿当前 Windows 调用帧处理。 */
void runtime_x86_platform(runtime_x86_platform_t * __ptr64 out);
```

#### 平台初态采集

`runtime_x86_platform_t` 的完整定义见[本页的 CPU 现场与平台类型](#cpu-现场与平台类型)。本入口属于 runtime 的现场机制：读取当前线程实际 Windows 平台初态，填写调用方对象后返回；与 Windows CONTEXT 字段转换由同一 `src/backend/runtime/context/context_state.c` 实现，不单设仅转发该入口的源文件。

声明归 `runtime.h`，实现归 `src/backend/runtime/context/context_state.c`。

### 系统布局与复制

CONTEXT 布局由 context 模块唯一持有。context_init 直接使用 GetEnabledXStateFeatures 和 InitializeContext2 取得系统容量、安装组和启用的 XSTATE；WoW64 分别取得实际 x86 与 AMD64 外部布局。内部容量槽为固定 64 位，实际 InitializeContext2 调用使用其 DWORD 长度槽并将结果扩展后保存。这些值由 HOST 承载版本的 context_init 唯一写入；内嵌 AMD64 不再定义另一份同名状态。首次现场分配和 guest 执行均在初始化完成之后；common 不保存布局副本。

两种位数使用同一系统布局流程；后端支持 legacy x87/SSE 与 AVX，AVX-512、AMX 不进入分配和交接范围。

```c
/* SDK 补充的真实系统声明；只建立布局与 ContextFlags，其余寄存器内容未定义。
 * 实际调用帧直接调用此 API，并用 SetXStateFeaturesMask 选择所需组；
 * LocateXStateFeature 定位组件，不假设系统 XSTATE 与硬件 XSAVE 布局相同。
 * GetXStateFeaturesMask 取得实际有效组；缺席可见组按处理器初态处理。
 * Windows CONTEXT32 未表示的扩展组不能清零 Uc，也不能从转换物理寄存器补造。 */
WINBASEAPI BOOL WINAPI InitializeContext2(PVOID buffer, DWORD flags, PCONTEXT *context,
    PDWORD length, ULONG64 compaction_mask);
```

系统 API 的公开定义见 [InitializeContext2](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-initializecontext2)、[GetEnabledXStateFeatures](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getenabledxstatefeatures)、[SetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-setxstatefeaturesmask)、[LocateXStateFeature](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-locatexstatefeature) 和 [GetXStateFeaturesMask](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getxstatefeaturesmask)。

调用方在需要实际 Windows CONTEXT 的位置直接读取 `g_context_size[code64]`，取得本次真实调用帧的存储并调用 InitializeContext2；SetXStateFeaturesMask 只选择本次消费者需要的组。容量查询时的 ERROR_INSUFFICIENT_BUFFER 是系统给出大小的正常结果，其余实际系统失败在发现处记录并按原失败边界终止。不存在另一个容量 getter、存储初始化包装或跨 ABI 存储服务；系统 CONTEXT 的大小和字段在这个外部边界解释，内部仍使用统一 64 位数据。现场安装经 `NtContinue` 由系统恢复，见 [NtContinue 与系统返回](../../../windows.md#ntcontinue-与系统返回)。

### 现场导出、导入与 HOST 续行捕获

```c
/* context_state.c；当前 HOST 调用帧，按承载 ABI，无项目锁、非 VEH。
 * 捕获本次 HOST 续行写入调用方持有的系统 CONTEXT，不取得 CONTEXT 或栈所有权。 */
void context_host_capture(CONTEXT * __ptr64 out);
/* context_state.c；当前真实线程 HOST，无项目锁、非 VEH。
 * 从唯一 Uc 导出目标 ABI（code64）的安装 CONTEXT，按实际需要的有效组填写。 */
void context_guest_export(uc_engine * __ptr64 uc, bool code64, CONTEXT * __ptr64 out);
/* context_state.c；当前真实线程 HOST，无项目锁、非 VEH。
 * 按来源有效组（flags/xstate 为来源事实：NX 保存值或未处理回调的系统交付）合入同一 Uc；
 * 只替换来源提供的组，其余保留，导入后本次输入结束。 */
void context_guest_import(uc_engine * __ptr64 uc, bool code64, const CONTEXT * __ptr64 source,
    DWORD flags, uint64_t xstate);
```

消费者：`runtime_execute` 准备普通目标与门现场用 `context_guest_export`；NX landing 与系统未处理回调用 `context_guest_import`；进入 GUEST 前的 HOST 调用点用 `context_host_capture`。三者是 Uc CPU 与系统 CONTEXT 之间唯一的转换入口，thread Get/Set 的临时 CONTEXT 转换共用同一实现。

### x87 系统格式转换接口

以下声明归 `runtime.h`，算法唯一实现在 `src/backend/runtime/context/context_state.c`。context 的现场导入导出及 thread handler 的实际 Get/Set 共用同一算法，不能按调用方复制实现。FXSAVE 的压缩 tag、逻辑 ST 寄存器与系统 FNSAVE 表示不同；这是 Uc CPU 与外部系统格式之间的实际语义转换，不能以普通字节复制或 Windows CopyContext 替代。系统布局见 [FLOATING_SAVE_AREA](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-floating_save_area)。

```c
/* 当前实际调用帧，HOST/GUEST 均可；无项目锁、无分配、无阻塞，非 VEH。
 * 输入为调用方已有 FXSAVE 的 512 字节；输出使用真实 x86 FLOATING_SAVE_AREA 布局。
 * 完整转换 x87 tag、80 位寄存器、控制/状态和 FIP/FDP；不运行 Uc 或样本。
 * 输入输出仅借用至返回，不切 ABI 或 HOST/GUEST，不产生额外失败结果。 */
void context_fx_to_fnsave(const uint8_t * __ptr64 fx,
    FLOATING_SAVE_AREA * __ptr64 floating);
/* 相同线程、锁和借用约束；把 x86 浮点请求合入调用方已有 FXSAVE。
 * 只更新 x87 对应字段，保留未请求的 SSE/AVX；输出仍由本次调用帧持有。 */
void context_fnsave_to_fx(uint8_t * __ptr64 fx,
    const FLOATING_SAVE_AREA * __ptr64 floating);
```

### 初始化测量投递原语

初始化断点测量使用的两个汇编原语归 context；`runtime_exception_init` 的调用流程见 [exception](../exception.md#仿真指令故障向-windows-投递)。

```c
/* 归 context；初始化测量使用的本 ABI 真实汇编调用帧；raise 是匹配原型的 NtRaiseException 地址。
 * record/context 均借用至实际调用完成，系统可能分派处理器、续行或展开；不得持项目锁。
 * 实际返回值为原 NTSTATUS，由初始化调用方消费；不建立公共异常返回协议。 */
NTSTATUS context_trap_raise(gaddr_t raise, EXCEPTION_RECORD *record, CONTEXT *context);
/* 测量过滤器用此真实代码标号匹配 ExceptionAddress，并恢复测量续行。 */
extern const uint8_t context_trap_raise_resume[];
```

## NX 交接

NX 由 Windows 在真实执行访问违例时进入后端 VEH；VEH 只认领满足归属条件的我方 NX，保存实际输入并改写恢复落点，VEH 外的 landing 经同一 context_transfer 恢复 HOST（[去 X](../../../architecture.md#术语)与[我方 NX](../../../architecture.md#术语)的定义见架构术语）。实现归 `src/backend/runtime/context/context_veh.c`。

```c
/* context_veh.c 文件私有；Windows 的实际 VEH 回调，本线程、实际系统 ABI。
 * info 及其记录为本次系统回调借用，不接手系统存储所有权。
 * 仅消费下图的我方 NX：保存实际输入并改写到 VEH 外落点，
 * 不分配、不持项目锁、不运行 Uc，不认领其它辅助访问异常。
 * 登记路径与此回调分开：各实际ABI持有本ABI的Windows登记，叶锁只保护登记元数据；
 * Add/Remove实际失败须先释放叶锁，再记录后端错误并终止。
 * 非我方 NX 返回 EXCEPTION_CONTINUE_SEARCH；已完成输入保存及落点改写时
 * 返回 EXCEPTION_CONTINUE_EXECUTION，由 Windows 安装改写后的实际现场。 */
static LONG CALLBACK context_veh(EXCEPTION_POINTERS *info);
```

### NX 输入的保存与移交

VEH 在改写系统安装记录的 PC、SP 或标志前，按原 Windows CONTEXT 的有效组取得 HOST 随后实际导入所需的值。输入存储复用 `runtime_cpu_state_t`，只在这次交回中有效，不是第二份逻辑 CPU；完整 CPU 权威仍是 Uc。原 `ContextFlags` 与 XSTATE 有效 mask 是原输入的组选择事实，不表示执行阶段或完成状态。

```c
/* runtime_host_tls_t.context 的 context_nx_cpu / context_nx_flags / context_nx_xstate，列于 context_thread_env_t。
 * 配对环境建立后两端消费者直接访问同一块；GUEST 经 common_thread_tls() 与 offsetof 访问，不运行 Uc。
 * 首次 NX 尚未配对时，临时使用当前已加载后端模块 TLS 的同布局槽；VEH 外配对后把必要输入移交最终块。
 * VEH按来源有效组填值，原CS/段已在CPU表示中，不另存ABI状态。
 * 已配对的GUEST直接写HOST权威块，不能在VEH调用非VEH的uc_win_x86_state_get/set。
 * VEH返回后不再借用原EXCEPTION_POINTERS/CONTEXT；landing只消费已保存值。
 * HOST合入同一Uc时仅替换来源有效组：首次未表示组沿CPU初态，已有Uc则保留已有组。
 * 导入后本次输入结束，不留系统记录指针或另设active/completed标志。 */
```

AVX 缺席初态、WoW64 系统格式缺席扩展寄存器等具体合并规则仍归 [系统布局与复制](#系统布局与复制)。保存必要来源值与按有效组合入不增加原有采集范围，不分配、不持锁、不执行样本；内部取址错误不转换成 NX 保存失败结果。

当前模块 TLS 的存在依据 [PE TLS 机制](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format#the-tls-section)。[VEH 回调](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nc-winnt-pvectored_exception_handler)及 [EXCEPTION_POINTERS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_pointers) 定义本次输入，但未给出资源取得及后续 landing 期间仍可借用原指针的期限保证；本契约在回调借用期内消费来源值，不依赖该额外期限。

```mermaid
flowchart TD
    AV["原生执行访问违例"] --> OWN{"我方撤 X；实际为执行访问<br/>故障地址对应实际 PC<br/>属于受管可执行范围<br/>真实页已提交、无 guard、无实际 X？"}
    OWN -->|否| WINDOWS["继续 Windows 搜索<br/>不恢复 guest 修改的字节或权限"]
    OWN -->|是| SAVE["VEH：保存原有效 CPU 组、flags、XSTATE mask<br/>改写到 VEH 外 landing"]
    SAVE --> HOST{"已有 HOST 续行？"}
    HOST -->|是| TRANSFER["context_transfer：直接恢复 HOST<br/>安装原 HOST 执行模式、独立环境和续行"]
    HOST -->|否| FRAME["建立本次真实 HOST 调用帧<br/>已有 Uc 时复用线程资源和唯一 Uc<br/>尚无 Uc 才按首次接入取得资源"]
    FRAME --> FIRST["恢复首次 HOST 现场并进入入口<br/>必要输入移交 HOST 权威槽"]
    TRANSFER --> IMPORT["HOST：实际现场导入同一 Uc<br/>继续仿真 callback / 样本代码"]
    FIRST --> IMPORT
```

| 位置 | 允许动作 / 边界 |
|---|---|
| VEH | 只保存本次现场并改写恢复落点；不分配、不持项目锁、不运行 Uc、不分派业务；始终写入本线程后端模块 TLS 的 `context_nx_*` 槽 |
| landing（安装端 GUEST） | 消费已保存来源输入；已有 HOST 续行时由 context_transfer 直接安装其现场及独立环境，不先改变 GUEST ABI。无 HOST 帧时建立本次真实帧；唯一 Uc 槽为空才按[首次线程接入图](../thread.md#首次线程接入与资源回收)取得资源，已有 Uc 则复用；不重新捕获 landing 自身现场 |
| landing（安装端 HOST） | Python 线程在 HOST 环境中由 Windows 回调样本代码（如进程/线程退出通知触发的样本回调）：环境已安装为 HOST，不做切换，直接由已有 Uc 进入 HOST 执行循环；有续行恢复续行，无则建立本次 HOST 调用帧 |
| guest 自改系统模块 / 权限 | Windows 与 guest 处理；后端不恢复字节或保护 |

### NX 落点

VEH 将系统安装记录的 PC 改写为 VEH 外的落点入口 `context_landing`；落点在 VEH 外运行，只消费已保存的 `context_nx_*` 输入。已有 HOST 续行时经 `context_transfer` 直接恢复 HOST 现场和独立环境；无 HOST 续行时进入 `context_first_landing` 建立本次真实 HOST 调用帧。

```c
/* runtime_int.h；VEH 将系统安装记录的 PC 改写为本落点入口，SP 保持本次 GUEST 栈。
 * 在 VEH 外运行，只消费 context_nx_* 已保存输入，不借用原 EXCEPTION_POINTERS。
 * 按当前 TEB vector 判断安装端：GUEST 时已有 HOST 续行调用 context_transfer(false, 该续行)，
 * 无 HOST 续行进入 context_first_landing；HOST 时（Python 线程中 Windows 回调样本代码）不切换，
 * 直接由已有 Uc 进入 HOST 执行循环：有续行恢复该续行，无则建立本次 HOST 调用帧。 */
void context_landing(void);
/* runtime_int.h；由 context_landing 在安装端为 GUEST 且没有 HOST 续行时进入，
 * 当前为 GUEST 栈、VEH 外、无项目锁。
 * 唯一 Uc 槽为空时调用 runtime_thread_open 取得 HOST 栈、配对环境（origin 为 GUEST）和定位槽，
 * 已有 Uc 时复用既有线程资源。直接消费 context_nx_*，准备首次 HOST 现场后调用
 * context_transfer(false, …) 进入 HOST 入口。永不返回；资源取得失败沿 common 致命边界。 */
__declspec(noreturn) void context_first_landing(void);
```

### VEH 链维护

两种真实 ABI 的 VEH 登记与链首维护共用算法，各自持有 Windows 链句柄和叶锁。注册、链首维护和普通异常分派在当前所属端执行；实际 Add/Remove 失败释放叶锁后经后端诊断日志记录并终止。登记与回调的锁边界在上方完整回调声明中区分；真实登记失败的记录与终止见 [common](../../L1-common/trace.md#致命终止)。

```c
/* runtime_int.h；实现归 context_veh.c，两种 ABI 共源，各自登记本 ABI 的链句柄。
 * 初始化线程 HOST、非 VEH，在 region_init 之后、guest 执行前由 context_init 调用一次。
 * WoW64 同时登记 AMD64 链。返回实际 Add 结果；失败由调用方记录并终止。 */
bool context_veh_register(void);
/* runtime.h；实现归 context_veh.c，两种 ABI 共源，各自持有链句柄和叶锁。
 * 当前所属端、实际系统 ABI；非 VEH，不分配、不运行 Uc。
 * 由本 ABI 的真实调用帧在 RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后
 * 直接调用，将所属 Windows 链上的后端 VEH 重新置首；登记失败或 First 为零时调用方不调用。
 * 实际 Add/Remove 失败按 VEH 登记失败边界处理：先释放叶锁，再记录并终止。 */
void runtime_veh_rehead(void);
```

[handler/thread 的 VEH 链首维护](../handler/thread.md#veh-链首维护)中，RtlAddVectoredExceptionHandler 真实登记成功且 First 非零后调用 `runtime_veh_rehead`，First 非零的系统语义见 [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler)。初始化线程在 `region_init` 之后、guest 执行前经 `context_init` 调用 `context_veh_register` 登记本 ABI 的链句柄，见[初始化顺序](../../L3-loader/init.md#初始化顺序)。

## GUEST 辅助访问

实现归 `src/backend/runtime/context/context_probe.c`。本文件选择实际整数访问指令，正常结果交原调用方；异常交 Windows，不建立辅助故障协议。本节只承载 guest 指令所需真实访存，不提供通用读取服务。16 字节 CAS 的处理器语义见 [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)（Volume 2A：CMPXCHG8B/CMPXCHG16B）。

### 辅助访问类型与接口

#### 辅助访问输入与入口声明

```c
/* 仿真指令慢访问；HOST 发起，在 GUEST 完成；无项目锁、非 VEH。
 * 正常返回才有输出，异常交系统。
 * 不导入辅助 CPU，不截获异常，不使用异常结果包。 */
/* SP/flags/执行模式来自同一Uc，所选ABI由guest当前模式决定，不由地址宽度决定。
 * 只安装实际整数、控制和段状态，不安装辅助FP/XSTATE或覆盖Uc样本CPU；线性地址不再应用guest数据段。
 * size为当前指令的1/2/4/8字节，value正常返回才消费；真实异常由Windows保留现场/参数并分派。
 * CAS宽度1/2/4/8/16见原子接口，16字节执行一次cmpxchg16b，不拆分提交。
 * 权限触发只服务guest指令语义，不供普通内部读取预检；不缓存辅助异常或指令身份。 */
void runtime_memory_read(uint64_t address, unsigned size, uint64_t * __ptr64 value);
/* value 按本次 size 写入完整地址；不额外等待样本同步，不捕获并改写原生异常。 */
void runtime_memory_write(uint64_t address, unsigned size, uint64_t value);
/* write 选择单字节读或写权限实际访问；无返回数据，不改保护，真实异常交 Windows，可进入样本处理流程。 */
void runtime_probe(gaddr_t address, bool write);
```

#### 辅助访问指令表

```c
extern const uint8_t context_atomic_cas_1[];
extern const uint8_t context_atomic_cas_2[];
extern const uint8_t context_atomic_cas_4[];
extern const uint8_t context_atomic_cas_8[];
#if defined(_WIN64)
extern const uint8_t context_atomic_cas_16[];
#else
extern const uint8_t context_native_probe_touch_read[], context_native_probe_touch_write[];
extern const uint8_t context_native_probe_read_1[], context_native_probe_write_1[];
extern const uint8_t context_native_probe_read_2[], context_native_probe_write_2[];
/* PE32内嵌AMD64的实际指令标号；按本次ABI进入，不复制或重放指令。 */
extern const uint8_t context_native_probe_read_4[], context_native_probe_write_4[];
extern const uint8_t context_native_probe_read_8[], context_native_probe_write_8[];
extern const uint8_t context_native_probe_cas_1[];
extern const uint8_t context_native_probe_cas_2[];
extern const uint8_t context_native_probe_cas_4[];
extern const uint8_t context_native_probe_cas_8[];
extern const uint8_t context_native_probe_cas_16[];
#endif
```

### 辅助指令输入与接口

普通值的直接访存统一使用完整 64 位地址，不因 PE32 或地址高位强制走 GUEST 慢路径。GUEST 慢访问只为 guard、不可访问页、TEB 环境视图及当前指令所需真实处理器行为服务；PageDesc/SMC 沿原 UC 地址与流程，不建立另一份内存映像。后端元数据、导出解析及日志读取使用直接 64 位指针和 memcpy，不调用本节接口。

#### 辅助访问的上下文交接

HOST 准备本次辅助访问的操作数和安装现场，GUEST 在自己的线程环境中执行精确访问指令。整数操作数和正常结果由本次真实访存调用持有；正常返回使用同一 `context_transfer` 恢复本次 HOST 续行，真实异常则沿 Windows 原分派处理。

| 阶段 | 所属上下文与交接 |
|---|---|
| 进入辅助访问 | context_transfer 安装本次辅助指令所需 GUEST 执行模式、独立栈及环境 |
| 执行本次指令 | 按已恢复的实际模式执行；普通调用的参数和调用帧由实际调用点准备，不先经过独立 ABI 转换 |
| 正常交回 | 同一 context_transfer 直接恢复原 HOST 模式、独立栈和续行，由原调用方消费结果 |

这些阶段不增加 enter_probe、prepare_probe 或 probe_complete 接口，也不建立按位数区分的权限、原子、读写交接服务。所选 ABI 的实际指令直接消费本次输入，不另建线程环境对象或用 GUEST 栈继续 HOST 调用。

#### 文件私有声明

```c
/* 按实际ABI选择指令，输入输出仅本次借用，不转换原生异常。 */
static const uint8_t * __ptr64 native_value_instruction(unsigned size, bool write);
static void native_value_access(uint64_t address, unsigned size, bool write, uint64_t * __ptr64 value);
```

#### 实际访问指令入口

这些地址只供按本次 ABI、宽度选择实际整数指令，不用于 VEH 认领异常。参数与结果沿实际 ABI 和调用帧交付，正常返回后使用同一环境切换恢复 HOST。

辅助访问只取得当前指令所需的 SP、flags 和实际执行模式，分别写入该真实调用帧的标量输出；完整采集接口见[辅助输入的CPU读取](#辅助输入的cpu读取)。不建立专用 CPU 参数对象，不扩大到完整 CPU 快照。

#### 辅助输入的CPU读取

本入口仅为[本次辅助访问](#辅助指令输入与接口)提供同一 Uc 已有的 SP、flags 和实际 ABI；各输出由实际调用帧持有，不组成另一份 CPU 或线程状态。

```c
/* 本承载线程 HOST，无项目锁、非 VEH。
 * 只读取当前 SP/flags/ABI，不补采全量 CPU 或 Windows CONTEXT。 */
void uc_win_x86_probe_cpu(uc_engine * __ptr64 uc, gaddr_t * __ptr64 sp,
    uint32_t * __ptr64 eflags, bool * __ptr64 code64);
```

## 状态、所有权与期限

| 状态 / 对象 | 权威存储与写者 | 消费者与期限 |
|---|---|---|
| `context_tls_retired_vector_t` 链 | `runtime_host_tls_t.context_tls_retired_vectors` 唯一链头；隐藏端换表时加入，解除配对时释放 | 仅保留旧向量存储；不拥有模块块，不记录 origin 或另一套静态 TLS 位数 |
| `context_tls_lock` / `context_tls_heap` | `context_init` 绑定系统资源，之后只读 | 建立、切换、原生更新及关闭使用；不取得锁或堆的销毁责任 |
| `g_context_size` / `g_context_flags` / `g_context_xstate` | HOST 承载版本的 `context_init` 唯一写入；common 不保存副本 | 现场分配与安装按实际调用 ABI 读取；进程期有效 |
| 线程环境保存值（栈边界、LastError/LastStatusValue、x86 SEH 链、系统 TLS vector/槽/扩展表） | `runtime_host_tls_t.context`；切出采集真实 TEB、切入安装；原生更新同步维护隐藏端 | 跨公开停止及 Uc 关闭保留；TLS 根定位并承担本页规定的隐藏端回收，栈及槽内对象只借用 |
| `context_host_continuation` | `runtime_host_tls_t.context.context_host_continuation` 字段；本次 HOST 调用帧捕获后写入，公开执行返回前置 NULL | NX landing、实际交回与未处理回调读取；只借用，不取得 CONTEXT 或栈所有权 |
| `context_nx_cpu` / `context_nx_flags` / `context_nx_xstate` | `runtime_host_tls_t.context`（`context_thread_env_t`）字段；首次 NX 临时写当前模块 TLS 内同布局槽，VEH 外配对后移交 HOST 块 | HOST 导入同一 Uc 时按来源有效组消费；单次交接有效，导入后结束 |
| VEH 链句柄与叶锁 | 各实际 ABI 分别持有（`context_veh.c` 共用算法） | 登记、链首维护与分派；随所属 ABI 在后端映像期有效 |
| `runtime_cpu_state_t`、`runtime_x86_platform_t`、系统 CONTEXT | 实际调用帧、环境模块单次输入槽或调用方持有 | 借用至本次交接完成；不成为长期 CPU 镜像或第二份执行现场 |
| 辅助访问指令表（`context_atomic_cas_*`、`context_native_probe_*`） | 后端映像只读数据 | 按本次 ABI 与宽度选择指令；期限随后端映像 |

context 状态均按所属字段和线程期限保存；`context_transfer` 不持有资源所有权、不分配，失败边界见[失败边界](#失败边界)。

## 失败边界

| 条件 | 处理与边界 |
|---|---|
| `context_init` 布局或入口准备失败 | 在发现处经后端诊断日志记录并终止（见 [common 致命终止](../../L1-common/trace.md#致命终止)） |
| `context_env_open` 合成端存储或配对记录取得失败 | 释放本次已取得资源，在发现处经后端诊断日志记录并终止，不交付不完整配对 |
| 原生 TLS 更新中后端隐藏端存储分配失败 | 释放已取得系统锁，在发现处经后端诊断日志记录并终止；不能沿不完整配对继续执行 |
| 系统 TLS 原请求实际失败 | 保留原系统结果；按每条已经生效的更新同步隐藏端，不把整体失败当作没有更新 |
| `InitializeContext2` 容量查询 | `ERROR_INSUFFICIENT_BUFFER` 是系统给出大小的正常结果；其余实际系统失败在发现处记录并按原失败边界终止 |
| `context_transfer` 安装后返回 | 安装实际返回时恢复来源环境，在发现处写后端诊断日志并终止 |
| VEH 遇到非我方 NX | 返回 `EXCEPTION_CONTINUE_SEARCH`，交 Windows 搜索；不恢复 guest 修改的字节或权限 |
| VEH 登记或摘除（Add/Remove）失败 | 先释放叶锁，再经后端诊断日志记录并终止，不发布部分登记 |
| 系统 TLS 字段采集或安装 | 无项目锁、分配或独立失败结果；不增加空值兜底或可读性预检，内部取址错误不包装为环境读取失败 |
| 辅助访问原生异常 | 由 Windows 保留现场与参数并分派，可进入样本处理流程；不捕获、不缓存辅助异常或指令身份 |
| 辅助访问 CPU 输入读取 | 只读当前 SP/flags/ABI；不补采全量 CPU 或 Windows CONTEXT，不产生额外失败结果 |
| 构建转换遇到当前承载格式不能表达的重定位 | 构建按未实现的重定位类型失败，不生成可被误用的对象 |
| 系统未处理异常通知 | 经同一环境切换返回原 UC 错误通道；不表示展开或调用已完成，保留 pending，见 [真实调用返回与异常](../execute.md#真实调用返回与异常) |
