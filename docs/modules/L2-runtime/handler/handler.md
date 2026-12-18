# handler：动态 API 处理整体

本目录是 runtime 内部的 API 处理模块，handler 是动态绑定到具体 Windows 函数的完整干预实现，与现场、异常、内存、API 索引及调用记录同属一个功能整体。每个 API 的全部干预、必要的原调用、输出、日志及自有资源收尾在同一真实调用帧中完成，不按反调试、画像、时间或日志拆成多个独立 handler。没有 handler 的导出函数仍有符号记录，直接进入原 Windows 目标。

索引覆盖所有模块的全部导出：先按 DLL 定位导出，再由导出解析的实际函数地址关联 handler 与签名。名称、模块及导出关系完整保留；同址导出和转发别名关联同一实际函数绑定。没有签名仍保留名称日志，不增加虚构参数解码。完整记录及登记契约归[api](../api/api.md)，绑定候选与装配归[api_exports](api_exports.md)。

runtime 内的系统信息、注册表、设备、卷、显示、WMI 和 DXGI 查询共同消费唯一硬件画像；时间 API、共享页和仿真 TSC 消费同一时间基准。它们在同层直接协作，不增加共享页接入接口、通用回调框架或平行 native 模块。内部读取使用统一 64 位指针和 memcpy，外部 Windows/COM 参数与输出只在真实 ABI 边界转换。

handler 在 GUEST 的原线程与独立栈中调用 Windows；受管 callback 按同 ABI 的 HOST/GUEST 交接使用当前线程唯一 Uc。普通数据访问和资源归属不要求切 HOST；确需另一外部 ABI 时先在本端完成切换，再普通调用。公开停止保留原在途调用帧，Windows 继续负责正常返回、异常搜索、处理和展开；后端只释放自己取得的资源，不建立 callback leave/post/abandon 协议。

## Windows 对象创建边界

CoCreateInstance(Ex)、CoGetClassObject、IWbemLocator::ConnectServer、IClassFactory::CreateInstance、CreateDXGIFactory/1/2、D3D11CreateDevice 及交换链版本沿 Windows 原流程执行，不在对象创建时另做运行期方法绑定。初始化取得的真实方法地址用于既有动态登记，固定画像查询和实际 WMI/DXGI 干预保留。

## 专项方法绑定

WMI 和 DXGI 在各自初始化中取得实际方法地址，通过 api 的既有方法登记接口接入；具体流程见 [WMI](wbem/wbem.md#真实方法初始化与登记)及 [DXGI](dxgi.md#真实方法初始化与登记)。登记与业务处理均属于 runtime，不另建策略层。


## 功能链路

```mermaid
flowchart TD
    EXPORTS[api：所有模块的全部导出记录] --> BIND[实际函数地址关联唯一handler与签名]
    BIND --> CALL[call / syscall：本次真实调用准备与参数日志]
    CALL --> SELECT{该函数是否绑定handler}
    SELECT -->|未绑定| ORIGINAL[普通调用原Windows目标]
    SELECT -->|已绑定| API[所属API的完整handler]
    PROFILE[唯一hardware画像、runtime时间和线程状态] --> API
    API --> RESULT[本帧完成原调用、干预、输出、日志及自有资源清理]
    ORIGINAL --> RETURN[沿Windows真实返回或异常展开]
    RESULT --> RETURN
```

## 实现索引

| 功能主题 | 模块内职责 |
|---|---|
| [api_exports](api_exports.md) | 所有既定API候选及动态登记数组装配 |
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
