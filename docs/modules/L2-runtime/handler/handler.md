# handler：动态 API 处理整体

## 定位

handler 是 runtime 内部的动态 API 处理整体：每个 handler 是按实际函数地址绑定到 Windows 函数的完整干预实现，与现场、异常、内存、API 索引及调用记录同属 L2 runtime；handler 子目录只表示层内源码和文档组织，不新增依赖层。每个 API 的全部干预、必要的原调用、输出、日志及自有资源收尾在同一真实调用帧中完成，不按反调试、画像、时间或日志拆成多个独立 handler。没有 handler 的导出函数仍有符号记录，直接进入原 Windows 目标。syscall 是实际 ABI 不同的特殊函数调用，按实际服务号定位监控后，与普通调用共用 call 的调用准备、同一实际 handler、日志记录与 `call_return`；必要参数适配归实际 ABI 调用点。签名为空只影响观察格式化，不取消已有 handler 的既定干预；无 handler 或监控索引未命中时执行原调用。

受监控入口按实际目标 ABI 执行。PE32 的 x86 和 PE32+ 的 AMD64 保持本位数的完整监控。PE32 的 AMD64 原生路径对本进程 x64 ntdll 中实际存在的[既定 NT 入口](api_exports.md#pe32-的-amd64-nt-登记)实施同样的干预策略。handler 在原线程的 GUEST 调用帧执行，进入时无项目锁且在 VEH 外。自定义任务在原函数执行前或实际返回后执行，原函数处理原参数、句柄权限及失败结果。依赖成功的任务在原调用成功后执行。Get/SetContext 顺序见[线程控制](thread.md#线程函数控制流交接图)。

后置任务以原函数实际返回为执行前提。原函数成功后不返回时，真实控制流继续由该函数及系统承担；其参数错误若产生普通返回，仍沿本次真实调用帧处理。已确认的模拟、重定向和结果改写按各自模块契约执行。

承载 ABI 的索引覆盖已登记模块的全部导出，PE32 的 AMD64 索引覆盖原生 ntdll 的具名 NT 导出。实际函数地址关联导出函数项、handler 与签名。同址导出及转发别名共用目标、handler 和签名。不同地址的同名导出也可以共用一个 handler。已知名称缺少签名时记录名称。完整记录及登记契约归 [api](../api.md)，静态登记清单归 [api_exports](api_exports.md)。

### 内部分支

实际 ABI 的同原型入口负责本次请求的分派、原调用及最终交付。涉及不同功能时，入口按实际信息类、控制码、对象、参数或原调用结果直接调用模块内部的分支处理函数。互斥的请求由命中的分支处理，同一次调用的多项任务按消费原参数、实际返回值和所属状态的顺序执行。各分支在本次真实调用链内通过 C 原型接收实际所需的数据，直接调用其所属功能。分支函数只由所属入口调用或在模块内复用，静态登记继续指向同原型入口和对应的指令 ABI 入口。

源码在每个 handler 入口定义旁说明其接入范围、原调用及可见干预，按需引用实际共用的分支。每个内部分支定义旁说明它负责的条件、输出、状态变化或调用时机。请求含义和既定返回顺序见对应主题，例如[内存写入和归档](memory_hook.md#跨进程写入归档)、[线程控制](thread.md#线程职责)及[注册表输出](registry.md#输出与编码)。

## 主线角色

handler 位于[架构执行主线](../../../architecture.md#执行主线)中 api 分发之后的 GUEST 调用帧。调用方经 [api 的调用准备与日志](../api.md#同原型-hook-完成一次调用)进入绑定入口，在原线程的 GUEST 栈上按实际系统 ABI 调用 Windows。受管 callback 经唯一 HOST/GUEST 切换使用当前线程的 Uc。WoW64 原生 AMD64 handler 在原 GUEST 调用链中按固定原型借用 PE32 所有者提供的低地址 region、缓存、线程身份或已确认的策略接口。实际地址按完整数值传递，PE32 对象由原所有者读写。实际系统调用成功后的 region、缓存和结果改写归原完成点，跨进程写入归档沿原 handler 帧执行。 [双向 ABI 交接代码](../context.md#双向-abi-交接代码) · [WoW64 资源入口](../runtime.md#wow64-源码与资源入口) · [跨进程写入归档](memory_hook.md#跨进程写入归档)

api_init 等 HOST 初始化代码会直接使用 Windows/COM 取得模块、方法与后端资源，这些原生调用仍属于 HOST。样本从 Unicorn 交接到 handler 的路径才安装 GUEST 环境；同名 API 被后端自身调用，不会仅因名称或存在 handler 就变成样本调用。handler 内对共享元数据的访问保持本次 GUEST 归属，Windows/CRT/COM 参数及调用帧按其真实外部 ABI 处理。

runtime 内的系统信息、注册表、设备、卷、显示、WMI 和 DXGI 查询共同消费唯一硬件画像。时间 API、共享页和仿真 TSC 消费同一时间基准。AMD64 NT handler 在实际帧中消费这些策略的同一份数据，按 AMD64 SDK 布局处理原函数的参数和输出。每个策略由其实际消费者使用，涉及 PE32 所有者的操作在本次 GUEST 调用链内完成。公开停止保留在途帧，Windows 负责正常返回、异常搜索、处理和展开，资源由取得方释放。

## Windows 对象创建边界

CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及交换链版本沿 Windows 原流程执行，不在对象创建时另做运行期方法绑定。`api_init` 主动获取时取得的真实方法地址用于既有的方法登记，固定画像查询和实际 WMI/DXGI 干预保留。

## 专项方法登记

WMI 和 DXGI 的方法由 `api_init` 主动创建真实对象取得实际方法地址并登记；具体流程见 [WMI](wbem/wbem.md) 及 [DXGI](dxgi.md#真实方法初始化与登记)。登记与业务处理均属于 runtime。

## 功能链路图

```mermaid
flowchart TD
    EXPORTS[api：所有模块的全部导出记录] --> BIND[实际函数地址关联唯一handler与签名]
    BIND --> CALL[HOST call：统一调用准备与日志记录，选择实际入口]
    NTDLL[实际 ntdll 登记：按名关联 syscall 定义并解析编号] --> NUMBERS[api：实际 ABI 与服务号索引，同一函数项布局]
    NUMBERS --> CALL
    CALL --> SELECT{监控项是否有 handler}
    SELECT -->|无 handler，context_switch| ORIGINAL[GUEST：普通函数沿原地址，系统调用按原号执行实际指令]
    SELECT -->|有 handler，context_switch| API[GUEST：所属 API 的完整 handler]
    PROFILE[唯一hardware画像、runtime时间和线程状态] --> API
    API -->|原调用实际返回或既定模拟完成| RESULT[本帧完成相应干预、输出、动作日志及自有资源清理]
    ORIGINAL -->|Windows 实际返回| NEXT[GUEST：从实际调用点下一条指令继续]
    RESULT --> NEXT
    NEXT -->|进入受管代码| RETURN[NX 保存实际现场，经唯一切换交回 HOST]
    API -->|原调用成功后不返回| CONTINUE[沿系统实际恢复或终止流程继续]
    ORIGINAL -->|成功后不返回| CONTINUE
    API -->|原生异常| EXCEPTION[Windows 搜索、处理及展开；不合成普通返回]
    ORIGINAL -->|原生异常| EXCEPTION
    RETURN --> LOG[HOST call_return 匹配统一 call_pending 记录，打印实参与实际返回值]
```

图中的记录匹配只决定日志输出，不恢复栈、不选择执行续行，也不决定 Windows 调用是否完成。syscall 与普通 API 的调用、返回和异常展开均由 Windows 沿 GUEST 真实流程维护；后端不另设系统调用专用返回出口或执行匹配队列。

## handler 自身的指令 ABI 帧

普通 API 入口保持其真实函数原型；系统调用的本地汇编入口采用同一形参类型，按实际指令约定取得值，再在自身 GUEST 帧内通过普通 CALL 调用该 API 的唯一同原型主体。参数位置由这个具体 API 的固定原型决定，不读取日志签名、不经过通用 ABI 调用包；主体内原 Windows 函数、既定模拟、结果干预和错误处理保持相同。

本地指令入口在原 GUEST SP 下方的空闲栈区建立标准 ABI 帧。AMD64 调用准备将原续行交到实际 `SYSCALL` 的 RCX，入口直接将该值写入本帧的标准返回槽。x86 入口经 `common_thread_tls` 读取唯一 Uc 的 `win_exit.syscall`，从中取原续行及指令类别。执行侧可清 `kind`，在 x86 入口首次消费前保留联合体事实。后续 callback 可以产生新的指令事件，本次入口继续使用已经保存在自身帧中的返回地址。

AMD64 入口从 R10、RDX、R8、R9 及原 SP+0x28 后的实际参数区读取固定参数，为所属普通 CALL 准备 shadow space、对齐及必要栈参数；x86 入口按本次 SYSENTER 的 EDX+8 或 INT 2E 的 EDX 读取固定参数，在所属普通调用帧传给 NTAPI 主体。参数副本只存在于该真实调用帧，不发布执行包、不改写原参数区。

主体实际返回后，入口使用普通 RET 消费自己的标准返回槽，恢复原 SP 并从原指令续行继续 GUEST 执行。两种入口先以 PUSHF 保存原 flags，再执行对齐与局部栈分配；进入 C 函数前 CLD，返回前恢复保存的真实 flags。AMD64 的 `.seh_proc` 覆盖标准帧：返回槽在原 SP 下方 8 字节，原 RBP 在其下，展开该帧取得的调用方 PC/SP 分别为原续行与原 SP。标准帧经 LEA/POP 退出后，所属入口的短 unwind 范围单独描述 PUSH savedflags/POPFQ 的 8 字节临时空间；最后 RET 处为普通 leaf 状态，flags 恢复后的下一条指令就是 RET。x86 按原 SEH 链及真实帧展开，在标准帧退出后 POPF/RET。入口没有共享出口、TLS 执行队列、自动回切或完成状态；受管原续行的 NX 仍由既有唯一上下文切换交回 HOST。各具体页交付完整汇编入口声明及固定机器槽布局；重复指令仅由[编译期模板](api_exports.md#handler-指令-abi-入口模板)消除，不引入运行期 ABI 接口。

## 实现索引

| 功能主题 | 模块内职责 |
|---|---|
| [api_exports](api_exports.md) | 所有既定API候选及静态登记宏清单 |
| [memory_hook](memory_hook.md) | 内存API干预、NX及跨进程写入归档 |
| [thread](thread.md) | 线程创建、控制及Get/Set现场 |
| [time](time.md) | 时间API、纯延时和外部输出 |
| [process](process.md) | 进程、反调试、路径和平台策略 |
| [hardware](hardware/hardware.md) | 唯一画像，以及拓扑、目录、设备身份和固定IO生成 |
| [wbem](wbem/wbem.md) | WMI 服务、[固定画像](wbem/wbem_profile.md)、查询、枚举、结果对象及文本 |
| [dxgi](dxgi.md) | DXGI真实方法及固定描述输出 |
| [system](system.md) | 系统信息和处理器查询 |
| [registry](registry.md) | 注册表路径及画像值 |
| [device](device.md) | SetupAPI和设备IO |
| [volume](volume.md) | 卷信息与磁盘空间 |
| [display](display.md) | 显示设备枚举 |
| [crypto](crypto.md) | 系统加密平台适配 |
| [ui](ui.md) | UI确认、真实回调和本帧收尾 |
