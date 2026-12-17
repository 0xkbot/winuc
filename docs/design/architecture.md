# 架构、执行主线与状态所有权

本文面向维护者，说明 WinUc 的职责边界、整体执行主线、平台范围与状态归属。模块的详细契约从[文档入口](../README.md#内部设计)进入；编写分析脚本先读 [Python 接口](../python.md)。

## 项目定位

**WinUc 是对 Unicorn Engine 的封装，增加了 Windows API 复用能力，为 Python 分析脚本提供统一的使用入口。脚本通过 Uc 使用 UC 的执行控制、寄存器、上下文（context）、内存和钩子（hooks）接口。样本调用 Windows API 时，后端将执行交给真实 Windows；返回样本代码后，再由 UC 继续仿真。** 核心上下文切换、Windows 原生 API 复用和基础 handler 均集成在 Unicorn 内部。

需要适配的接口由 Uc 在 Windows 环境以同名 Python 方法接管，调用方式遵循鸭子类型，并复用 UC 已有能力。Python 封装和底层 Windows 适配共同完成一次调用。使用者始终操作同一个 Uc 对象，反复执行、停止、读取和修改状态，然后继续执行。底层负责衔接 CPU 状态、真实进程内存，以及继续 Windows 调用所需的现场。

接口设计和修复以这条使用主线为准，不以补齐 WinUc 与普通 Uc 的全部差异为目标。封装不能裁剪 UC 能力、建立另一套执行控制模型，或要求脚本协调两套状态。

本项目供外部 Python 分析项目使用，主要用途是解密算法仿真和数据分析，运行环境为隔离的 Wine。[跨进程写入归档](../handlers.md#跨进程写入归档)是已确认的内置采集策略；其余脱壳策略、OEP 识别、导入恢复、内存 dump 和产物处理由仓库外的高层 Python 代码实现。其余分析策略的状态和专用采集、分析、恢复接口由外部代码维护。

Python 脚本通过同一个 `Uc` 对象装载样本、执行、停止及继续。构造只准备环境和装载映像；`run` 准备函数调用，`emu_start` 使用当前 CPU 和栈执行。面向脚本的参数、地址与返回行为完整定义在 [Python 接口](../python.md)。

后端职责遵守 [Windows 机制复用](../../AGENTS.md#windows-机制复用)；样本调用顺序与对象同步遵守[项目规范](../../AGENTS.md#windows-对象同步与-handler-收尾)。

```mermaid
flowchart TB
    P[Python 分析脚本] <--> F[Uc 统一入口]
    F <--> U[UC 执行 / 停止 / 寄存器 / context / hooks]
    F <--> M
    subgraph N[Unicorn 内部 Windows 后端]
        E[runtime / 现场交接]
        M[真实进程内存适配与 guest X]
        D[handler 绑定 / 普通 API 名称识别]
        H[同原型基础 handler]
        T[参数与干预日志]
    end
    U <--> E
    U <--> M
    E --> D --> H
    H --> T
    H <--> W[Windows API / loader / 对象 / 异常]
    W -->|受管回调 NX| E
    E -->|停止后返回本次执行调用| F
```

## 术语

| 术语 | 含义 |
|---|---|
| ABI（应用二进制接口） | 本次函数调用采用的参数传递、寄存器使用、栈布局和返回值约定；文中按实际 x86 或 AMD64 ABI 区分 |
| [TEB](https://learn.microsoft.com/en-us/windows/win32/api/winternl/ns-winternl-teb) | Windows 在线程上维护的环境数据块；后端只按所属契约访问栈边界、TLS 定位及错误值等字段 |
| [CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context) | Windows 表示 CPU 现场的数据结构。后端使用与本次实际执行 ABI 相符的系统布局，见 [系统现场](context.md#context-访问) |
| guest / 样本 | 被仿真的目标程序，及其在真实进程中的地址、栈与环境内容 |
| 宿主 | 执行后端自身代码、持有 `uc_emu_start` 调用帧的本次线程上下文 |
| 接管实例 | `Uc` 构造经 uc_ctl 建立或后端为新线程建立的 Uc；只有它接入后端 |
| 执行域 / 域 | HOST 使用宿主栈和宿主 TEB 栈环境，GUEST 使用样本栈和样本 TEB 栈环境。两栈独立，系统 CONTEXT 负责安装现场；runtime 的环境切换逻辑（文中简称 env）在交接边界切换 TEB 字段和错误值 |
| 真实执行 C 帧 | 一次公开执行调用或后端线程根函数在宿主栈上保留的 C 调用帧。后端通过该帧继续 HOST 执行，不为每次 Windows 回调另建执行层 |
| 受管范围 / region | 已登记给后端的地址范围，用于记录 guest 归属及执行权限。范围的划分或归属变化时，region 推进全局缓存版本，以便仿真器更新缓存 |
| 去 X | 撤掉真实进程页的执行权限，使原生执行尝试产生执行访问违例（AV）；满足[我方 NX 归属条件](runtime.md#nx-交接)时，由后端接管 |
| landing | NX 处理器保存交接输入后进入的后端汇编落点；该落点恢复 HOST 环境和宿主续行，使后端能继续处理本次交接，见 [NX 交接](runtime.md#nx-交接) |
| 我方 NX | 后端按[完整归属条件](runtime.md#nx-交接)认领的执行 AV；不据此恢复样本保护或内容 |
| 原生执行 | 由真实线程直接运行机器指令，不经过 Unicorn 仿真；普通 Windows API 采用该路径 |
| 原生交接 | 从仿真切到真实 Windows 调用的一次环境切换，经 `context_enter_guest` 进入 |
| 宿主续行 | 进入 GUEST 前，在本层 HOST 调用帧中捕获的 `host_context` 和 `host_env`。landing 恢复宿主环境后，通过 `NtContinue` 回到该次捕获的位置继续执行 |
| handler / HOOK | 与目标函数同原型、替代其执行的内置 C 实现 |
| 干预 / 接管 | 后端对执行、参数或目标施加的动作；样本自身行为不构成干预 |

## 执行边界

线程上下文只有 HOST 和 GUEST 两种。寄存器、TEB 栈与错误字段，以及 Windows 为当前执行保存的 WoW64 转换值，均属于这两端现场的组成部分；系统调用在所属端内部保存和恢复，不建立第三种线程上下文、调度层或返回协议。每次跨域进入保留对应的真实 HOST 调用帧，退出时保存 GUEST 即时现场并恢复该 HOST 帧；嵌套各自配对。Uc 逻辑 CPU 与 Windows 传输格式是 GUEST 状态的不同表示，不能据此建立另一份权威 CPU。

| 职责 | 所有者 |
|---|---|
| Python 执行与分析入口、需要适配的方法 | WinUc 封装；通过同一对象访问 UC 能力，见 [Python 绑定](../python.md#平台与对象) |
| guest 指令、寄存器、翻译缓存、原有 hooks | Unicorn，由 WinUc 调用；执行协作见 [runtime](runtime.md#执行入口与宿主续行) |
| 执行域切换、每层宿主续行、TEB 与错误值交接 | Windows 后端 env；Windows 回调共用当前层内部执行循环 |
| guest 执行权限与我方 NX 对应关系 | Windows 后端 region；提交、R/W 和 guard 由 Windows 提供 |
| 普通 API、模块装载、资源、系统 TLS 表与数据块、FLS、调度及异常分派 | Windows；固定画像查询与回调按[硬件画像直接应答](../handlers.md#固定画像直接应答)处理 |
| 内存与线程控制、反调试、时间与硬件画像 | 内置同原型 handler |
| WMI、DXGI、传感器及一致硬件画像 | 内置 handler 与 API/COM 绑定 |
| 普通 API 名称识别、参数格式化及我方干预记录 | api 在模块登记时关联名称、handler 和签名；dispatch 按实际地址查两级索引并格式化，trace 写文本 |

guest 修改普通系统模块的权限或内容，以及由此引发的异常，仍由 Windows 和 guest 处理。后端只处理自身施加的 NX、参数改写和重定向。无法维持这些交接时，按[致命终止](common.md#致命终止)处理。

## 执行主线

进程内首次调用 `UC_CTL_WIN_INIT` 时，先完成[后端初始化](common.md#后端生命周期)，之后才能进入下列执行主线。图中展示的是会返回的原生调用；普通进程退出仍执行 Windows 的退出流程，不转换为库调用返回。

```mermaid
sequenceDiagram
    participant P as Python 分析脚本
    participant F as Uc
    participant E as uc_emu_start 外层控制 / env
    participant U as Unicorn 内层执行
    participant H as dispatch / typed handler
    participant W as Windows
    P->>F: emu_start(begin, until, timeout, count)
    F->>E: uc_emu_start
    E->>E: 建立本次真实 C 帧
    E->>U: 执行当前 Uc CPU
    U-->>E: 内层退出，准备原生交接
    E->>H: 保存 HOST 续行，context_enter_guest 安装 GUEST 现场与环境
    H->>W: 按真实原型执行原 API 或具体策略
    opt 原 API 回调 guest
        W->>E: 我方 NX；保存实际 GUEST 现场并进入 landing
        E->>U: 恢复 HOST 续行，同层内部循环执行回调
        U-->>E: 回调交回 Windows
        E->>W: context_enter_guest 继续原 Windows 调用帧
    end
    W-->>H: 原返回值、输出及 Windows 错误值
    H-->>E: 按原 ABI 返回，受管落点经 NX
    E->>U: landing 恢复 HOST 续行，导入实际现场并继续仿真
    U-->>E: 公开执行调用的停止条件
    E-->>F: 恢复先前的执行绑定，沿原调用帧返回 uc_err
    F-->>P: 返回本次执行结果
    P->>F: 寄存器 / context / 内存读取和修改
    P->>F: emu_start，继续样本执行
```

公开嵌套调用、Windows 回调与停止条件见 [runtime](runtime.md#执行入口与宿主续行)；handler 完成调用的时序见 [dispatch](dispatch.md#同原型-hook-完成一次调用)。

## 两种执行 ABI 的实现归属

后端各模块维护一份业务源码，分别生成承载 ABI 与 PE32 中 AMD64 ABI 所需的机器码；不按 native64 另建平行业务模块。初始化一次取得两种系统入口，执行模式选择只发生在实际原生交接、回调和返回边界，同一 ABI 调用链直接调用对应编译版本，不给各业务函数增加 CS 判断。

跨 ABI 共用的后端对象使用一致的明确布局，地址槽使用 64 位存储，状态仍由所属模块唯一持有。x86 指针按无符号值扩展保存，再按原宽度取回是约定的无损往返，不增加来源分类、窄化校验或指针副本。完整 guest 地址和原生系统入口持续保存在 `gaddr_t` / `uint64_t` 中。

Windows API 参数结构、CONTEXT、TEB 视图及真实调用帧按实际 ABI 处理，相关差异只留在具体访问或交接处；不把 Windows ABI 结构整体替换为自有结构。

共源编译不复制进程状态、Unicorn 实例、锁或资源所有权；依赖 C32 Unicorn 及由 C32 取得的自有资源的动作仍经必要的实际 ABI 桥访问，不建立另一份执行控制模型。原生模式的栈、系统现场、展开和 Windows callback 返回维持既有真实调用帧契约；业务清理不得扩大现场捕获或恢复范围。

handler 的内部声明用 `UC_ABI` 标记链接名；原生直接入口只将所属静态 `api_binding_t` 交给同源策略，不保存 `target_address` 引用表或另设 `native_policy` 枚举。系统参数与 Windows 输出布局按本次编译 ABI 解释。

## 状态与所有权

| 状态 | 权威所有者与契约 |
|---|---|
| 公开执行调用、CPU、翻译缓存、用户 hooks | Unicorn 实例，见 [runtime](runtime.md#执行入口与宿主续行) |
| 样本映像、原路径与 TLS 载体 | [loader 状态](loader.md#状态) |
| 脚本真实 reservation 的基址、范围与实例归属 | memory 唯一记录，见 [脚本分配归属](memory.md#脚本分配归属)；提交和保护归 Windows |
| 执行帧、线程资源、静态 TLS 寻址视图与终止回收 | [runtime 线程状态](runtime.md#线程状态与交接接口)与[登记回收](runtime.md#线程登记与回收) |
| 主 EXE 的静态 TLS 寻址别名 | runtime 的真实线程记录持有自有指针表，借用 Windows 数据块；跨公开 Uc 关闭保留，见 [静态 TLS 寻址视图](runtime.md#静态-tls-寻址视图) |
| HOST 续行、GUEST 安装现场、NX 输入与样本 TEB 视图 | [runtime 现场存储](runtime.md#现场存储)、[环境切换](runtime.md#环境切换)及 [NX 交接](runtime.md#nx-交接) |
| 线程 Get/Set 的临时转换 | [thread](../handlers.md#控制流操作时序)；权威状态为目标 Uc CPU |
| Windows/Wine 平台事实 g_platform_wine | [common 初始化](common.md#后端生命周期)；第 3 步唯一写入，exception 与 crypto 只读借用 |
| CONTEXT/XSTATE 布局与 CPU 转换 | [context](context.md#context-访问)；布局配置由 common 初始化，调用方持有本次存储 |
| 私有分配器、内部辅助调用的错误值保护 | [common](common.md#资源与错误值) |
| 受管范围、guest 当前/分配执行权限与拓扑版本 | [region](memory.md#region-状态与发布) |
| 实际译码字节、页内 TB 成员及失效链 | Unicorn 的 TB / TCG arena 与 PageDesc；见 [runtime 代码一致性](translation.md#代码一致性) |
| 模块范围、符号索引、长期导出绑定与专项方法数组 | [api](api.md#注册与填表) / [WMI 与 DXGI](../handlers.md#专项方法绑定) |
| WMI 计划、枚举对象、本地对象与已完成调用结果 | [WMI 状态与接口](../handlers.md#wmi-状态与接口) |
| UI 模态调用帧、原回调和确认请求 | [ui 的调用与状态](../handlers.md#dialogbox-调用与状态)；当前真实 C 帧拥有，线程私有定位，Windows 管理窗口 |
| 每实例待返回日志记录 | [dispatch 日志记录](dispatch.md#日志解析与签名) |
| 后端初始化编排、系统调用服务号表 | runtime 的唯一 InitOnce 回调，见[初始化顺序](common.md#后端生命周期)；[syscall](syscall.md#服务号表) |
| 每实例直接系统门续行代码 | [syscall](syscall.md#门帧与适配)；仅固化系统门续行及必要 ABI 恢复常量，原参数仍在原地址，真实在途调用收尾后由uc_close释放 |
| 系统地址空间元数据、时间视图与硬件画像 | [system](../handlers.md#系统信息与处理器查询) / [time](../handlers.md#时间接口) / [hardware](../handlers.md#必需硬件画像) |
| 日志目录与最小故障通道 | [trace](trace.md#职责与输出) |
| 每线程参数日志文件句柄 | [runtime 取得和回收](runtime.md#线程登记与回收)，trace 借用写入 |

## 对象状态

后端只保存 Windows 无法直接回答、但策略又必须跨调用识别的事实。内存保护、文件和 section 的来源，以及对象的实际内容，都由 Windows 持有；模块装卸通知提供的范围仅在 api 中作为已确认的符号查询索引，不承担 Windows 模块生命周期管理。

| 状态 | 键 | 所有者 | 建立 | 释放 |
|---|---|---|---|---|
| 真实线程记录 | Windows 对象身份 | runtime | [首次登记](runtime.md#线程登记与回收) | 线程结束、对象变为有信号状态后，在下次登记时回收 |
| 受管地址范围 | 地址 | region | [登记来源](memory.md#归属与登记) | release 或解除映射 |
| WMI 枚举器 | 自有 IEnumWbemClassObject 身份 | wbem | [查询与枚举](../handlers.md#wmi-的固定序列与回调) | 最后 Release |
| WMI 结果对象 | 自有 IWbemClassObject 身份 | wbem | [对象交付](../handlers.md#画像实例对象) | 最后 Release |
| WMI 已完成调用结果 | 自有 IWbemCallResult 身份 | wbem | [GetObject](../handlers.md#固定对象路径) | 最后 Release |

线程句柄的副本仍指向同一条记录，关闭句柄也不会结束该记录的生命周期。WMI 对象按自身的 COM 身份管理引用。其余真实对象的创建、复制、关闭和终止由 Windows 负责，后端不维护通用的对象关系表。

## 平台范围

支持的平台为 Windows 10+ x64、Windows WoW64 x86、Wine x64 和新 WoW64 x86。后端与承载进程的 PE 位数相同；在 Wine 中也使用同位数的 Windows Python。分析 x86 EXE/DLL 样本时，使用 PE32 格式的后端 DLL、32 位 Windows Python 和 `UC_MODE_32`。Wine 是一等平台，四种平台分别评价；x86 接管只面向 WoW64。

WoW64 接管实例支持 Heaven's Gate：同一 Unicorn CPU 按实际 CS 段描述符在 compatibility mode 与 AMD64 模式之间执行远转移，`UC_MODE_32` 仍表示构造时的架构。寄存器、context 与继续执行使用同一对象；原生调用按本次实际 ABI 复用对应 ntdll，Windows/Wine 负责 WoW64 转换和异常分派。完整契约见 [runtime](runtime.md#现场存储)、[原生 AMD64 适配](context.md#wow64-原生-amd64-适配契约)与 [syscall](syscall.md)。

宿主执行策略和系统现场要求见 [exception 平台约束](exception.md#平台约束)。后端不提供跨运行恢复。Unicorn 保存的 context 也不是 Windows 栈、对象或进程状态的快照。内核驱动和 guest fiber 不在当前后端范围内。

## 源码目录

```text
src/backend/
├── common/                     基础资源、错误处理与 ABI 辅助
├── loader/                     映像装载、重定位与 TLS 载体
├── runtime/
│   ├── execute.c               实例生命周期、启动与执行控制
│   ├── thread.c                线程登记与资源
│   ├── memory.c                Unicorn 内存接口、TLB 页权限及代码一致性适配
│   ├── access.c / atomic.c     仿真访存结果与真实原子操作
│   ├── exception.c / syscall.c 异常投递与系统调用门
│   └── context/                CPU 现场转换、环境安装、探测及汇编交接
├── dispatch/
│   ├── api.c                   导出解析、模块登记与符号索引
│   ├── api_exports.c           内置同原型入口及唯一导出绑定表
│   └── call*                   调用准备、参数格式化与返回记录
├── memory/                     保护转换、内存 API 策略、region 与写入归档
├── trace/                      日志目录、故障通道、线程日志与签名查找
└── handlers/
    ├── process/                进程身份、反调试与进程策略
    ├── thread/                 线程 API 策略与 CONTEXT 操作
    ├── time/                   时间视图、纯延时与共享页画像
    ├── system/                 系统信息与处理器 API 分派
    ├── registry/               注册表 API 分派
    ├── device/                 设备属性与设备 IO 分派
    ├── volume/                 卷信息与容量 API 分派
    ├── display/                显示设备 API 分派
    ├── ui/                     窗口与对话框自动确认
    ├── crypto/                 系统加密平台适配
    └── hardware/
        ├── hardware* / dxgi*   唯一硬件画像、输出生成与 DXGI 绑定
        └── wbem/               WMI 查询、枚举、对象、文本与方法绑定
```

目录按职责组织，状态仍由所属模块唯一持有。每个 handler 模块的实现、模块头与内部头集中在同名目录；时间模块头保留 `h_time.h`，避免与 CRT 的 `<time.h>` 冲突。`runtime/memory.c` 适配 Unicorn 的实例与缓存接口，`memory/` 持有真实内存归属及策略；`runtime/context/` 集中现场交接实现，两种 ABI 仍按同一业务源码编译。`common/` 提供基础资源及必要 ABI 辅助。

头文件与实现文件放在同一目录。引用同目录的头文件时直接使用文件名，跨目录引用时使用 `backend/<目录>/<头文件>`。构建时，内部头文件的查找根目录为 `src`。模块间只暴露模块头，内部共享声明归 `_int.h`；单个实现文件独用的算法直接放在所属 `.c`。WMI 的外部初始化入口归 `wbem.h`，类定义、查询、枚举、对象及绑定使用的内部声明归 `wbem_int.h`。

## 协作与规范

全项目通用规则、审计流程、编码规范与验证要求见 [AGENTS.md](../../AGENTS.md)。
