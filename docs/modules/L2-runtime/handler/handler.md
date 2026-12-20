# handler：动态 API 处理整体

## 定位

handler 是 runtime 内部的动态 API 处理整体：每个 handler 是按实际函数地址绑定到 Windows 函数的完整干预实现，与现场、异常、内存、API 索引及调用记录同属 L2 runtime；handler 子目录只表示层内源码和文档组织，不新增依赖层。每个 API 的全部干预、必要的原调用、输出、日志及自有资源收尾在同一真实调用帧中完成，不按反调试、画像、时间或日志拆成多个独立 handler。没有 handler 的导出函数仍有符号记录，直接进入原 Windows 目标。

handler 只按后端承载 ABI 编译、登记和执行：WoW64 为 x86，原生 x64 后端为 AMD64。WoW64 经天堂之门执行的 x64 接口沿原目标及原调用帧继续，不进入 handler、签名或 API 日志路径。受监控 handler 在原函数执行前或实际返回后完成自定义任务，原参数、句柄权限及失败结果仍由 handler 调用的原函数处理；依赖成功的任务只在原调用成功后执行，不增加参数或权限预查。Get/SetContext 顺序见[线程控制](thread.md#线程函数控制流交接图)。

后置任务以原函数实际返回为执行前提。原函数成功后不返回时，真实控制流继续由该函数及系统承担；其参数错误若产生普通返回，仍沿本次真实调用帧处理。已确认的模拟、重定向和结果改写按各自模块契约执行。

索引覆盖所有模块的全部导出：先按 DLL 定位导出，再由导出解析的实际函数地址关联导出函数项、handler 与签名。名称、模块及导出关系完整保留。同址导出及转发别名共用同一导出函数项的目标、handler 和签名；不同地址的同名导出也可以共用一个 handler。没有签名仍保留名称日志，不增加虚构参数解码。完整记录及登记契约归 [api](../api/api.md)，静态登记清单归 [api_exports](api_exports.md)。

## 主线角色

handler 位于[架构执行主线](../../../architecture.md#执行主线)中 api 分发之后的 GUEST 调用帧：调用方经 [api 的调用准备与日志](../api/call.md#同原型-hook-完成一次调用)进入绑定入口，按实际绑定 ABI 在原线程与独立栈中调用 Windows，受管 callback 经同一线程上下文切换使用当前线程唯一 Uc。线程上下文、状态归属与 handler 收尾的共同边界以[架构](../../../architecture.md)和 [AGENTS](../../../../AGENTS.md)为准，本页只给出 handler 的入口关系与实现索引。

api_init 等 HOST 初始化代码会直接使用 Windows/COM 取得模块、方法与后端资源，这些原生调用仍属于 HOST。样本从 Unicorn 交接到 handler 的路径才安装 GUEST 环境；同名 API 被后端自身调用，不会仅因名称或存在 handler 就变成样本调用。handler 内对共享元数据的访问保持本次 GUEST 归属，Windows/CRT/COM 参数及调用帧按其真实外部 ABI 处理。

runtime 内的系统信息、注册表、设备、卷、显示、WMI 和 DXGI 查询共同消费唯一硬件画像；时间 API、共享页和仿真 TSC 消费同一时间基准，各 handler 在同层直接协作。公开停止保留原在途调用帧；正常返回、异常搜索、处理和展开交 Windows，后端只释放自己取得的资源。

## Windows 对象创建边界

CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及交换链版本沿 Windows 原流程执行，不在对象创建时另做运行期方法绑定。`api_init` 主动获取时取得的真实方法地址用于既有的方法登记，固定画像查询和实际 WMI/DXGI 干预保留。

## 专项方法登记

WMI 和 DXGI 的方法由 `api_init` 主动创建真实对象取得实际方法地址并登记；具体流程见 [WMI](wbem/wbem.md) 及 [DXGI](dxgi.md#真实方法初始化与登记)。登记与业务处理均属于 runtime，不另建策略层。

## 功能链路图

```mermaid
flowchart TD
    EXPORTS[api：所有模块的全部导出记录] --> BIND[实际函数地址关联唯一handler与签名]
    BIND --> CALL[HOST call：保存普通调用实参及返回边界，选择实际入口]
    NTDLL[实际 ntdll 登记：按名关联 syscall 定义并解析编号] --> NUMBERS[api：实际 ABI 与服务号索引，同一函数项布局]
    NUMBERS --> SYSCALL[HOST syscall：按号查询，选择门参数入口或原生门；仅已覆盖项保存日志]
    CALL --> SELECT{本次绑定是否已有 handler}
    SYSCALL --> SELECT
    SELECT -->|无 handler，context_transfer| ORIGINAL[GUEST：实际原 Windows 目标或真实系统门]
    SELECT -->|有 handler，context_transfer| API[GUEST：所属 API 的完整 handler]
    PROFILE[唯一hardware画像、runtime时间和线程状态] --> API
    API -->|原调用实际返回或既定模拟完成| RESULT[本帧完成相应干预、输出、动作日志及自有资源清理]
    ORIGINAL -->|实际返回| RETURN[沿实际返回位置交回 HOST]
    RESULT --> RETURN
    API -->|原调用成功后不返回| CONTINUE[沿系统实际恢复或终止流程继续]
    ORIGINAL -->|成功后不返回| CONTINUE
    API -->|原生异常| EXCEPTION[Windows 搜索、处理及展开；不合成普通返回]
    ORIGINAL -->|原生异常| EXCEPTION
    RETURN --> LOG[HOST 匹配 TLS 记录，统一打印保存实参与实际返回值]
```

## 实现索引

| 功能主题 | 模块内职责 |
|---|---|
| [api_exports](api_exports.md) | 所有既定API候选及静态登记宏清单 |
| [memory_hook](memory_hook.md) | 内存API干预、NX及跨进程写入归档 |
| [thread](thread.md) | 线程创建、控制及Get/Set现场 |
| [time](time.md) | 时间API、纯延时和外部输出 |
| [process](process.md) | 进程、反调试、路径和平台策略 |
| [hardware](hardware/hardware.md) | 唯一画像，以及拓扑、目录、设备身份和固定IO生成 |
| [wbem](wbem/wbem.md) | WMI服务、查询、枚举、结果对象及文本 |
| [dxgi](dxgi.md) | DXGI真实方法及固定描述输出 |
| [system](system.md) | 系统信息和处理器查询 |
| [registry](registry.md) | 注册表路径及画像值 |
| [device](device.md) | SetupAPI和设备IO |
| [volume](volume.md) | 卷信息与磁盘空间 |
| [display](display.md) | 显示设备枚举 |
| [crypto](crypto.md) | 系统加密平台适配 |
| [ui](ui.md) | UI确认、真实回调和本帧收尾 |
