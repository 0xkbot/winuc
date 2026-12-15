# memory：内存 API 的同原型 HOOK

本文定义分配、改权、释放、基本查询、映射、解除映射与写入的同原型 HOOK 契约，覆盖 Win32 / Ex / FromApp / Nt 入口。

[基本查询](protection-query.md#基本查询)按最终可见 Protect / AllocationProtect 与 region 归属分区；[region 登记范围推进](../../region.md#登记范围推进)覆盖原生区段内的已登记块与缺口。

## 阅读导航

| 文档 | 内容 |
|---|---|
| [分配与映射](allocation-mapping.md) | 分配、释放、映射和解除映射的接口与提交时序 |
| [保护与查询](protection-query.md) | 改权、保护转换、基本查询视图和 CFG |
| [写入与归档](write-archive.md) | 原生写入调用、行为日志及跨进程归档 |

## 职责

```mermaid
flowchart LR
    api[Windows 分配 / 改权 / 释放 / 映射 / 查询] --> hook[同原型内存 HOOK：直接调用与结果消费]
    hook --> region[region：guest 归属 / 可见 X / 执行缓存版本]
    windows[Windows：提交 / R/W / guard / 文件与 section] --> guest[guest 实际访问语义]
    region --> guest
    module[普通模块自身写入与改权] --> windows
```

内存 HOOK 以真实原型调用 Windows，消费实际结果后向 [region](../../region.md) 提交登记、权限与缓存变化；内部声明归 memory.h。普通模块定义、登记来源与取指归属归 [region](../../region.md#职责)。

## handler 处理

| API 组 | 实际效果的消费方式 |
|---|---|
| VirtualAlloc(Ex) / NtAllocateVirtualMemory(Ex) | 按原保护真实分配，仅原请求含 X 的提交成功后撤 X，成功后登记原 guest X；NT 使用系统回写范围，Win32 使用返回地址、请求及必要查询 |
| VirtualProtect(Ex) / NtProtectVirtualMemory | 需要我方 NX 干预时先以原请求调用、再撤 X（见 [CFG 有效调用目标](protection-query.md#cfg-有效调用目标)），`host_x` 块及其余请求保留原请求；返回前收束我方旧保护差异，既有块经 region_protect 更新，不在 region 内且结果带 X 的页经 [memory_track_code](../../region.md#接口与块结构) 登记 |
| VirtualFree(Ex) / NtFreeVirtualMemory | release 成功后按实际范围撤销 region；decommit 成功后只推进全局失效，不计算范围或改写逻辑 X |
| 堆 API | 不注册 HOOK，不登记堆对象或堆返回范围；堆页只经上列改权（[memory_track_code](../../region.md#接口与块结构)）登记。堆内部的 decommit 不经 HOOK，已登记页之后的取指与访问按 Windows 实际页状态处理（未提交即按[页面语义](../../region.md#页面语义)投递 AV） |
| MapViewOfFile* / NtMapViewOfSection(Ex) / 解除映射 | 普通映射按干预边界处理保护实参；SEC_IMAGE 只对需要我方接管的实际映像页去 X，返回前提交 region；解除映射按实际范围清理 |
| WriteProcessMemory / NtWriteVirtualMemory | 原参数交 Windows；请求大小大于 `0x100` 且目标不是本进程时，原调用返回后按真实结果归档完整源缓冲区，见[跨进程写入归档](write-archive.md#跨进程写入归档) |
| VirtualQuery(Ex) / NtQueryVirtualMemory | 只改基本信息的可见 Protect / AllocationProtect，按这两个最终值及 region 归属截断 RegionSize，见[基本查询](protection-query.md#基本查询) |

本次 HOOK 使用真实形参与局部值保存所需的原请求、原 X 和返回值；各组的提交时序见阅读导航中的操作页。

```mermaid
flowchart LR
    input[HOOK 本次必要输入观察] --> observe[common_observe_read_guest]
    observe -->|观察未取得| original[保留 Windows 原调用]
    intervene[已承担我方 NX 干预] --> required[收束我方干预所需的输出读取 / 旧保护修正 / 系统查询]
    required -->|实际成功| publish[完成 region 登记或更新]
    required -->|实际失败或部分完成| fatal[记录实际参数与状态并终止交接]
```

## 接管入口

WoW64 的原生 AMD64 NT 内存入口在真实原型的薄入口中将本模块共享 binding 交给 memory_hook.c 的共源策略，就地执行原 NT 调用、NX 保护和查询视图。region 元数据及脚本 reservation 的唯一 HOST 所有者仍通过实际 ABI 桥写入；不再把整个策略拆成 prepare / committed 回传步骤。参数按实际 ABI 解释，不能用 x86 NT 入口代替原生调用。

PE32 memory 模块唯一持有十项原生 NT binding，启动时通过 memory_register_native / api_register_native 登记。绑定使用两种 ABI 一致的共享布局；原生薄入口把对应 binding 交给同源策略，经 API_ORIGINAL 就地取得原函数。不存在 binding_address / target_address 描述或 prepare / committed 收尾协议。原地址、长度、旧保护与结果只保存在真实调用栈，真实系统参数结构按当前 ABI 解释；元数据写入只跨到拥有 region / reservation 的 HOST 实现。

各入口的同原型 HOOK 是 api 的薄包装（[内置登记](../../api.md#内置登记)），按所属绑定调用各操作页列出的共享实现。共享实现以 `API_ORIGINAL(b, 原型)` 调用本绑定的原函数，形参与返回类型均与原函数相同。这些实现都在本承载线程的 GUEST 域和样本栈上运行，期间不持项目锁。Zw* 与 Nt* 为 ntdll 同一地址，经 [api_match](../../api.md#注册与填表) 按地址命中同一绑定；[syscall 门](../../syscall.md#门帧与适配)以 NT 目标进入同一 HOOK。

## 本进程判定与内部调用

带进程句柄的入口以 [common_same_object](../../common/access.md#系统入口与对象身份)`(process, GetCurrentProcess())` 判定目标：true 按各操作页的规则处理；false 时以原实参调用原函数，不提交 region；跨进程写入仅执行[归档策略](write-archive.md#跨进程写入归档)，其它组不打印干预行。不带进程句柄的入口作用于本进程。VirtualAlloc2 / VirtualAlloc2FromApp 的 process 为 NULL 时，本模块同样走本进程处理分支。当前进程伪句柄 `(HANDLE)-1` 作实参时 NtCompareObjects 返回相同对象（本机 Windows 11 26300 x64 与 WoW64 x86：ntdll 与 syscall 门入口以伪句柄调用，宿主侧确认已去 X 并登记）。

我方撤 X 统一使用 `memory_protect_host`（[保护转换](protection-query.md#保护转换)）。它经 common 的 `common_protect_guest` 以当前进程伪句柄 `(HANDLE)-1` 执行私有 NT 请求（[common](../../common/lifecycle.md#初始化与状态)）；region 与定制内存接口也使用此函数撤 X。Win32 release 则经 [common_query_guest](../../common/access.md#系统入口与对象身份) 取得原分配范围。内部地址与长度保留 64 位，不随调用方 ABI 收窄。这两类内部调用都不经过 guest 安装的 hook，也不改变当前错误值。

撤 X 返回失败状态属于我方 NX 干预实际失败，按[致命终止](../../common/failure.md#致命终止)记录 `operation=NtProtectVirtualMemory`、实际状态、地址与长度后终止。Nt 入口在原调用成功后经 `common_copy_required` 读取系统回写的基址与长度（实际读取失败同上终止）。

本模块所称的“实际范围”按操作取得。Nt 入口读取系统回写的基址和长度；Win32 Protect 与非零长度 release 将请求覆盖范围按页对齐。Win32 分配以实际返回地址为起点，以请求地址（为 NULL 时取返回地址）加请求长度向上按页对齐为末尾。映射与零长度 release 按[分配与映射](allocation-mapping.md)中的规则取得完整分配范围。

## 两种 ABI 共用内存策略

memory_hook.c 中的真实原型与分配、改权、查询、映射、释放及解除映射策略共源编译。NT 参数槽按当前编译 ABI 读取，内部实际地址与范围使用 gaddr_t / uint64_t；普通共享绑定使用同一明确布局，不保存 binding_address / target_address 转发记录，不另建 native prepare / committed 收尾协议。memory_register_native 通过 api_register_native 一次登记十个共享 binding，薄入口仅提供正确原型和对应 binding，不保存另一套业务状态。

memory.c 的保护转换、真实范围查询及我方 NX 策略同样共源。region 的表发布和脚本 reservation 仍由取得私有堆与关联 Uc 的 HOST 实现唯一写入；原生读者直接访问同一固定宽度表，原生写入只在这些所有权边界同步调用实际 HOST 函数。桥只传本次调用所需的固定宽度参数，不复制 region 表、锁、脚本归属或实例。loader 临时映射链及 UC 脚本接口只编译 HOST 版本。

原生同原型入口只将本模块静态绑定交给共源 NT 策略，成功、部分完成、Windows 错误及异常时序保持各操作页的既定契约；日志在真实调用帧中报告，不把策略或结果标记搬入另一套通用返回协议。
