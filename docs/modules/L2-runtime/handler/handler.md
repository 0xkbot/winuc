# handler：动态 API 处理整体

## 定位

handler 是 runtime 内部的动态 API 处理整体：每个 handler 是按实际函数地址绑定到具体 Windows 函数的完整干预实现，与现场、异常、内存、API 索引及调用记录同属 L2 runtime；handler 子目录只表示层内源码和文档组织，不新增依赖层。每个 API 的全部干预、必要的原调用、输出、日志及自有资源收尾在同一真实调用帧中完成，不按反调试、画像、时间或日志拆成多个独立 handler。没有 handler 的导出函数仍有符号记录，直接进入原 Windows 目标。

索引覆盖所有模块的全部导出：先按 DLL 定位导出，再由导出解析的实际函数地址关联导出函数项、handler 与签名。名称、模块及导出关系完整保留；同址导出和转发别名关联同一导出函数项；没有签名仍保留名称日志，不增加虚构参数解码。完整记录及登记契约归 [api](../api/api.md)，静态登记清单归 [api_exports](api_exports.md)。

## 主线角色

handler 位于[架构执行主线](../../../architecture.md#执行主线)中 api 分发之后的 GUEST 调用帧：调用方经 [api 的调用准备与日志](../api/call.md#同原型-hook-完成一次调用)进入绑定入口，按实际绑定 ABI 在原线程与独立栈中调用 Windows，受管 callback 经同一线程上下文切换使用当前线程唯一 Uc。线程上下文、状态归属与 handler 收尾的共同边界以[架构](../../../architecture.md)和 [AGENTS](../../../../AGENTS.md)为准，本页只给出 handler 的入口关系与实现索引。

runtime 内的系统信息、注册表、设备、卷、显示、WMI 和 DXGI 查询共同消费唯一硬件画像；时间 API、共享页和仿真 TSC 消费同一时间基准，各 handler 在同层直接协作。公开停止保留原在途调用帧；正常返回、异常搜索、处理和展开交 Windows，后端只释放自己取得的资源。

## Windows 对象创建边界

CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及交换链版本沿 Windows 原流程执行，不在对象创建时另做运行期方法绑定。`api_init` 主动获取时取得的真实方法地址用于既有的方法登记，固定画像查询和实际 WMI/DXGI 干预保留。

## 专项方法登记

WMI 和 DXGI 的方法由 `api_init` 主动创建真实对象取得实际方法地址并登记；具体流程见 [WMI](wbem/wbem.md) 及 [DXGI](dxgi.md#真实方法初始化与登记)。登记与业务处理均属于 runtime，不另建策略层。

## 功能链路图

```mermaid
flowchart TD
    EXPORTS[api：所有模块的全部导出记录] --> BIND[实际函数地址关联唯一handler与签名]
    BIND --> CALL[call / syscall：本次真实调用准备与参数日志]
    CALL --> SELECT{该函数项是否已有 handler}
    SELECT -->|hook 为 0| ORIGINAL[普通调用原Windows目标]
    SELECT -->|hook 非零| API[所属API的完整handler]
    PROFILE[唯一hardware画像、runtime时间和线程状态] --> API
    API --> RESULT[本帧完成原调用、干预、输出、日志及自有资源清理]
    ORIGINAL --> RETURN[沿Windows真实返回或异常展开]
    RESULT --> RETURN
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
